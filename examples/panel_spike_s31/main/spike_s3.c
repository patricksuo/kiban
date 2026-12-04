// S3: the phase engine into the bus with the TPS65185 asleep (design/004 §7). XOE and MODE stay low.
//   s3 [hz] [phases] [route] [wf] [stall_phase]
//     hz      phase rate, 1..85 (default 85; never faster)
//     phases  default 1000
//     route   1 = peripheral signals on the pads (default), 0 = engine runs with the pads held low
//     wf      gc16 (default), gl16, du
//     stall_phase  test hook: delay generation of this phase by 5 ms (expect exactly one late slot)
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/pulse_cnt.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "phase_gen.h"
#include "esp_cache.h"
#include "esp_rom_gpio.h"
#include "hal/lcd_periph.h"

#include "plus_bus.h"
#include "plus_engine.h"
#include "plus_pins.h"
#include "plus_power.h"
#include "plus_waveforms.h"
#include "spike_s3.h"

#define LINES 684
#define LINE_BYTES 304

typedef struct {
    pcnt_unit_handle_t u;
    pcnt_channel_handle_t c;
} cnt_t;

static esp_err_t cnt_new(cnt_t *k, int pin)
{
    pcnt_unit_config_t uc = {.low_limit = -10, .high_limit = 30000, .flags.accum_count = 1};
    esp_err_t err = pcnt_new_unit(&uc, &k->u);
    if (err) return err;
    pcnt_chan_config_t cc = {.edge_gpio_num = pin, .level_gpio_num = -1};
    err = pcnt_new_channel(k->u, &cc, &k->c);
    if (err) return err;
    pcnt_channel_set_edge_action(k->c, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_HOLD);
    pcnt_unit_add_watch_point(k->u, 30000);
    pcnt_unit_enable(k->u);
    pcnt_unit_clear_count(k->u);
    return pcnt_unit_start(k->u);
}

static int cnt_get(cnt_t *k)
{
    int v = -1;
    if (k->u) pcnt_unit_get_count(k->u, &v);
    return v;
}

static void cnt_del(cnt_t *k)
{
    if (!k->u) return;
    pcnt_unit_stop(k->u);
    pcnt_unit_disable(k->u);
    if (k->c) pcnt_del_channel(k->c);
    pcnt_del_unit(k->u);
    memset(k, 0, sizeof *k);
}

// Pad edge counters (PCNT through the pad input path), created together once per boot and kept: creating units
// in a later call failed to install the PCNT interrupt. Created before the bus routes the pads, so the IOMUX
// route of D0 set by the bus afterwards stays in place (the pad input still feeds the counter).
static cnt_t cx, cc, cs, cd;
static bool counters_init(void)
{
    if (cx.u) return true;
    return !cnt_new(&cx, PLUS_PIN_XLE) && !cnt_new(&cc, PLUS_PIN_CKV) && !cnt_new(&cs, PLUS_PIN_SPV) &&
           !cnt_new(&cd, PLUS_PIN_D0);
}
// Rails must be off: TCA P00..P02 low and the TPS asleep (no ACK).
static bool rails_off(void)
{
    plus_tca_snap_t t;
    if (plus_tca_snapshot(&t) != ESP_OK) return false;
    if (t.out0 & PLUS_TCA_CTRL_MASK) return false;
    return i2c_master_probe(spike_bus(), PLUS_I2C_TPS, 20) != ESP_OK;
}

// bench: LUT build and one half-phase generation on each core, no bus.
typedef struct { int core; uint8_t *lut; uint8_t *out; const uint8_t *g, *t; uint32_t lut_us, gen_us, rd_us, wr_us, int_us; SemaphoreHandle_t done; } bench_t;
static void bench_task(void *arg)
{
    bench_t *b = arg;
    int64_t t0 = esp_timer_get_time();
    phase_lut_build(b->lut, &plus_wf_gc16, 10);
    int64_t t1 = esp_timer_get_time();
    for (size_t y = 0; y < LINES / 2; y++)
        phase_line(b->out + y * LINE_BYTES, LINE_BYTES, b->g + y * LINE_BYTES * 2, b->t + y * LINE_BYTES * 2, b->lut, 0, LINE_BYTES);
    int64_t t2 = esp_timer_get_time();
    b->lut_us = (uint32_t)(t1 - t0);
    b->gen_us = (uint32_t)(t2 - t1);
    // PSRAM read only: the same input bytes, 32-bit loads.
    size_t in = (size_t)(LINES / 2) * LINE_BYTES * 2;
    const uint32_t *gw = (const uint32_t *)b->g, *tw = (const uint32_t *)b->t;
    uint32_t sum = 0;
    t0 = esp_timer_get_time();
    for (size_t i = 0; i < in / 4; i++) sum += gw[i] + tw[i];
    t1 = esp_timer_get_time();
    memset(b->out, (int)(sum & 1), (size_t)(LINES / 2) * LINE_BYTES);
    t2 = esp_timer_get_time();
    b->rd_us = (uint32_t)(t1 - t0);
    b->wr_us = (uint32_t)(t2 - t1);
    // Generation from internal RAM inputs: 32 lines, scaled to 342.
    uint8_t *ig = heap_caps_malloc(32 * LINE_BYTES * 2, MALLOC_CAP_INTERNAL), *it = heap_caps_malloc(32 * LINE_BYTES * 2, MALLOC_CAP_INTERNAL);
    uint8_t *io = heap_caps_malloc(32 * LINE_BYTES, MALLOC_CAP_INTERNAL);
    if (ig && it && io) {
        memset(ig, 0x5a, 32 * LINE_BYTES * 2); memset(it, 0xa5, 32 * LINE_BYTES * 2);
        t0 = esp_timer_get_time();
        for (size_t y = 0; y < 32; y++)
            phase_line(io + y * LINE_BYTES, LINE_BYTES, ig + y * LINE_BYTES * 2, it + y * LINE_BYTES * 2, b->lut, 0, LINE_BYTES);
        b->int_us = (uint32_t)((esp_timer_get_time() - t0) * (LINES / 2) / 32);
    }
    heap_caps_free(ig); heap_caps_free(it); heap_caps_free(io);
    b->core = xPortGetCoreID();
    xSemaphoreGive(b->done);
    vTaskDelete(NULL);
}

int spike_bench_cmd(int argc, char **argv)
{
    (void)argc; (void)argv;
    size_t frame = (size_t)LINES * LINE_BYTES;
    uint8_t *lut = heap_caps_malloc(PHASE_LUT_SIZE, MALLOC_CAP_INTERNAL);
    uint8_t *g = heap_caps_calloc(1, frame * 2, MALLOC_CAP_SPIRAM), *t = heap_caps_calloc(1, frame * 2, MALLOC_CAP_SPIRAM);
    uint8_t *out = heap_caps_calloc(1, frame, MALLOC_CAP_SPIRAM);
    if (!lut || !g || !t || !out) { printf("alloc failed\n"); goto out; }
    for (int core = 0; core < 2; core++) {
        bench_t b = {.lut = lut, .out = out, .g = g, .t = t, .done = xSemaphoreCreateBinary()};
        xTaskCreatePinnedToCore(bench_task, "bench", 4096, &b, 5, NULL, core);
        xSemaphoreTake(b.done, portMAX_DELAY);
        vSemaphoreDelete(b.done);
        printf("core %d: LUT build %lu us, %d lines %lu us; PSRAM read of the input %lu us, write of the output %lu us; from internal RAM (scaled) %lu us\n", b.core, (unsigned long)b.lut_us, LINES / 2, (unsigned long)b.gen_us, (unsigned long)b.rd_us, (unsigned long)b.wr_us, (unsigned long)b.int_us);
    }
out:
    heap_caps_free(lut); heap_caps_free(g); heap_caps_free(t); heap_caps_free(out);
    return 0;
}

// The engine's calling task: pinned to core 0, above the console, below the worker.
typedef struct { const plus_engine_cfg_t *cfg; plus_engine_stats_t *st; esp_err_t err; int core; SemaphoreHandle_t done; } run_job_t;
static void engine_task(void *arg)
{
    run_job_t *j = arg;
    j->core = xPortGetCoreID();
    j->err = plus_engine_run(j->cfg, j->st);
    xSemaphoreGive(j->done);
    vTaskDelete(NULL);
}

int spike_s3_cmd(int argc, char **argv)
{
    int hz = argc > 1 ? atoi(argv[1]) : 85;
    unsigned phases = argc > 2 ? (unsigned)atoi(argv[2]) : 1000;
    bool route = argc > 3 ? atoi(argv[3]) != 0 : true;
    const plus_wf_t *wf = &plus_wf_gc16;
    if (argc > 4 && !strcmp(argv[4], "gl16")) wf = &plus_wf_gl16;
    if (argc > 4 && !strcmp(argv[4], "du")) wf = &plus_wf_du;
    if (hz < 1 || hz > 85) { printf("hz must be 1..85\n"); return 1; }
    if (phases < 1 || phases > 5000) { printf("phases 1..5000\n"); return 1; }
    uint32_t period = (uint32_t)((1000000 + hz - 1) / hz);
    if (period < PLUS_ENGINE_MIN_PERIOD_US) period = PLUS_ENGINE_MIN_PERIOD_US;

    gpio_set_level(PLUS_PIN_XOE, 0);
    gpio_set_level(PLUS_PIN_MODE, 0);
    if (!rails_off()) {
        uint8_t o;
        plus_pwr_force_off(&o);
        printf("S3 refused: rails not verified off (TCA ctrl bits or TPS ACK); forced off, out0 0x%02x\n", o);
        return 1;
    }

    size_t frame = (size_t)LINES * LINE_BYTES, img = frame * 2;
    size_t int_free0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t int_largest0 = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    uint8_t *glass = heap_caps_aligned_alloc(64, img, MALLOC_CAP_SPIRAM);
    uint8_t *target = heap_caps_aligned_alloc(64, img, MALLOC_CAP_SPIRAM);
    uint8_t *buf[2] = {heap_caps_aligned_calloc(64, 1, frame, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA),
                       heap_caps_aligned_calloc(64, 1, frame, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA)};
    size_t max_slots = phases * 2 + 64;
    int64_t *ts = heap_caps_calloc(max_slots, sizeof *ts, MALLOC_CAP_SPIRAM);
    int rc = 1;
    bool bus_up = false;
    if (!glass || !target || !buf[0] || !buf[1] || !ts) { printf("PSRAM alloc failed\n"); goto out; }
    // Random levels everywhere: every LUT index pattern is exercised; DU targets 0/15 only.
    uint32_t seed = esp_random() | 1;
    for (size_t i = 0; i < img; i += 4) {
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
        uint32_t r = seed;
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
        uint32_t q = seed;
        memcpy(glass + i, &r, 4);
        if (wf == &plus_wf_du) q = (q & 0x11111111u) * 15u;
        memcpy(target + i, &q, 4);
    }

    plus_bus_cfg_t bc = {.xcl_hz = 20000000, .line_bytes = LINE_BYTES, .lines = LINES, .xle_clocks = 9,
                         .front_porch = 4, .tail_clocks = 21, .ckv_extra_lines = 5, .route_pads = route};
    if (!counters_init()) printf("PCNT setup failed\n");
    esp_err_t err = plus_bus_init(&bc, buf);
    if (err) { printf("bus init: %s\n", esp_err_to_name(err)); goto out; }
    bus_up = true;
    const plus_bus_info_t *bi = plus_bus_info();
    size_t int_after_bus = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    printf("bus: XCL %lu Hz, line %lu ns, CKV tick %lu Hz period %lu high %lu ticks, %u DMA nodes/chain, align ext %u int %u\n",
           (unsigned long)bi->xcl_hz_actual, (unsigned long)bi->line_ns, (unsigned long)bi->ckv_tick_hz,
           (unsigned long)bi->ckv_period_ticks, (unsigned long)bi->ckv_high_ticks, (unsigned)bi->dma_nodes_per_chain,
           (unsigned)bi->ext_align, (unsigned)bi->int_align);

    int xb = cnt_get(&cx), cb = cnt_get(&cc), sb = cnt_get(&cs);
    // Single no-drive scans first: frame time start -> VSYNC_END (about 11.6 ms expected at 20 MHz).
    for (int i = 0; i < 3; i++) {
        plus_bus_reset_stats();
        plus_bus_start(PLUS_BUS_ZERO);
        int64_t t0 = esp_timer_get_time();
        while (plus_bus_busy() && esp_timer_get_time() - t0 < 100000) vTaskDelay(1);
        plus_bus_stats_t bs;
        plus_bus_get_stats(&bs);
        printf("single scan %d: %s, SPV->VSYNC_END %lld us, start sequence %lu us, underruns %lu\n", i,
               plus_bus_busy() ? "NO END" : "ok", (long long)(bs.last_end_us - bs.last_start_us),
               (unsigned long)bi->start_us, (unsigned long)bs.underruns);
        if (plus_bus_busy()) { printf("frame did not end; stopping\n"); goto out; }
    }
    int x0 = cnt_get(&cx), c0 = cnt_get(&cc), s0 = cnt_get(&cs);
    if (route) printf("pad edges over 3 scans: XLE %d, CKV %d, SPV %d\n", x0 - xb, c0 - cb, s0 - sb);

    plus_bus_reset_stats();
    plus_engine_cfg_t ec = {.wf = wf, .phases = phases, .period_us = period, .glass = glass, .target = target,
                            .phase_buf = {buf[0], buf[1]}, .lines = LINES, .line_bytes = LINE_BYTES,
                            .worker_core = 1, .slot_ts = ts, .max_slots = max_slots,
                            .stall_phase = argc > 5 ? atoi(argv[5]) : -1, .stall_us = 5000};
    plus_engine_stats_t st;
    printf("engine: %s, %u phases at %d Hz (T = %lu us), route %d\n", wf->name, phases, hz,
           (unsigned long)period, route);
    run_job_t job = {.cfg = &ec, .st = &st, .done = xSemaphoreCreateBinary()};
    xTaskCreatePinnedToCore(engine_task, "plus_coord", 6144, &job, configMAX_PRIORITIES - 3, NULL, 0);
    xSemaphoreTake(job.done, portMAX_DELAY);
    vSemaphoreDelete(job.done);
    err = job.err;
    plus_bus_stats_t bs;
    plus_bus_get_stats(&bs);
    size_t int_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    size_t int_after_run = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    int x1 = cnt_get(&cx) - x0, c1 = cnt_get(&cc) - c0, s1 = cnt_get(&cs) - s0;

    // Period statistics over consecutive SPV edges.
    unsigned n = st.slots < max_slots ? st.slots : (unsigned)max_slots;
    double sum = 0, sum2 = 0, dmin = 1e9, dmax = 0;
    unsigned nd = 0;
    for (unsigned i = 1; i < n; i++) {
        if (!ts[i] || !ts[i - 1]) continue;
        double d = (double)(ts[i] - ts[i - 1]);
        sum += d; sum2 += d * d; nd++;
        if (d < dmin) dmin = d;
        if (d > dmax) dmax = d;
    }
    double mean = nd ? sum / nd : 0, sd = nd ? sqrt(sum2 / nd - mean * mean) : 0;
    double jit = nd ? fmax(fabs(dmax - period), fabs(period - dmin)) / period * 100.0 : 0;
    printf("result: %s\n", esp_err_to_name(err));
    printf("slots %u: phases scanned %u, late (no-drive inserted) %u, refused (bus busy) %u, final no-drive %u\n",
           st.slots, st.phases_scanned, st.late, st.refused, st.final_zero);
    printf("SPV period over %u intervals: mean %.2f us (%.3f Hz), min %.0f, max %.0f, sd %.2f us; worst deviation %.3f %% of T\n",
           nd, mean, mean > 0 ? 1e6 / mean : 0, dmin, dmax, sd, jit);
    printf("bus: frames %lu, underruns %lu, refused %lu; msync errors %u\n", (unsigned long)bs.frames, (unsigned long)bs.underruns,
           (unsigned long)bs.refused, st.msync_errors);
    if (route) printf("pad edges in the run: XLE %d (%.2f per frame), CKV %d (%.2f), SPV %d (%.2f)\n", x1,
                      bs.frames ? (double)x1 / bs.frames : 0, c1, bs.frames ? (double)c1 / bs.frames : 0, s1,
                      bs.frames ? (double)s1 / bs.frames : 0);
    unsigned g = st.gen_count ? st.gen_count : 1;
    printf("generator over %u phases (split at line %u): LUT build mean %lu max %lu us\n", st.gen_count,
           (unsigned)st.split_line, (unsigned long)(st.lut_us_sum / g), (unsigned long)st.lut_us_max);
    printf("  core %d (lines 0..%u): gen mean %lu max %lu us, msync mean %lu max %lu us\n", job.core,
           (unsigned)st.split_line - 1, (unsigned long)(st.gen_us_sum[0] / g), (unsigned long)st.gen_us_max[0],
           (unsigned long)(st.sync_us_sum[0] / g), (unsigned long)st.sync_us_max[0]);
    printf("  core 1 (lines %u..%d): gen mean %lu max %lu us, msync mean %lu max %lu us\n", (unsigned)st.split_line,
           LINES - 1, (unsigned long)(st.gen_us_sum[1] / g), (unsigned long)st.gen_us_max[1],
           (unsigned long)(st.sync_us_sum[1] / g), (unsigned long)st.sync_us_max[1]);
    printf("  trigger -> ready mean %lu max %lu us\n", (unsigned long)(st.ready_us_sum / g), (unsigned long)st.ready_us_max);
    printf("internal RAM: free before %u (largest %u), bus took %u (estimate %u), after run %u, engine estimate %u, min ever %u\n",
           (unsigned)int_free0, (unsigned)int_largest0, (unsigned)(int_free0 - int_after_bus),
           (unsigned)bi->internal_bytes, (unsigned)int_after_run, (unsigned)st.internal_bytes, (unsigned)int_min);
    rc = err == ESP_OK ? 0 : 1;

out:
    (void)cnt_del;
    if (bus_up) plus_bus_deinit();
    gpio_set_level(PLUS_PIN_XOE, 0);
    gpio_set_level(PLUS_PIN_MODE, 0);
    heap_caps_free(glass); heap_caps_free(target); heap_caps_free(buf[0]); heap_caps_free(buf[1]); heap_caps_free(ts);
    printf("after: rails %s, internal free %u\n", rails_off() ? "off (verified)" : "NOT VERIFIED OFF",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    return rc;
}

// s3data: does the data reach the pads? D0 stays on its IOMUX route (the counter reads the pad input), each phase
// buffer is filled by the CPU with a known pattern,
// written back with esp_cache_msync and scanned once; rising edges on D0 are counted. Rails off, XOE/MODE low.
static int fill_scan_count(uint8_t *buf, int chain, size_t frame, uint8_t a, uint8_t b, uint8_t c, uint8_t d, cnt_t *k)
{
    for (size_t i = 0; i < frame; i += 4) { buf[i] = a; buf[i + 1] = b; buf[i + 2] = c; buf[i + 3] = d; }
    esp_err_t err = esp_cache_msync(buf, frame, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    if (err) { printf("msync: %s\n", esp_err_to_name(err)); return -1; }
    int before = cnt_get(k);
    plus_bus_start(chain);
    int64_t t0 = esp_timer_get_time();
    while (plus_bus_busy() && esp_timer_get_time() - t0 < 100000) vTaskDelay(1);
    if (plus_bus_busy()) return -2;
    return cnt_get(k) - before;
}

int spike_s3data_cmd(int argc, char **argv)
{
    (void)argc; (void)argv;
    gpio_set_level(PLUS_PIN_XOE, 0);
    gpio_set_level(PLUS_PIN_MODE, 0);
    if (!rails_off()) { printf("refused: rails not verified off\n"); return 1; }
    size_t frame = (size_t)LINES * LINE_BYTES;
    uint8_t *buf[2] = {heap_caps_aligned_calloc(64, 1, frame, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA),
                       heap_caps_aligned_calloc(64, 1, frame, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA)};
    int rc = 1;
    if (!buf[0] || !buf[1]) { printf("alloc failed\n"); goto out; }
    plus_bus_cfg_t bc = {.xcl_hz = 20000000, .line_bytes = LINE_BYTES, .lines = LINES, .xle_clocks = 9,
                         .front_porch = 4, .tail_clocks = 21, .ckv_extra_lines = 5, .route_pads = true};
    if (!counters_init()) { printf("PCNT setup failed\n"); goto out; }
    if (plus_bus_init(&bc, buf) != ESP_OK) { printf("bus init failed\n"); goto out; }
    struct { const char *name; int chain; uint8_t p[4]; long expect; } t[] = {
        {"01 00 01 00, buffer 0", 0, {1, 0, 1, 0}, (long)LINES * LINE_BYTES / 2},
        {"01 00 00 00, buffer 1", 1, {1, 0, 0, 0}, (long)LINES * LINE_BYTES / 4},
        {"00 00 00 01, buffer 0 (rewritten)", 0, {0, 0, 0, 1}, (long)LINES * LINE_BYTES / 4},
    };
    rc = 0;
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        int n = fill_scan_count(buf[t[i].chain], t[i].chain, frame, t[i].p[0], t[i].p[1], t[i].p[2], t[i].p[3], &cd);
        printf("pattern %s: D0 rising edges %d, expected %ld -> %s\n", t[i].name, n, t[i].expect,
               n == t[i].expect ? "ok" : "MISMATCH");
        if (n != t[i].expect) rc = 1;
    }
    int before = cnt_get(&cd);
    plus_bus_start(PLUS_BUS_ZERO);
    int64_t t0 = esp_timer_get_time();
    while (plus_bus_busy() && esp_timer_get_time() - t0 < 100000) vTaskDelay(1);
    int nz = cnt_get(&cd) - before;
    printf("no-drive chain: D0 rising edges %d, expected 0 -> %s\n", nz, nz == 0 ? "ok" : "MISMATCH");
    if (nz) rc = 1;
    plus_bus_stats_t bs;
    plus_bus_get_stats(&bs);
    printf("underruns %lu\n", (unsigned long)bs.underruns);
    plus_bus_deinit();
out:
    heap_caps_free(buf[0]); heap_caps_free(buf[1]);
    gpio_set_level(PLUS_PIN_XOE, 0);
    gpio_set_level(PLUS_PIN_MODE, 0);
    printf("after: rails %s\n", rails_off() ? "off (verified)" : "NOT VERIFIED OFF");
    return rc;
}
