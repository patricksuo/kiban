// kiban/panel.h on the E-Ink 4 Plus (design/004 §5). The refresh is the one validated in S4-S9
// (examples/panel_spike_s31/main/spike_s4.c `refresh_rg`): rails verified off, power-up in the vendor order,
// XSTL/XOE/MODE high, the phase engine with the per-slot PWR_GOOD check, power-down, rails verified off.
// Recovery is S8's: 2 x (15 black, 15 white) push frames, then GC16 white -> white.
#include "kiban/panel.h"

#include <stdatomic.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/lcd_periph.h"
#include "ioexp_port.h"
#include "kiban/board.h"

#include "plus_bus.h"
#include "plus_engine.h"
#include "plus_haptic.h"
#include "plus_pins.h"
#include "plus_power.h"
#include "flash_guard_internal.h"
#include "plus_waveforms.h"

static const char *TAG = "kiban.panel";

#define W 684                      // portrait width  = native lines
#define H 1216                     // portrait height = native pixels per line
#define LINES W
#define LINE_BYTES (H / 4)         // bus bytes per line (4 px each, 2-bit codes)
#define IMG_LINE (H / 2)           // 4 bpp bytes per native line
#define IMG_BYTES ((size_t)LINES * IMG_LINE)
#define FRAME_BYTES ((size_t)LINES * LINE_BYTES)
#define HAPTIC_WAIT_MS 150          // a deny pulse (120 ms) and margin; a longer pulse is cut short
#define WF_WHITE 15                // waveform level of paper
#define DEFAULT_TIMEOUT_MS 3000
#define MAX_SLOTS 128              // > 60 push phases + 1

#define PUSH_N 15
#define PUSH_PHASES (2 * 2 * PUSH_N)

typedef struct {
    const plus_engine_cfg_t *cfg;
    plus_engine_stats_t *st;
    esp_err_t err;
} job_t;

static struct {
    bool up;
    kiban_panel_config_t cfg;
    kiban_panel_caps_t caps;
    uint8_t *glass, *target, *buf[2];
    int64_t *ts;
    bool glass_valid;
    bool settled;                  // the first submit only: cfg.glass_settled
    uint8_t map[16];               // product ink -> waveform level
    uint8_t mono;                  // FAST: ink >= mono is full ink
    kiban_panel_stats_t last;
    TaskHandle_t coord;            // runs plus_engine_run on the core that is not the worker's
    SemaphoreHandle_t go, done;
    job_t job;
    // The frame's conversion beside the power-up (conv_task): its request, whether one is out, its time.
    TaskHandle_t conv;
    SemaphoreHandle_t conv_go, conv_done;
    struct { const uint8_t *fb; size_t stride; int x, y, w, h; kiban_panel_mode_t mode; } conv_rq;
    bool conv_out;
    uint32_t conv_us;
    bool check_failed;
    int worker_core;
} s;

static uint8_t s_push_codes[PUSH_PHASES * 64];
static plus_wf_t s_push_wf = {.name = "PUSH", .phases = PUSH_PHASES, .codes = s_push_codes, .crc32 = 0};

static void coord_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s.go, portMAX_DELAY);
        s.job.err = plus_engine_run(s.job.cfg, s.job.st);
        xSemaphoreGive(s.done);
    }
}

// Once per slot, after the phase is ready (design/004 §4.4): PWR_GOOD still high? On any doubt XOE low at once.
static bool pg_check(void *arg)
{
    (void)arg;
    bool pg = false;
    if (plus_tca_pg(&pg) != ESP_OK || !pg) {
        gpio_set_level(PLUS_PIN_XOE, 0);
        s.check_failed = true;
        return false;
    }
    return true;
}

static bool rails_off(void)
{
    bool asleep = false;   // P00..P02 low and P07 high: TCA reads only (no I2C probe of the TPS, i2c_dev.h)
    return plus_tps_asleep(&asleep) == ESP_OK && asleep;
}

static uint16_t ms(int64_t us) { return us < 0 ? 0 : us / 1000 > 0xFFFF ? 0xFFFF : (uint16_t)(us / 1000); }

static atomic_bool s_busy;   // kiban_panel_busy(): a submit is in progress

bool kiban_panel_busy(void) { return atomic_load(&s_busy); }

static atomic_bool s_quiet;   // kiban_panel_bus_quiet(): a run holds the bus (power-up to rails off)

bool kiban_panel_bus_quiet(void) { return atomic_load(&s_quiet); }

// Phase timing summed over the runs of one submit (kiban_panel_stats_t's means); reset at each submit.
static struct {
    uint64_t ready, gen[2];
    uint32_t n;
} s_acc;

static uint16_t u16(uint32_t v) { return v > 0xFFFF ? 0xFFFF : (uint16_t)v; }
static uint16_t umax(uint16_t a, uint32_t b) { return b > a ? u16(b) : a; }

static void timing_add(kiban_panel_stats_t *o, const plus_engine_stats_t *st)
{
    o->ready_us_max = umax(o->ready_us_max, st->ready_us_max);
    o->lut_us_max = umax(o->lut_us_max, st->lut_us_max);
    o->check_us_max = umax(o->check_us_max, st->check_us_max);
    s_acc.ready += st->ready_us_sum;
    s_acc.n += st->gen_count;
    for (int i = 0; i < 2; i++) {
        o->gen_us_max[i] = umax(o->gen_us_max[i], st->gen_us_max[i]);
        o->sync_us_max[i] = umax(o->sync_us_max[i], st->sync_us_max[i]);
        s_acc.gen[i] += st->gen_us_sum[i];
        o->gen_us_mean[i] = s_acc.n ? u16((uint32_t)(s_acc.gen[i] / s_acc.n)) : 0;
    }
    o->ready_us_mean = s_acc.n ? u16((uint32_t)(s_acc.ready / s_acc.n)) : 0;
}

static bool conv_join(void);
static void (*volatile s_on_scanned)(void);
void kiban_panel_on_scanned(void (*fn)(void)) { s_on_scanned = fn; }

// One refresh of native region (y0..y1 lines, col0..col1 bus bytes); glass and target are prepared by the caller.
static esp_err_t run_one(const plus_wf_t *wf, uint16_t y0, uint16_t y1, uint16_t col0, uint16_t col1,
                         uint32_t timeout_ms, kiban_panel_stats_t *o)
{
    const int64_t tm0 = esp_timer_get_time();
    if (!rails_off()) {
        uint8_t out0;
        plus_pwr_force_off(&out0);
        ESP_LOGE(TAG, "rails not verified off before power-up; forced off (out0 0x%02x)", out0);
        return ESP_ERR_INVALID_STATE;
    }

    // Thermistor in STANDBY (design/004 §4.5), then the vendor power-up (which starts from STANDBY as well).
    uint8_t revid, int2;
    uint32_t conv_us;
    int8_t t = 25;
    if (plus_pwr_standby(&revid) == ESP_OK && plus_tps_read_temp(&t, &int2, &conv_us) == ESP_OK) {
        o->temp_c = t;
        o->temp_out_of_range = t < 0 || t > 50;
    } else {
        ESP_LOGW(TAG, "thermistor not read");
    }
    const int64_t tm1 = esp_timer_get_time();

    // The guard never cuts a refresh short of its own length (+ 1 s, as in S4-S9).
    uint32_t own_ms = (uint32_t)((wf->phases + 1) * (uint64_t)s.cfg.period_us / 1000) + 1000;
    if (timeout_ms < own_ms) timeout_ms = own_ms;
    plus_pwr_up_cfg_t pc = {.vcom_mv = s.cfg.vcom_mv, .pg_deadline_us = 200000, .pgreg_deadline_us = 200000,
                            .guard_ms = timeout_ms};
    plus_pwr_up_report_t up;
    int64_t t0 = esp_timer_get_time();
    esp_err_t err = plus_pwr_up(&pc, &up);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "power-up failed at step %d: %s", up.failed_step, esp_err_to_name(err));
        return err;
    }
    // Markers (design/005 §8): rails check + standby + thermistor, then the power-up, in ms from the run's start.
    ESP_LOGI(TAG, "run %s: standby+temp done %lld ms, PWRUP->PG %lu us, powered %lld ms", wf->name,
             (long long)((tm1 - tm0) / 1000), (unsigned long)up.pg_pin_us,
             (long long)((esp_timer_get_time() - tm0) / 1000));

    // Step 9 (design/004 §4.2): XSTL to the LCD DE output (idle high), XOE high, MODE high.
    gpio_set_level(PLUS_PIN_XSTL, 1);
    esp_rom_gpio_connect_out_signal(PLUS_PIN_XSTL, soc_lcd_rgb_signals[0].de_sig, false, false);
    gpio_set_level(PLUS_PIN_XOE, 1);
    gpio_set_level(PLUS_PIN_MODE, 1);

    s.check_failed = false;
    plus_bus_reset_stats();
    plus_engine_cfg_t ec = {.wf = wf, .phases = wf->phases, .period_us = s.cfg.period_us, .glass = s.glass,
                            .target = s.target, .phase_buf = {s.buf[0], s.buf[1]}, .lines = LINES,
                            .line_bytes = LINE_BYTES, .worker_core = s.worker_core, .slot_ts = s.ts,
                            .max_slots = MAX_SLOTS, .region_y0 = y0, .region_y1 = y1, .region_col0 = col0,
                            .region_col1 = col1, .stall_phase = -1, .check = pg_check};
    plus_engine_stats_t st = {0};
    s.job = (job_t){.cfg = &ec, .st = &st, .err = ESP_FAIL};
    // The target must be whole before its first phase is generated.
    const int64_t tj = esp_timer_get_time();
    const bool had_conv = s.conv_out;
    if (!conv_join()) {
        plus_pwr_down_report_t dn;
        plus_pwr_down(&dn);
        o->aborted = true;
        return ESP_ERR_TIMEOUT;
    }
    if (had_conv)
        ESP_LOGI(TAG, "run %s: frame converted in %lu us; the powered rails waited %lld us for it", wf->name,
                 (unsigned long)s.conv_us, (long long)(esp_timer_get_time() - tj));
    int64_t t1 = esp_timer_get_time();
    xSemaphoreGive(s.go);
    // The engine always ends: a fixed number of slots on a hardware timer. The wait bound is a hang guard; the rail
    // guard of plus_pwr_up (same timeout) has already powered the panel down by then.
    bool finished = xSemaphoreTake(s.done, pdMS_TO_TICKS(timeout_ms + 500)) == pdTRUE;
    int64_t t2 = esp_timer_get_time();
    if (finished && s_on_scanned) s_on_scanned();

    plus_pwr_down_report_t down;
    esp_err_t derr = plus_pwr_down(&down);
    int64_t t3 = esp_timer_get_time();
    bool off = rails_off();

    plus_bus_stats_t bs;
    plus_bus_get_stats(&bs);
    o->power_up_ms = ms(t1 - t0);
    o->scan_ms = ms(t2 - t1);
    o->power_down_ms = ms(t3 - t2);
    o->phases += st.phases_scanned;
    o->late += st.late;
    o->refused += st.refused;
    timing_add(o, &st);
    ESP_LOGI(TAG, "run %s: %u phases, late %u; ready max %lu mean %lu; gen max %lu/%lu mean %lu/%lu; sync max %lu/%lu;"
             " lut max %lu; check max %lu us", wf->name, st.phases_scanned, st.late, (unsigned long)st.ready_us_max,
             (unsigned long)(st.gen_count ? st.ready_us_sum / st.gen_count : 0), (unsigned long)st.gen_us_max[0],
             (unsigned long)st.gen_us_max[1], (unsigned long)(st.gen_count ? st.gen_us_sum[0] / st.gen_count : 0),
             (unsigned long)(st.gen_count ? st.gen_us_sum[1] / st.gen_count : 0), (unsigned long)st.sync_us_max[0],
             (unsigned long)st.sync_us_max[1], (unsigned long)st.lut_us_max, (unsigned long)st.check_us_max);
    o->underruns += bs.underruns;

    if (!finished) {
        // The coordinator is stuck in the engine: nothing safe to do with it; the panel is off. Every later submit
        // fails until deinit + init.
        ESP_LOGE(TAG, "engine did not finish within %lu ms", (unsigned long)timeout_ms + 500);
        o->aborted = true;
        s.up = false;
        return ESP_ERR_TIMEOUT;
    }
    if (st.aborted || s.check_failed) {
        ESP_LOGE(TAG, "aborted: PWR_GOOD check failed after %u phases", st.phases_scanned);
        o->aborted = true;
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (s.job.err != ESP_OK) return s.job.err;
    if (derr != ESP_OK || !off) {
        ESP_LOGE(TAG, "power-down: %s, rails %s", esp_err_to_name(derr), off ? "off" : "NOT verified off");
        return derr != ESP_OK ? derr : ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

// One run with the bus kept to the panel: from the first check of the rails to the rails verified off the panel
// reads the expander itself (and the keys' port with it, plus_power.c); outside it a submit only computes.
static esp_err_t run_quiet(const plus_wf_t *wf, uint16_t y0, uint16_t y1, uint16_t col0, uint16_t col1,
                           uint32_t timeout_ms, kiban_panel_stats_t *o)
{
    // The motor shares output port 0 and the bus: a pulse that started before the submit ends first (plus_haptic.h)
    const uint32_t hw = plus_haptic_settle(HAPTIC_WAIT_MS);
    o->haptic_wait_ms = (uint16_t)(o->haptic_wait_ms + (hw > 0xFFFF ? 0xFFFF : hw));
    // No internal-flash operation during the run (flash_guard.h): at most one writer's chunk to wait for here.
    const int64_t w0 = esp_timer_get_time();
    kiban_flash_guard_take();
    const uint32_t waited = (uint32_t)((esp_timer_get_time() - w0 + 500) / 1000);
    o->flash_wait_ms = (uint16_t)(o->flash_wait_ms + (waited > 0xFFFF ? 0xFFFF : waited));
    atomic_store(&s_quiet, true);
    const esp_err_t err = run_one(wf, y0, y1, col0, col1, timeout_ms, o);
    atomic_store(&s_quiet, false);
    kiban_flash_guard_give();
    return err;
}

// target = glass, then the region of fb converted (rotation, level map or threshold) over it. y and h are multiples
// of 4 (the region's alignment), so the region covers whole native bytes.
//
// Native byte of portrait pixels (px, py) and (px, py + 1), py even: line 683 - px, byte py / 2, the even pixel in the
// high nibble. The frame is walked in strips of STRIP portrait columns: within a strip the reads run down two source
// rows and the writes down STRIP native lines, a few sequential streams each, instead of one write per native line
// for every source row (both images are in PSRAM, behind the cache).
#define STRIP 128
static void fill_target(const uint8_t *fb, size_t stride, int x, int y, int w, int h, kiban_panel_mode_t mode)
{
    if (w != W || h != H) memcpy(s.target, s.glass, IMG_BYTES);   // a whole frame overwrites every byte
    uint8_t lut[16];
    for (int i = 0; i < 16; i++) lut[i] = mode == KIBAN_PANEL_FAST ? (i >= s.mono ? 0 : WF_WHITE) : s.map[i];
    for (int sx = x; sx < x + w; sx += STRIP) {
        const int ex = sx + STRIP < x + w ? sx + STRIP : x + w;
        for (int py = y; py < y + h; py += 2) {
            const uint8_t *r0 = fb + (size_t)py * stride, *r1 = r0 + stride;
            uint8_t *d = s.target + (size_t)(LINES - 1 - sx) * IMG_LINE + (size_t)py / 2;
            for (int px = sx; px < ex; px++, d -= IMG_LINE) {
                const int sh = (px & 1) ? 0 : 4;
                *d = (uint8_t)(lut[(r0[px >> 1] >> sh) & 0x0F] << 4 | lut[(r1[px >> 1] >> sh) & 0x0F]);
            }
        }
    }
}

// The conversion runs on its own task while the submitting task reads the thermistor and powers the rails up (~48 ms
// of waiting on the TPS). The scan starts only after conv_join(): both the power-up and the conversion are then done,
// whichever ended first.
static void conv_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s.conv_go, portMAX_DELAY);
        const int64_t t0 = esp_timer_get_time();
        fill_target(s.conv_rq.fb, s.conv_rq.stride, s.conv_rq.x, s.conv_rq.y, s.conv_rq.w, s.conv_rq.h,
                    s.conv_rq.mode);
        s.conv_us = (uint32_t)(esp_timer_get_time() - t0);
        xSemaphoreGive(s.conv_done);
    }
}

// Waits for a conversion that is out. False: it did not end within CONV_WAIT_MS. It is a bounded loop over memory,
// so it is late, not stuck: starved of the CPU and the cache (bunko design/028 §4.5: back-to-back flash writes on
// a task of its priority). It stays out (conv_out) and the target is still being written: the submit fails, and the
// next one joins it before it touches the target or hands the task a new frame.
#define CONV_WAIT_MS 1000
static bool conv_join(void)
{
    if (!s.conv_out) return true;
    if (xSemaphoreTake(s.conv_done, pdMS_TO_TICKS(CONV_WAIT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "the frame's conversion did not end within %d ms", CONV_WAIT_MS);
        return false;
    }
    s.conv_out = false;
    return true;
}

static const plus_wf_t *wf_of(kiban_panel_mode_t m)
{
    return m == KIBAN_PANEL_FAST ? &plus_wf_du : m == KIBAN_PANEL_GRAY ? &plus_wf_gl16 : &plus_wf_gc16;
}

esp_err_t kiban_panel_init(const kiban_panel_config_t *cfg)
{
    if (s.up) return ESP_ERR_INVALID_STATE;
    kiban_panel_config_t c = cfg ? *cfg : (kiban_panel_config_t){0};
    if (!c.vcom_mv) c.vcom_mv = 1200;
    if (c.period_us < PLUS_ENGINE_MIN_PERIOD_US) c.period_us = PLUS_ENGINE_MIN_PERIOD_US;
    if (!c.worker_prio) c.worker_prio = configMAX_PRIORITIES - 2;
    if (c.vcom_mv < 1000 || c.vcom_mv > 3000) return ESP_ERR_INVALID_ARG;   // vendor bounds, VB/config.h:21-22
    s.cfg = c;
    s.settled = c.glass_settled;
    s.worker_core = c.worker_on_core0 ? 0 : 1;

    for (int i = 0; i < PUSH_PHASES; i++)
        memset(s_push_codes + i * 64, ((i / PUSH_N) & 1) ? 0xAA : 0x55, 64);   // 01 = black, 10 = white
    for (int i = 0; i < 16; i++) s.map[i] = (uint8_t)(WF_WHITE - i);
    s.mono = 8;

    s.glass = heap_caps_aligned_alloc(64, IMG_BYTES, MALLOC_CAP_SPIRAM);
    s.target = heap_caps_aligned_alloc(64, IMG_BYTES, MALLOC_CAP_SPIRAM);
    s.buf[0] = heap_caps_aligned_calloc(64, 1, FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    s.buf[1] = heap_caps_aligned_calloc(64, 1, FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    s.ts = heap_caps_calloc(MAX_SLOTS, sizeof *s.ts, MALLOC_CAP_SPIRAM);
    s.go = xSemaphoreCreateBinary();
    s.done = xSemaphoreCreateBinary();
    s.conv_go = xSemaphoreCreateBinary();
    s.conv_done = xSemaphoreCreateBinary();
    esp_err_t err = ESP_ERR_NO_MEM;
    if (!s.glass || !s.target || !s.buf[0] || !s.buf[1] || !s.ts || !s.go || !s.done || !s.conv_go || !s.conv_done)
        goto fail;

    // plus_pwr_init() ran in kiban_board_init() (rails forced off, esp_restart() handler); not again here.
    if (!kiban_board_i2c()) { err = ESP_ERR_INVALID_STATE; goto fail; }
    plus_bus_cfg_t bc = {.xcl_hz = 20000000, .line_bytes = LINE_BYTES, .lines = LINES, .xle_clocks = 9,
                         .front_porch = 4, .tail_clocks = 21, .ckv_extra_lines = 5, .route_pads = true};
    err = plus_bus_init(&bc, s.buf);
    if (err != ESP_OK) goto fail;
    err = plus_engine_init(s.worker_core, c.worker_prio);   // LUT + worker now, not at the first refresh
    if (err != ESP_OK) goto fail;
    // The coordinator sits above every application and system task on its core (configMAX_PRIORITIES - 1, as the
    // IPC task): on the S31 the Wi-Fi task runs on core 0 at configMAX_PRIORITIES - 2 and, below it, made 26 of 30
    // refreshes late during a download (bunko 021 §17.3). It sleeps between slots (~0.8 ms free per 11.8 ms slot
    // during a refresh, all the time otherwise).
    if (xTaskCreatePinnedToCore(coord_task, "plus_coord", 6144, NULL, configMAX_PRIORITIES - 1, &s.coord,
                                1 - s.worker_core) != pdPASS) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }

    // The conversion's task: any core, below the coordinator and the worker (it never runs during a scan).
    if (xTaskCreate(conv_task, "plus_conv", 3072, NULL, 5, &s.conv) != pdPASS) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }

    s.caps = (kiban_panel_caps_t){
        .width = W, .height = H, .ppi = 297, .fb_bpp = 4, .levels = 16,
        .modes = (1u << KIBAN_PANEL_CLEAN) | (1u << KIBAN_PANEL_GRAY) | (1u << KIBAN_PANEL_FAST),
        .region_modes = (1u << KIBAN_PANEL_CLEAN) | (1u << KIBAN_PANEL_GRAY) | (1u << KIBAN_PANEL_FAST),
        .align_x = 1, .align_y = 4,
        .typ_ms = {[KIBAN_PANEL_CLEAN] = 865, [KIBAN_PANEL_GRAY] = 865, [KIBAN_PANEL_FAST] = 535},   // S9
    };
    s.glass_valid = false;
    s.up = true;
    return ESP_OK;
fail:
    ESP_LOGE(TAG, "init: %s", esp_err_to_name(err));
    kiban_panel_deinit();
    return err;
}

esp_err_t kiban_panel_deinit(void)
{
    if (s.coord) { vTaskDelete(s.coord); s.coord = NULL; }
    if (s.conv) { vTaskDelete(s.conv); s.conv = NULL; }
    plus_engine_deinit();
    plus_bus_deinit();
    if (s.go) vSemaphoreDelete(s.go);
    if (s.done) vSemaphoreDelete(s.done);
    if (s.conv_go) vSemaphoreDelete(s.conv_go);
    if (s.conv_done) vSemaphoreDelete(s.conv_done);
    heap_caps_free(s.glass);
    heap_caps_free(s.target);
    heap_caps_free(s.buf[0]);
    heap_caps_free(s.buf[1]);
    heap_caps_free(s.ts);
    memset(&s, 0, sizeof s);
    return ESP_OK;
}

const kiban_panel_caps_t *kiban_panel_caps(void) { return s.up ? &s.caps : NULL; }

esp_err_t kiban_panel_set_level_map(const uint8_t map[16])
{
    if (!map) return ESP_ERR_INVALID_ARG;
    for (int i = 0; i < 16; i++)
        if (map[i] > 15) return ESP_ERR_INVALID_ARG;
    memcpy(s.map, map, 16);
    uint16_t distinct = 0;
    for (int i = 0; i < 16; i++) distinct |= (uint16_t)(1u << map[i]);
    s.caps.levels = (uint8_t)__builtin_popcount(distinct);
    return ESP_OK;
}

esp_err_t kiban_panel_set_mono_threshold(uint8_t level)
{
    if (level < 1 || level > 15) return ESP_ERR_INVALID_ARG;
    s.mono = level;
    return ESP_OK;
}

esp_err_t kiban_panel_submit(const uint8_t *fb, size_t stride, kiban_rect_t r, kiban_panel_mode_t mode,
                             uint32_t timeout_ms)
{
    if (!s.up) return ESP_ERR_INVALID_STATE;
    if (!fb || stride < W / 2 || mode >= KIBAN_PANEL_MODE_COUNT) return ESP_ERR_INVALID_ARG;
    if (!timeout_ms) timeout_ms = DEFAULT_TIMEOUT_MS;

    // Region: clip to the screen, widen y to the alignment (4 portrait px = one bus byte).
    int x0 = r.x, y0 = r.y, x1 = r.x + r.w, y1 = r.y + r.h;
    if (r.w <= 0 || r.h <= 0) { x0 = 0; y0 = 0; x1 = W; y1 = H; }
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    if (x0 >= x1 || y0 >= y1) return ESP_ERR_INVALID_ARG;
    y0 &= ~3;
    y1 = (y1 + 3) & ~3;

    kiban_panel_stats_t o = {.mode = mode, .temp_c = 25};
    s_acc = (typeof(s_acc)){0};
    esp_err_t err = ESP_OK;
    atomic_store(&s_busy, true);
    // A late conversion of an earlier submit (conv_join) still writes the target: wait for it first.
    if (s.conv_out && !conv_join()) {
        err = ESP_ERR_TIMEOUT;
        goto out;
    }
    // Diagnostics (design/005 §8): the expander's real outputs against kiban's shadow, once per submit; compared
    // only, never written back.
    uint16_t real = 0, shadow = 0;
    esp_err_t ce = kiban_ioexp_shadow_check(&real, &shadow);
    if (ce == ESP_ERR_INVALID_STATE) ESP_LOGE(TAG, "expander outputs 0x%04x differ from kiban's 0x%04x", real, shadow);
    else if (ce != ESP_OK) ESP_LOGW(TAG, "expander check read failed: %s", esp_err_to_name(ce));

    if (!s.glass_valid) {
        // Unknown glass (after init or an abort): S8's recovery, then the whole frame with CLEAN. A settled glass
        // (cfg.glass_settled) without the push frames: GC16's white -> white alone takes every pixel to black and
        // back, the same drive whatever it showed.
        o.recovered = true;
        mode = KIBAN_PANEL_CLEAN;
        x0 = 0; y0 = 0; x1 = W; y1 = H;
        memset(s.glass, 0xFF, IMG_BYTES);
        memset(s.target, 0xFF, IMG_BYTES);
        if (!s.settled) err = run_quiet(&s_push_wf, 0, 0, 0, 0, timeout_ms, &o);
        s.settled = false;   // whatever comes of this submit: the next unknown glass gets the full recovery
        if (err == ESP_OK) err = run_quiet(&plus_wf_gc16, 0, 0, 0, 0, timeout_ms, &o);
        if (err != ESP_OK) goto out;
    }

    o.mode = mode;
    o.region = (kiban_rect_t){(int16_t)x0, (int16_t)y0, (int16_t)(x1 - x0), (int16_t)(y1 - y0)};
    s.conv_rq = (typeof(s.conv_rq)){fb, stride, x0, y0, x1 - x0, y1 - y0, mode};
    s.conv_out = true;
    xSemaphoreGive(s.conv_go);   // converted beside the power-up; run_one joins it before the scan
    // Native region: lines 683 - (x1 - 1) .. 683 - x0, bus bytes y0 / 4 .. y1 / 4.
    err = run_quiet(wf_of(mode), (uint16_t)(LINES - x1), (uint16_t)(LINES - x0), (uint16_t)(y0 / 4),
                  (uint16_t)(y1 / 4), timeout_ms, &o);
    // A run that failed before its scan: the conversion is still joined (it writes the target; fb is the caller's).
    if (!conv_join() && err == ESP_OK) err = ESP_ERR_TIMEOUT;
    if (err == ESP_OK) {
        uint8_t *shown = s.target;   // the target is on the glass now: the two images change places
        s.target = s.glass;
        s.glass = shown;
        s.glass_valid = true;
    }
out:
    if (err != ESP_OK) s.glass_valid = false;
    o.err = err;
    s.last = o;
    atomic_store(&s_busy, false);
    return err;
}

kiban_panel_stats_t kiban_panel_last_stats(void) { return s.last; }
