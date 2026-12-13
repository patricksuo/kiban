// E-Ink 4 Plus phase engine (design/004 §1.3, §3.3). See plus_engine.h.
#include "plus_engine.h"

#include <string.h>

#include "driver/gptimer.h"
#include "esp_attr.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "phase_gen.h"
#include "plus_bus.h"

#define WORKER_STACK 4096
#define WAIT_MS      200      // bound on any wait for a generator part or for the run's end

static struct {
    uint8_t *lut;
    TaskHandle_t worker, coord;
    SemaphoreHandle_t go, done;
    // current generation job
    volatile unsigned job_phase;
    uint8_t *job_out;
    const plus_engine_cfg_t *cfg;
    // The run's configuration, kept here rather than on the coordinator's stack: a worker that was late for a run
    // (generate() gave up on it) still reads it after the run returned. worker_out: a part was given to the worker
    // and its done not taken yet; the next run takes that done first (bunko design/028 §9 R5).
    plus_engine_cfg_t run_cfg;
    bool worker_out;
    size_t split;
    volatile uint32_t w_gen_us, w_sync_us;
    volatile esp_err_t w_sync_err;
    // slot state (ISR <-> coordinator)
    volatile int ready_phase;      // highest phase whose buffer is complete and written back
    volatile unsigned next_phase;  // next phase to scan
    volatile bool final_zero_done, finished;
    plus_engine_stats_t *st;
} e;

static void gen_lines(const plus_engine_cfg_t *c, uint8_t *out, size_t y0, size_t y1)
{
    size_t lb = c->line_bytes;
    for (size_t y = y0; y < y1; y++) {
        bool in = y >= c->region_y0 && y < c->region_y1;   // plus_engine_run normalised the region
        phase_line(out + y * lb, lb, c->glass + y * lb * 2, c->target + y * lb * 2, e.lut, in ? c->region_col0 : 0,
                   in ? c->region_col1 : 0);
    }
}

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(e.go, portMAX_DELAY);
        const plus_engine_cfg_t *c = e.cfg;
        int64_t t0 = esp_timer_get_time();
        gen_lines(c, e.job_out, e.split, c->lines);
        int64_t t1 = esp_timer_get_time();
        e.w_sync_err = esp_cache_msync(e.job_out + e.split * c->line_bytes, (c->lines - e.split) * (size_t)c->line_bytes,
                        ESP_CACHE_MSYNC_FLAG_DIR_C2M);
        int64_t t2 = esp_timer_get_time();
        e.w_gen_us = (uint32_t)(t1 - t0);
        e.w_sync_us = (uint32_t)(t2 - t1);
        xSemaphoreGive(e.done);
    }
}

// Slot ISR: one decision per grid point.
static IRAM_ATTR bool on_slot(gptimer_handle_t t, const gptimer_alarm_event_data_t *ev, void *arg)
{
    (void)t; (void)ev; (void)arg;
    plus_engine_stats_t *st = e.st;
    const plus_engine_cfg_t *c = e.cfg;
    BaseType_t woken = pdFALSE;
    if (e.finished) return false;
    unsigned k = e.next_phase;
    bool started;
    if (k < c->phases) {
        if (e.ready_phase == (int)k) {
            started = plus_bus_start((int)(k & 1));
            if (started) {
                e.next_phase = k + 1;
                st->phases_scanned++;
                vTaskNotifyGiveFromISR(e.coord, &woken);   // buffer of phase k-1 is free: generate k+1
            }
        } else {
            started = plus_bus_start(PLUS_BUS_ZERO);
            if (started) st->late++;
        }
    } else if (!e.final_zero_done) {
        started = plus_bus_start(PLUS_BUS_ZERO);
        if (started) { e.final_zero_done = true; st->final_zero = 1; }
    } else {
        if (plus_bus_busy()) { st->slots++; return false; }   // wait for the last frame's end
        e.finished = true;
        vTaskNotifyGiveFromISR(e.coord, &woken);
        return woken == pdTRUE;
    }
    if (!started) st->refused++;
    else if (c->slot_ts && st->slots < c->max_slots) c->slot_ts[st->slots] = plus_bus_last_start_us();
    st->slots++;
    return woken == pdTRUE;
}

// Generate phase k into its buffer on both cores; returns false on a bounded-wait timeout.
static bool generate(const plus_engine_cfg_t *c, unsigned k)
{
    plus_engine_stats_t *st = e.st;
    int64_t t0 = esp_timer_get_time();
    if (c->stall_phase == (int)k) vTaskDelay(pdMS_TO_TICKS((c->stall_us + 999) / 1000));
    phase_lut_build(e.lut, c->wf, k % c->wf->phases);
    int64_t t1 = esp_timer_get_time();
    e.job_phase = k;
    e.job_out = c->phase_buf[k & 1];
    e.worker_out = true;
    xSemaphoreGive(e.go);
    gen_lines(c, e.job_out, 0, e.split);
    int64_t t2 = esp_timer_get_time();
    esp_err_t sync_err = esp_cache_msync(e.job_out, e.split * (size_t)c->line_bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    int64_t t3 = esp_timer_get_time();
    if (xSemaphoreTake(e.done, pdMS_TO_TICKS(WAIT_MS)) != pdTRUE) return false;   // still out: the next run waits
    e.worker_out = false;
    int64_t t4 = esp_timer_get_time();
    if (sync_err != ESP_OK || e.w_sync_err != ESP_OK) {   // never scan a buffer that may not have reached PSRAM
        st->msync_errors++;
        return false;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    e.ready_phase = (int)k;

    uint32_t lut = (uint32_t)(t1 - t0), g0 = (uint32_t)(t2 - t1), s0 = (uint32_t)(t3 - t2), rdy = (uint32_t)(t4 - t0);
    st->lut_us_sum += lut; if (lut > st->lut_us_max) st->lut_us_max = lut;
    st->gen_us_sum[0] += g0; if (g0 > st->gen_us_max[0]) st->gen_us_max[0] = g0;
    st->sync_us_sum[0] += s0; if (s0 > st->sync_us_max[0]) st->sync_us_max[0] = s0;
    st->gen_us_sum[1] += e.w_gen_us; if (e.w_gen_us > st->gen_us_max[1]) st->gen_us_max[1] = e.w_gen_us;
    st->sync_us_sum[1] += e.w_sync_us; if (e.w_sync_us > st->sync_us_max[1]) st->sync_us_max[1] = e.w_sync_us;
    st->ready_us_sum += rdy; if (rdy > st->ready_us_max) st->ready_us_max = rdy;
    st->gen_count++;
    return true;
}

esp_err_t plus_engine_init(int worker_core, unsigned worker_prio)
{
    if (e.lut) return ESP_OK;
    e.lut = heap_caps_malloc(PHASE_LUT_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    e.go = xSemaphoreCreateBinary();
    e.done = xSemaphoreCreateBinary();
    if (!e.lut || !e.go || !e.done ||
        xTaskCreatePinnedToCore(worker, "plus_gen", WORKER_STACK, NULL, worker_prio, &e.worker, worker_core) != pdPASS) {
        plus_engine_deinit();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void plus_engine_deinit(void)
{
    if (e.worker) vTaskDelete(e.worker);   // the worker waits on e.go between runs
    if (e.go) vSemaphoreDelete(e.go);
    if (e.done) vSemaphoreDelete(e.done);
    heap_caps_free(e.lut);
    e.worker = NULL;
    e.go = e.done = NULL;
    e.worker_out = false;   // the worker is gone with its part: a new one starts clean
    e.lut = NULL;
}

esp_err_t plus_engine_run(const plus_engine_cfg_t *cfg_in, plus_engine_stats_t *st)
{
    memset(st, 0, sizeof *st);
    // A worker late from the previous run: its part must end before this run hands it another one or reuses run_cfg
    if (e.worker_out) {
        if (xSemaphoreTake(e.done, pdMS_TO_TICKS(WAIT_MS)) != pdTRUE) return st->err = ESP_ERR_TIMEOUT;
        e.worker_out = false;
    }
    e.run_cfg = *cfg_in;
    plus_engine_cfg_t cfg = e.run_cfg;   // normalised below, then stored again for the worker
    if (cfg.period_us < PLUS_ENGINE_MIN_PERIOD_US) cfg.period_us = PLUS_ENGINE_MIN_PERIOD_US;
    if (!cfg.phases || !cfg.wf) return ESP_ERR_INVALID_ARG;
    if (cfg.region_y1 == 0) {
        cfg.region_y0 = 0; cfg.region_y1 = cfg.lines; cfg.region_col0 = 0; cfg.region_col1 = cfg.line_bytes;
    }
    if (cfg.region_y1 > cfg.lines) cfg.region_y1 = cfg.lines;
    if (cfg.region_col1 > cfg.line_bytes) cfg.region_col1 = cfg.line_bytes;
    if (cfg.region_y0 >= cfg.region_y1 || cfg.region_col0 >= cfg.region_col1) return ESP_ERR_INVALID_ARG;

    if (!e.lut) {   // not initialised: the spike's path, allocate on the first run
        esp_err_t ierr = plus_engine_init(cfg.worker_core, configMAX_PRIORITIES - 2);
        if (ierr != ESP_OK) return ierr;
    }
    st->internal_bytes = PHASE_LUT_SIZE + WORKER_STACK + sizeof e;
    // Split on a line whose byte offset is a cache-line multiple (msync needs aligned ranges): lines % 4 == 0
    // makes line * 304 a multiple of 64.
    e.split = ((size_t)cfg.lines / 2 + 3) & ~(size_t)3;
    st->split_line = e.split;
    e.run_cfg = cfg;
    e.cfg = &e.run_cfg;
    e.st = st;
    e.coord = xTaskGetCurrentTaskHandle();
    e.ready_phase = -1;
    e.next_phase = 0;
    e.final_zero_done = false;
    e.finished = false;
    ulTaskNotifyTake(pdTRUE, 0);

    if (!generate(&cfg, 0)) return st->err = ESP_ERR_TIMEOUT;

    gptimer_handle_t tim = NULL;
    gptimer_config_t tc = {.clk_src = GPTIMER_CLK_SRC_DEFAULT, .direction = GPTIMER_COUNT_UP, .resolution_hz = 1000000,
                           .intr_priority = 3};
    esp_err_t err = gptimer_new_timer(&tc, &tim);
    if (err) return st->err = err;
    gptimer_event_callbacks_t cbs = {.on_alarm = on_slot};
    gptimer_register_event_callbacks(tim, &cbs, NULL);
    gptimer_enable(tim);
    gptimer_alarm_config_t al = {.alarm_count = cfg.period_us, .reload_count = 0, .flags.auto_reload_on_alarm = true};
    gptimer_set_alarm_action(tim, &al);
    gptimer_start(tim);

    // Each notification is either "phase k started, generate k+1" or the end of the run.
    for (;;) {
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(WAIT_MS)) == 0) { err = ESP_ERR_TIMEOUT; break; }
        if (e.finished) break;
        unsigned want = e.next_phase;   // the phase after the one just started
        if (want < cfg.phases && e.ready_phase < (int)want) {
            if (!generate(&cfg, want)) { err = ESP_ERR_TIMEOUT; break; }
        }
        if (cfg.check) {
            int64_t c0 = esp_timer_get_time();
            bool ok = cfg.check(cfg.check_arg);
            uint32_t cu = (uint32_t)(esp_timer_get_time() - c0);
            st->checks++;
            if (cu > st->check_us_max) st->check_us_max = cu;
            if (!ok) { st->aborted = true; err = ESP_ERR_INVALID_STATE; break; }
        }
    }
    gptimer_stop(tim);
    gptimer_disable(tim);
    gptimer_del_timer(tim);
    // Let a frame in flight end (bounded).
    int64_t t0 = esp_timer_get_time();
    while (plus_bus_busy() && esp_timer_get_time() - t0 < 50000) vTaskDelay(1);
    // e.cfg stays on run_cfg: a worker still out reads it (worker_out)
    st->err = err;
    return err;
}
