// S4 first light (design/004 §7): init recovery (balanced black/white push frames, then GC16 white -> white),
// then CLEAN (GC16) to black, then GC16 back to white. Each refresh: vendor power-up (§4.2 steps 1-8), step 9
// (XSTL high, then XOE high; MODE high at scan start), the phase engine at 85 Hz with a PWR_GOOD check per slot,
// power-down with read-back (§4.3). Rails are off at every wait point.
//
//   s4                  real run: XOE goes high, the glass is driven. Waits for volume + before each step.
//   s4 dry              identical sequence and timing, XOE held low; waits for the keys too.
//   s4 dry auto [abort_at] [pgfail_phase]
//                       no key presses: each wait passes after 0.5 s; abort_at = step (1..3) at which volume -
//                       is simulated; pgfail_phase = phase at which the PWR_GOOD check is made to fail (abort path).
// At any wait, volume - ends the stage (rails are already off).
//
// S5 geometry (design/004 §7) uses the same runner and options (`s5`, `s5 dry`, `s5 dry auto ...`): recovery to
// white, GC16 white -> test image (s5_pattern.h), the image stays while the user answers, GC16 image -> white.
//
// S6 modes (`s6`, same options, 5 waits): recovery to white; GL16 white -> 16-level ramp; DU ramp -> page A, then
// A/B five more times (no waits between); a box in the middle updated with a region: GC16 -> checkerboard, GL16 ->
// gray 7, DU -> back to the page (no waits between); the page stays; GC16 -> white. Each scan is checked against
// (phases + 1) x T within 10 % (s6_pattern.h for the pictures).
//
// S7 calibration (`s7`, same options, 5 waits): recovery; the card (s7_card.h) by CLEAN from white, by GRAY from
// white (after CLEAN to white), by GRAY from flat gray 7 (after CLEAN to gray 7), each staying for photos; GC16 ->
// white. `s7ramp m0 .. m15 [dry ...]`: recovery, GL16 white -> ramp through the map, look, GC16 -> white.
//
// S8 abort and recovery (`s8`, same options, 5 waits): recovery; GC16 -> page A; GC16 page A -> page B with the
// PWR_GOOD check forced to fail at check S8_ABORT_CHECK (XOE low at once, engine stops, power-down), timed and
// bounded; then the recovery sequence and GC16 white -> page B; the page stays; GC16 -> white.
//
// S9 soak (`s9`, same options, 3 waits): recovery; 200 mixed refreshes (8 kinds in turn: CLEAN, FAST, GRAY, region),
// the second 100 with a flash-streaming load on both cores at priority 1; 200 GL16 toggles of the box between white
// and gray 4, then CLEAN to white; page A for an hour with the rails off (10 s in a dry run), then CLEAN to white;
// the user looks for ghosts on white, then on gray 8. Late slots are counted, not fatal, in this stage.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_heap_caps.h"
#include "esp_rom_gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/lcd_periph.h"

#include "plus_bus.h"
#include "plus_engine.h"
#include "plus_pins.h"
#include "plus_power.h"
#include "plus_waveforms.h"
#include "s5_pattern.h"
#include "s6_pattern.h"
#include "s7_card.h"
#include "spike_s3.h"

#define LINES 684
#define LINE_BYTES 304
#define PERIOD_US 11765u          // 85 Hz
#define VCOM_MV 1200              // vendor default EPD_VCOM_MV ([source] VB/config.h:20), as in S2
#define WHITE 0xFF                // two pixels at waveform level 15
#define BLACK 0x00                // level 0
#define STAGE_RAMP 70             // run_stage code of `s7ramp`
// S8: the PWR_GOOD check is made to fail once this many checks have passed in the aborted refresh (about phase 20
// of 48), and abort -> power-down done must stay within the bound (S2/S4 power-down ≈ 225 ms incl. the wait for
// the TPS to stop answering, plus at most one slot and the frame in flight).
#define S8_ABORT_CHECK 20
#define S8_ABORT_STR "20"
#define S8_OFF_BOUND_MS 300
// S9 soak (design/004 §7): mixed refreshes, GRAY toggles of the box, static image time.
#define S9_MIXED 200
#define S9_TOGGLES 200
#define S9_STATIC_S 3600

// Recovery push frames: PUSH_CYCLES x (PUSH_N black, PUSH_N white); every pixel gets the same code, so the
// net drive is 0 by construction (design/004 §4.4). The vendor's clear is 3 x (10 black, 10 white, 3 none)
// ([source] VD/render.c:320-337) with shorter frames; the counts here are first-light values, tuned in S8.
#define PUSH_CYCLES 2
#define PUSH_N 15
#define PUSH_PHASES (PUSH_CYCLES * 2 * PUSH_N)
static uint8_t s_push_codes[PUSH_PHASES * 64];
static plus_wf_t s_push_wf = {.name = "PUSH", .phases = PUSH_PHASES, .codes = s_push_codes, .crc32 = 0};

typedef struct {
    bool dry, autorun;
    int steps;             // number of waits in the stage (for the prompts)
    int abort_at;          // auto: simulated volume - at this wait (0 = none)
    int pgfail_phase;      // check fails once this many checks have passed in a refresh (-1 = never)
    uint8_t *glass, *target, *buf[2];
    int64_t *ts;
    size_t max_slots;
    // per refresh
    unsigned checks;
    bool check_failed;
    esp_err_t check_err;
    int64_t abort_us;      // when the check failed (XOE dropped), esp_timer time
    int64_t engine_end_us, down_end_us;
} s4_t;

static bool rails_off(void)
{
    plus_tca_snap_t t;
    esp_err_t e = plus_tca_snapshot(&t);
    if (e != ESP_OK) { printf("  (rails check: TCA read %s)\n", esp_err_to_name(e)); return false; }
    if (t.out0 & PLUS_TCA_CTRL_MASK) { printf("  (rails check: TCA out0 0x%02x)\n", t.out0); return false; }
    e = i2c_master_probe(spike_bus(), PLUS_I2C_TPS, 20);
    if (e == ESP_OK) printf("  (rails check: TPS still answers)\n");
    return e != ESP_OK;
}

static void buzz(int ms)
{
    plus_tca_motor(true);
    vTaskDelay(pdMS_TO_TICKS(ms));
    plus_tca_motor(false);
}

// Volume + (P10) = 1, volume - (P11) = -1. No timeout. A key counts after 3 equal reads 10 ms apart, and the
// function returns only after it is released (same debounce).
static int wait_key(s4_t *c, int step, const char *what)
{
    printf("\n=== step %d/%d: %s\n=== rails are off. volume + = start this step, volume - = stop the stage\n", step,
           c->steps, what);
    if (c->autorun) {
        vTaskDelay(pdMS_TO_TICKS(500));
        int k = (c->abort_at == step) ? -1 : 1;
        printf("(auto) %s\n", k > 0 ? "volume +" : "volume -");
        return k;
    }
    buzz(50);
    int stable = 0, last = 0;
    bool reported = false;
    // Edge-triggered: first both keys released for 200 ms, then a press held for 100 ms. A key that reads down at
    // the prompt never counts as the answer (the first glass run accepted three presses nobody made).
    for (int rel = 0; rel < 20;) {
        uint8_t in1 = 0;
        if (plus_tca_in1(&in1) == ESP_OK && (in1 & 3) == 3) rel++;
        else rel = 0;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    for (;;) {
        uint8_t in1 = 0xFF;
        if (plus_tca_in1(&in1) != ESP_OK) {
            if (!reported) printf("(TCA read failed, retrying)\n");
            reported = true;
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        int k = !(in1 & 1) ? 1 : !(in1 & 2) ? -1 : 0;
        stable = (k == last) ? stable + 1 : 1;
        last = k;
        if (k && stable >= 10) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    int key = last;
    for (stable = 0; stable < 3;) {
        uint8_t in1 = 0;
        if (plus_tca_in1(&in1) == ESP_OK && (in1 & 3) == 3) stable++;
        else stable = 0;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    printf("%s\n", key > 0 ? "volume +" : "volume -");
    return key;
}

// keys [secs] [buzz]: print every change of TCA input port 1 (P10 = bit 0, P11 = bit 1) for secs seconds, read
// every 2 ms; with buzz, pulse the motor 50 ms every second to see whether it disturbs the key lines.
int spike_keys_cmd(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 10;
    bool bz = argc > 2;
    int64_t t0 = esp_timer_get_time(), next_bz = t0;
    int prev = -1, reads = 0, fails = 0;
    while (esp_timer_get_time() - t0 < (int64_t)secs * 1000000) {
        if (bz && esp_timer_get_time() >= next_bz) { printf("%7lld ms buzz\n", (esp_timer_get_time() - t0) / 1000); buzz(50); next_bz += 1000000; }
        uint8_t in1 = 0;
        if (plus_tca_in1(&in1) != ESP_OK) { fails++; vTaskDelay(pdMS_TO_TICKS(2)); continue; }
        reads++;
        if (in1 != prev) { printf("%7lld ms in1 0x%02x  P10 %d P11 %d\n", (esp_timer_get_time() - t0) / 1000, in1, in1 & 1, (in1 >> 1) & 1); prev = in1; }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    printf("keys: %d reads, %d failed\n", reads, fails);
    return 0;
}

// Once per slot, after the phase is ready: PWR_GOOD still high? On any doubt, XOE low at once.
static bool pg_check(void *arg)
{
    s4_t *c = arg;
    bool pg = false;
    esp_err_t err = plus_tca_pg(&pg);
    bool inject = c->pgfail_phase >= 0 && (int)c->checks == c->pgfail_phase;
    c->checks++;
    if (err != ESP_OK || !pg || inject) {
        gpio_set_level(PLUS_PIN_XOE, 0);
        c->abort_us = esp_timer_get_time();
        c->check_failed = true;
        c->check_err = err != ESP_OK ? err : inject ? ESP_ERR_INVALID_RESPONSE : ESP_ERR_INVALID_STATE;
        return false;
    }
    return true;
}

typedef struct { const plus_engine_cfg_t *cfg; plus_engine_stats_t *st; esp_err_t err; SemaphoreHandle_t done; } job_t;
static void engine_task(void *arg)
{
    job_t *j = arg;
    j->err = plus_engine_run(j->cfg, j->st);
    xSemaphoreGive(j->done);
    vTaskDelete(NULL);
}

static void print_down(const plus_pwr_down_report_t *d)
{
    if (d->already_off) { printf("  power-down: already off (TCA out0 0x%02x)\n", d->out0); return; }
    printf("  power-down: %s, PWR_GOOD fell %d after %lu us, rails register 0 %d after %lu us, INT1 0x%02x INT2 0x%02x,"
           " TCA out0 0x%02x (P00-P02 %s)\n",
           esp_err_to_name(d->err), d->pg_fell, (unsigned long)d->pg_pin_fall_us, d->rails_reg_off,
           (unsigned long)d->pg_reg_off_us, d->int1, d->int2, d->out0, (d->out0 & PLUS_TCA_CTRL_MASK) ? "NOT LOW" : "low");
    printf("  TPS asleep (no I2C answer) %d, %lu us after WAKEUP low\n", d->tps_asleep, (unsigned long)d->sleep_us);
}

// One refresh. `from` / `to`: fill glass / target with that byte (both pixels of a byte one level), or KEEP to use
// what the caller put there. `rg`: native region (NULL = whole screen); outside it every phase is no-drive.
#define KEEP (-1)
static unsigned s_dur_fail;   // refreshes whose scan time missed (phases + 1) x T by more than 10 % (S6 criterion)
// S9: totals over many refreshes; late slots are counted instead of stopping the stage when s_late_ok is set (a
// late phase is safe, design/004 §3.3; refused starts and underruns still stop it).
static struct {
    unsigned n, late, refused, underruns, msync, late_refreshes, dur_fail;
    uint32_t ready_max, check_max, scan_ms_max_gc16, scan_ms_max_du, down_ms_max;
} s_agg;
static bool s_late_ok;
static esp_err_t refresh_rg(s4_t *c, const char *name, const plus_wf_t *wf, int from, int to, const s6_region_t *rg)
{
    size_t img = (size_t)LINES * LINE_BYTES * 2;
    if (from != KEEP) memset(c->glass, from, img);
    if (to != KEEP) memset(c->target, to, img);
    printf("-- refresh %s: %s, %u phases + 1 no-drive, XOE %s\n", name, wf->name, wf->phases,
           c->dry ? "held LOW (dry)" : "HIGH");
    if (!rails_off()) { printf("  refused: rails not verified off before power-up\n"); return ESP_ERR_INVALID_STATE; }

    plus_pwr_up_cfg_t pc = {.vcom_mv = VCOM_MV, .pg_deadline_us = 200000, .pgreg_deadline_us = 200000,
                            .guard_ms = (uint32_t)((wf->phases + 1) * (uint64_t)PERIOD_US / 1000) + 1000};
    plus_pwr_up_report_t up;
    int64_t t0 = esp_timer_get_time();
    esp_err_t err = plus_pwr_up(&pc, &up);
    printf("  power-up: %s (step %d), REVID 0x%02x, PWRUP->P07 %lu us, ->PG 0xFA %lu us, guard %lu ms\n",
           esp_err_to_name(err), up.failed_step, up.revid, (unsigned long)up.pg_pin_us, (unsigned long)up.pg_reg_us,
           (unsigned long)pc.guard_ms);
    if (err != ESP_OK) {
        if (up.down_ran) print_down(&up.down);
        return err;
    }

    // Step 9: XSTL high (the LCD DE output, idle high), then XOE high; MODE high at scan start.
    gpio_set_level(PLUS_PIN_XSTL, 1);
    esp_rom_gpio_connect_out_signal(PLUS_PIN_XSTL, soc_lcd_rgb_signals[0].de_sig, false, false);
    if (!c->dry) gpio_set_level(PLUS_PIN_XOE, 1);
    gpio_set_level(PLUS_PIN_MODE, 1);

    c->checks = 0;
    c->abort_us = 0;
    c->check_failed = false;
    c->check_err = ESP_OK;
    plus_bus_reset_stats();
    memset(c->ts, 0, c->max_slots * sizeof *c->ts);
    plus_engine_cfg_t ec = {.wf = wf, .phases = wf->phases, .period_us = PERIOD_US, .glass = c->glass,
                            .target = c->target, .phase_buf = {c->buf[0], c->buf[1]}, .lines = LINES,
                            .line_bytes = LINE_BYTES, .worker_core = 1, .slot_ts = c->ts, .max_slots = c->max_slots,
                            .stall_phase = -1, .check = pg_check, .check_arg = c};
    if (rg) {
        ec.region_y0 = rg->y0; ec.region_y1 = rg->y1; ec.region_col0 = rg->col0; ec.region_col1 = rg->col1;
        printf("  region: native lines %u..%u, bus columns %u..%u (pixels %u..%u)\n", rg->y0, rg->y1 - 1, rg->col0,
               rg->col1 - 1, rg->col0 * 4u, rg->col1 * 4u - 1);
    }
    plus_engine_stats_t st;
    job_t job = {.cfg = &ec, .st = &st, .done = xSemaphoreCreateBinary()};
    int64_t t1 = esp_timer_get_time();
    xTaskCreatePinnedToCore(engine_task, "plus_coord", 6144, &job, configMAX_PRIORITIES - 3, NULL, 0);
    xSemaphoreTake(job.done, portMAX_DELAY);
    vSemaphoreDelete(job.done);
    int64_t t2 = esp_timer_get_time();

    plus_pwr_down_report_t down;
    plus_pwr_down(&down);   // XOE, MODE, SPV low first, then XSTL, then the rails
    int64_t t3 = esp_timer_get_time();
    c->engine_end_us = t2;
    c->down_end_us = t3;

    plus_bus_stats_t bs;
    plus_bus_get_stats(&bs);
    unsigned n = st.slots < c->max_slots ? st.slots : (unsigned)c->max_slots;
    double sum = 0, dmin = 1e9, dmax = 0;
    unsigned nd = 0;
    for (unsigned i = 1; i < n; i++) {
        if (!c->ts[i] || !c->ts[i - 1]) continue;
        double d = (double)(c->ts[i] - c->ts[i - 1]);
        sum += d; nd++;
        if (d < dmin) dmin = d;
        if (d > dmax) dmax = d;
    }
    printf("  engine: %s%s; slots %u, phases %u/%u, late %u, refused %u, final no-drive %u; frames %lu, underruns %lu,"
           " msync errors %u\n", esp_err_to_name(job.err), st.aborted ? " (ABORTED by PWR_GOOD check)" : "", st.slots,
           st.phases_scanned, wf->phases, st.late, st.refused, st.final_zero, (unsigned long)bs.frames,
           (unsigned long)bs.underruns, st.msync_errors);
    printf("  SPV period over %u intervals: mean %.2f us, min %.0f, max %.0f; slot->ready max %lu us; PWR_GOOD checks %u"
           " (max %lu us)%s\n", nd, nd ? sum / nd : 0, nd ? dmin : 0, dmax, (unsigned long)st.ready_us_max, st.checks,
           (unsigned long)st.check_us_max, c->check_failed ? " -> check FAILED" : "");
    if (c->check_failed) printf("  check failure: %s\n", esp_err_to_name(c->check_err));
    printf("  times: power-up %lld ms, scan %lld ms, power-down %lld ms, total %lld ms\n", (long long)((t1 - t0) / 1000),
           (long long)((t2 - t1) / 1000), (long long)((t3 - t2) / 1000), (long long)((t3 - t0) / 1000));
    double expect_ms = (wf->phases + 1) * (double)PERIOD_US / 1000.0, scan_ms = (double)(t2 - t1) / 1000.0;
    bool dur_ok = scan_ms <= expect_ms * 1.1 && scan_ms >= expect_ms * 0.9;
    if (!dur_ok) s_dur_fail++;
    printf("  duration: scan %.1f ms vs (%u + 1) x T = %.1f ms -> %s (within 10 %%)\n", scan_ms, wf->phases, expect_ms,
           dur_ok ? "ok" : "OUT");
    print_down(&down);
    bool off = rails_off();
    printf("  after: rails %s\n", off ? "off (verified)" : "NOT VERIFIED OFF");
    s_agg.n++;
    s_agg.late += st.late; s_agg.refused += st.refused; s_agg.underruns += bs.underruns;
    s_agg.msync += st.msync_errors; s_agg.late_refreshes += st.late != 0; s_agg.dur_fail += !dur_ok;
    if (st.ready_us_max > s_agg.ready_max) s_agg.ready_max = st.ready_us_max;
    if (st.check_us_max > s_agg.check_max) s_agg.check_max = st.check_us_max;
    uint32_t *smax = wf->phases > 30 ? &s_agg.scan_ms_max_gc16 : &s_agg.scan_ms_max_du;
    if ((uint32_t)scan_ms > *smax) *smax = (uint32_t)scan_ms;
    if ((uint32_t)((t3 - t2) / 1000) > s_agg.down_ms_max) s_agg.down_ms_max = (uint32_t)((t3 - t2) / 1000);
    if (job.err != ESP_OK) return job.err;
    if (down.err != ESP_OK || !off) return down.err ? down.err : ESP_ERR_INVALID_STATE;
    if ((st.late && !s_late_ok) || st.refused || bs.underruns) return ESP_ERR_INVALID_RESPONSE;
    return ESP_OK;
}

static esp_err_t refresh(s4_t *c, const char *name, const plus_wf_t *wf, int from, int to)
{
    return refresh_rg(c, name, wf, from, to, NULL);
}

// S6 step: target already holds the new picture (equal to glass outside rg); on success glass takes it.
static esp_err_t show(s4_t *c, const char *name, const plus_wf_t *wf, const s6_region_t *rg)
{
    esp_err_t err = refresh_rg(c, name, wf, KEEP, KEEP, rg);
    if (err == ESP_OK) memcpy(c->glass, c->target, (size_t)LINES * LINE_BYTES * 2);
    return err;
}

static const char S6_FLIPS_NOTE[] =
    "=== The screen turns between two pages 6 times on its own: page A has its black square at the top LEFT, page B\n"
    "=== at the top RIGHT, and every second bar on page B is short. It ends on page B.\n";
static const char S6_BOX_NOTE[] =
    "=== Only a box in the middle of the page is updated, three times on its own: a checkerboard (CLEAN, the box\n"
    "=== flashes), a flat gray (GRAY), then back to the page (FAST). Watch the rest of the screen: it should not\n"
    "=== flash or change at all, also next to the box edges.\n";
static const char S6_QUESTIONS[] =
    "\n=== S6: what to report (any time, the picture stays with rails off):\n"
    "===  Q1 Ramp: from black at the top to white at the bottom, how many distinct gray bands can you tell apart?\n"
    "===     Any band that looks uneven or streaky?\n"
    "===  Q2 Flips: did each page turn come out clean? Any leftover shadow of the other page's square or bars?\n"
    "===  Q3 Box: did anything OUTSIDE the box flash or change during the three box updates? Is the page whole again\n"
    "===     at the end (bars continuous across where the box was)?\n";

// S9 background load: one task per core at priority 1 (below the engine, above IDLE) streams a 512 KB table that
// lives in flash, one load per 64 B line, so every load misses the cache and fetches from flash (research/007 §4.9:
// flash traffic slows the other core's PSRAM misses about 3x). It runs only while the engine's tasks wait.
#define HOG_WORDS (512 * 1024 / 4)
static const uint32_t s_hog_rodata[HOG_WORDS] = {[0] = 1, [HOG_WORDS - 1] = 2};   // in flash (.rodata)
static volatile bool s_hog_run;
static volatile uint32_t s_hog_sink, s_hog_passes[2];
static TaskHandle_t s_hog_task[2];
static void hog_task(void *arg)
{
    int core = (int)(intptr_t)arg;
    while (s_hog_run) {
        uint32_t s = 0;
        for (size_t i = 0; i < HOG_WORDS; i += 16) s += s_hog_rodata[i];
        s_hog_sink += s;
        s_hog_passes[core]++;
        vTaskDelay(1);   // let IDLE run (task watchdog)
    }
    s_hog_task[core] = NULL;
    vTaskDelete(NULL);
}
static void hog_start(void)
{
    s_hog_run = true;
    s_hog_passes[0] = s_hog_passes[1] = 0;
    for (int k = 0; k < 2; k++) xTaskCreatePinnedToCore(hog_task, "s9_hog", 3072, (void *)(intptr_t)k, 1, &s_hog_task[k], k);
}
static void hog_stop(void)
{
    s_hog_run = false;
    while (s_hog_task[0] || s_hog_task[1]) vTaskDelay(pdMS_TO_TICKS(10));
}

static void print_agg(const char *what)
{
    printf("=== %s: %u refreshes; late slots %u (in %u refreshes), refused %u, underruns %u, msync errors %u;"
           " scan max GC16/GL16 %lu ms, DU %lu ms; power-down max %lu ms; slot->ready max %lu us; PWR_GOOD check max"
           " %lu us; outside the 10 %% duration bound %u\n", what, s_agg.n, s_agg.late, s_agg.late_refreshes,
           s_agg.refused, s_agg.underruns, s_agg.msync, (unsigned long)s_agg.scan_ms_max_gc16,
           (unsigned long)s_agg.scan_ms_max_du, (unsigned long)s_agg.down_ms_max, (unsigned long)s_agg.ready_max,
           (unsigned long)s_agg.check_max, s_agg.dur_fail);
    memset(&s_agg, 0, sizeof s_agg);
}

static const char S9_LOOK[] =
    "\n=== S9: what to report. The screen was cleared with CLEAN after (1) 200 GRAY toggles of the middle box between\n"
    "=== white and gray 4, and (2) page A left standing for an hour. Look for a ghost of either: a rectangle in the\n"
    "=== middle, or page A's bars / black square at the top LEFT. First on white, then on a mid gray.\n";

static const char S7_PHOTO_NOTE[] =
    "=== Photograph the card now: phone, no flash, upright (touch keys at the bottom), the whole screen in the frame\n"
    "=== and square on, even light without glare on the glass, exposure and focus locked (long-press on the screen\n"
    "=== in the iPhone camera). 3 shots. Then press volume +.\n";

static const char S5_QUESTIONS[] =
    "\n=== S5: what to report while the test image is shown (hold the device upright, the three touch keys at the\n"
    "=== bottom; the image stays after the refresh, rails off, as long as you like):\n"
    "===  Q1 Which corner holds the BIG black square (about 10 mm)? Which corners hold the MEDIUM (about 5.5 mm)\n"
    "===     and the SMALL (about 2.7 mm) square?\n"
    "===  Q2 In the middle are two patterned panels side by side: one has ONE small square next to it, the other TWO.\n"
    "===     Which panel looks clean (thin lines straight; in the hatched strip the fine hatch runs parallel to the\n"
    "===     staircase of blocks at its end), and which looks broken (sawtooth lines, hatch crossing the blocks)?\n"
    "===     Answer ONE, TWO, both clean, or both broken. A phone camera zoom helps.\n"
    "===     (The fine checkerboard and the stripes at the far end look the same in both panels; that is expected.)\n";

static int run_stage(int stage, int argc, char **argv)
{
    s4_t c = {.pgfail_phase = -1, .steps = (stage == 6 || stage == 7 || stage == 8) ? 5 : 3};
    s_dur_fail = 0;
    uint8_t map[16];
    if (stage == STAGE_RAMP) {   // s7ramp m0 .. m15 [dry [auto ...]]: the map comes first
        if (argc < 17) { printf("usage: s7ramp m0 .. m15 [dry [auto [abort_at] [pgfail_phase]]]\n"); return 1; }
        for (int i = 0; i < 16; i++) {
            int v = atoi(argv[1 + i]);
            // Not required to be non-decreasing: on this panel levels 2 and 3 are lighter than 4 (S7).
            if (v < 0 || v > 15) { printf("map must be 16 levels 0..15\n"); return 1; }
            map[i] = (uint8_t)v;
        }
        argc -= 16; argv += 16;
    }
    c.dry = argc > 1 && !strcmp(argv[1], "dry");
    if (argc > 1 && !c.dry) { printf("usage: s%d | s%d dry | s%d dry auto [abort_at] [pgfail_phase]\n", stage, stage, stage); return 1; }
    c.autorun = c.dry && argc > 2 && !strcmp(argv[2], "auto");
    if (c.autorun && argc > 3) c.abort_at = atoi(argv[3]);
    if (c.autorun && argc > 4) c.pgfail_phase = atoi(argv[4]);

    gpio_set_level(PLUS_PIN_XOE, 0);
    gpio_set_level(PLUS_PIN_MODE, 0);
    if (!rails_off()) {
        uint8_t o;
        plus_pwr_force_off(&o);
        printf("S%d refused: rails not verified off; forced off, out0 0x%02x\n", stage, o);
        return 1;
    }
    for (int i = 0; i < PUSH_PHASES; i++)
        memset(s_push_codes + i * 64, ((i / PUSH_N) & 1) ? 0xAA : 0x55, 64);   // 01 = black, 10 = white

    size_t frame = (size_t)LINES * LINE_BYTES, img = frame * 2;
    c.glass = heap_caps_aligned_alloc(64, img, MALLOC_CAP_SPIRAM);
    c.target = heap_caps_aligned_alloc(64, img, MALLOC_CAP_SPIRAM);
    c.buf[0] = heap_caps_aligned_calloc(64, 1, frame, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    c.buf[1] = heap_caps_aligned_calloc(64, 1, frame, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    c.max_slots = 256;
    c.ts = heap_caps_calloc(c.max_slots, sizeof *c.ts, MALLOC_CAP_SPIRAM);
    int rc = 1;
    bool bus_up = false;
    if (!c.glass || !c.target || !c.buf[0] || !c.buf[1] || !c.ts) { printf("PSRAM alloc failed\n"); goto out; }

    plus_bus_cfg_t bc = {.xcl_hz = 20000000, .line_bytes = LINE_BYTES, .lines = LINES, .xle_clocks = 9,
                         .front_porch = 4, .tail_clocks = 21, .ckv_extra_lines = 5, .route_pads = true};
    if (plus_bus_init(&bc, c.buf) != ESP_OK) { printf("bus init failed\n"); goto out; }
    bus_up = true;
    printf("S%d %s: VCOM -%d mV, 84.998 Hz grid (T = %u us), recovery %d x (%d black, %d white) push frames + GC16\n",
           stage, c.dry ? (c.autorun ? "DRY AUTO (XOE held low, no key presses)" : "DRY (XOE held low)") : "REAL (glass driven)",
           VCOM_MV, PERIOD_US, PUSH_CYCLES, PUSH_N, PUSH_N);

    esp_err_t err;
    if (wait_key(&c, 1, "recovery: the screen will flash several times (black/white pushes), then end white") < 0)
        goto stopped;
    err = refresh(&c, "1a recovery pushes", &s_push_wf, WHITE, WHITE);
    if (err == ESP_OK) err = refresh(&c, "1b GC16 white -> white", &plus_wf_gc16, WHITE, WHITE);
    if (err != ESP_OK) goto failed;
    if (stage == 4) {
        if (wait_key(&c, 2, "CLEAN (GC16) to black: the screen flashes, then ends black") < 0) goto stopped;
        err = refresh(&c, "2 GC16 white -> black", &plus_wf_gc16, WHITE, BLACK);
        if (err != ESP_OK) goto failed;
        if (wait_key(&c, 3, "CLEAN (GC16) back to white: the screen flashes, then ends white") < 0) goto stopped;
        err = refresh(&c, "3 GC16 black -> white", &plus_wf_gc16, BLACK, WHITE);
        if (err != ESP_OK) goto failed;
        printf("\n=== S4 sequence complete. Look: uniform white? any stripes or ghost of the black step?\n");
    } else if (stage == 7) {
        static const char *const what[3] = {
            "card 1/3, CLEAN from white (GC16): flashes, then the card with ONE mark at the bottom",
            "card 2/3, GRAY from white: CLEAN to white first, then GL16 to the card with TWO marks",
            "card 3/3, GRAY from mid gray: CLEAN to flat gray 7 first, then GL16 to the card with THREE marks"};
        for (int k = 0; k < 3; k++) {
            if (wait_key(&c, 2 + k, what[k]) < 0) goto stopped;
            char nm[48];
            if (k == 1) {
                memset(c.target, WHITE, img);
                err = show(&c, "3a GC16 card -> white", &plus_wf_gc16, NULL);
                if (err != ESP_OK) goto failed;
            } else if (k == 2) {
                memset(c.target, 0x77, img);
                err = show(&c, "4a GC16 card -> gray 7", &plus_wf_gc16, NULL);
                if (err != ESP_OK) goto failed;
            }
            s7_card(c.target, k + 1);
            snprintf(nm, sizeof nm, "%d%s %s -> card %d", 2 + k, k ? "b" : "", k ? "GL16" : "GC16", k + 1);
            err = show(&c, nm, k ? &plus_wf_gl16 : &plus_wf_gc16, NULL);
            if (err != ESP_OK) goto failed;
            printf("%s", S7_PHOTO_NOTE);
        }
        if (wait_key(&c, 5, "photos of card 3 done? volume + clears to white (CLEAN)") < 0) goto stopped;
        memset(c.target, WHITE, img);
        err = show(&c, "5 GC16 card -> white", &plus_wf_gc16, NULL);
        if (err != ESP_OK) goto failed;
        printf("\n=== S7 cards complete (screen white). Refreshes outside the 10 %% duration bound: %u\n", s_dur_fail);
    } else if (stage == 8) {   // S8 abort and recovery
        if (wait_key(&c, 2, "page A by CLEAN (GC16): flashes, then page A (black square top LEFT)") < 0) goto stopped;
        s6_page(c.target, 0);
        err = show(&c, "2 GC16 white -> page A", &plus_wf_gc16, NULL);
        if (err != ESP_OK) goto failed;
        if (wait_key(&c, 3, "CLEAN to page B, ABORTED at phase 20 of 48: the refresh stops half way, the screen is left"
                            " in a mixed state") < 0)
            goto stopped;
        s6_page(c.target, 1);
        int keep = c.pgfail_phase;
        c.pgfail_phase = S8_ABORT_CHECK;
        err = refresh_rg(&c, "3 GC16 page A -> page B, abort at check " S8_ABORT_STR, &plus_wf_gc16, KEEP, KEEP, NULL);
        c.pgfail_phase = keep;
        bool off = rails_off();
        bool aborted = err == ESP_ERR_INVALID_STATE && c.check_failed && c.abort_us;
        double to_engine = aborted ? (c.engine_end_us - c.abort_us) / 1000.0 : -1;
        double to_off = aborted ? (c.down_end_us - c.abort_us) / 1000.0 : -1;
        printf("  abort: %s; check %u failed; abort -> engine stopped %.1f ms, abort -> power-down done %.1f ms"
               " (bound %d ms); rails %s\n", aborted ? "as injected" : "NOT AS EXPECTED", c.checks - 1, to_engine,
               to_off, S8_OFF_BOUND_MS, off ? "off (verified)" : "NOT VERIFIED OFF");
        if (!aborted || !off || to_off > S8_OFF_BOUND_MS) { err = ESP_FAIL; goto failed; }
        // glass is now unknown: the next refresh is the recovery (balanced pushes, then GC16 to white).
        if (wait_key(&c, 4, "recovery (pushes, then CLEAN to white), then page B by CLEAN: look for any trace of the"
                            " aborted state or of page A") < 0)
            goto stopped;
        err = refresh(&c, "4a recovery pushes", &s_push_wf, WHITE, WHITE);
        if (err == ESP_OK) err = refresh(&c, "4b GC16 white -> white", &plus_wf_gc16, WHITE, WHITE);
        if (err != ESP_OK) goto failed;
        s6_page(c.target, 1);
        err = show(&c, "4c GC16 white -> page B", &plus_wf_gc16, NULL);
        if (err != ESP_OK) goto failed;
        if (wait_key(&c, 5, "page B stays (rails off). Report: any ghost? THEN volume + clears to white (CLEAN)") < 0)
            goto stopped;
        memset(c.target, WHITE, img);
        err = show(&c, "5 GC16 page B -> white", &plus_wf_gc16, NULL);
        if (err != ESP_OK) goto failed;
        printf("\n=== S8 sequence complete (screen white).\n");
    } else if (stage == 9) {   // S9 soak
        const int static_s = c.dry ? 10 : S9_STATIC_S;
        s6_region_t rg = s6_region(S6_BOX_PX, S6_BOX_PY, S6_BOX_W, S6_BOX_H);
        uint8_t *pageb = heap_caps_malloc(img, MALLOC_CAP_SPIRAM);
        if (!pageb) { printf("PSRAM alloc failed\n"); err = ESP_ERR_NO_MEM; goto failed; }
        s6_page(pageb, 1);
        memset(&s_agg, 0, sizeof s_agg);
        s_late_ok = true;
        // Part 1: 200 mixed refreshes, the second half with the flash load on both cores.
        printf("\n=== S9 part 1: %d mixed refreshes (CLEAN, GRAY, FAST, regions); flash load from refresh %d\n",
               S9_MIXED, S9_MIXED / 2 + 1);
        for (int i = 0; i < S9_MIXED && err == ESP_OK; i++) {
            if (i == S9_MIXED / 2) {
                print_agg("part 1a (no load)");
                hog_start();
            }
            char nm[48];
            int op = i % 8;
            const plus_wf_t *wf;
            const s6_region_t *r = NULL;
            memcpy(c.target, c.glass, img);
            switch (op) {
            case 0: s6_page(c.target, 0); wf = &plus_wf_gc16; break;
            case 1: s6_page(c.target, 1); wf = &plus_wf_du; break;
            case 2: s6_page(c.target, 0); wf = &plus_wf_du; break;
            case 3: s6_ramp(c.target); wf = &plus_wf_gl16; break;
            case 4: memcpy(c.target, pageb, img); wf = &plus_wf_gc16; break;
            case 5: s6_checker(c.target, S6_BOX_PX, S6_BOX_PY, S6_BOX_W, S6_BOX_H, 40); wf = &plus_wf_gc16; r = &rg; break;
            case 6: s6_rect(c.target, S6_BOX_PX, S6_BOX_PY, S6_BOX_W, S6_BOX_H, 7); wf = &plus_wf_gl16; r = &rg; break;
            default: s6_copy_rect(c.target, pageb, S6_BOX_PX, S6_BOX_PY, S6_BOX_W, S6_BOX_H); wf = &plus_wf_du; r = &rg; break;
            }
            snprintf(nm, sizeof nm, "S9.1 #%d/%d op %d%s", i + 1, S9_MIXED, op, i >= S9_MIXED / 2 ? " (load)" : "");
            err = show(&c, nm, wf, r);
        }
        if (s_hog_run) {
            hog_stop();
            printf("  flash load passes over 512 KB: core 0 %lu, core 1 %lu\n", (unsigned long)s_hog_passes[0],
                   (unsigned long)s_hog_passes[1]);
        }
        print_agg("part 1b (flash load on both cores)");
        if (err != ESP_OK) { heap_caps_free(pageb); goto failed; }
        // Part 2: GRAY toggles of the box between white and level 4, then CLEAN to white.
        printf("\n=== S9 part 2: %d GL16 toggles of the box, white <-> gray 4, then CLEAN to white\n", S9_TOGGLES);
        memset(c.target, WHITE, img);
        err = show(&c, "S9.2 GC16 -> white", &plus_wf_gc16, NULL);
        for (int i = 0; i < S9_TOGGLES && err == ESP_OK; i++) {
            char nm[40];
            memcpy(c.target, c.glass, img);
            s6_rect(c.target, S6_BOX_PX, S6_BOX_PY, S6_BOX_W, S6_BOX_H, (i & 1) ? 15 : 4);
            snprintf(nm, sizeof nm, "S9.2 toggle %d/%d -> %s", i + 1, S9_TOGGLES, (i & 1) ? "white" : "gray 4");
            err = show(&c, nm, &plus_wf_gl16, &rg);
        }
        if (err == ESP_OK) {
            memset(c.target, WHITE, img);
            err = show(&c, "S9.2 GC16 -> white (CLEAN after the toggles)", &plus_wf_gc16, NULL);
        }
        print_agg("part 2 (GRAY toggles)");
        heap_caps_free(pageb);
        if (err != ESP_OK) goto failed;
        // Part 3: page A stands still with the rails off, then CLEAN to white.
        s6_page(c.target, 0);
        err = show(&c, "S9.3 GC16 -> page A (static)", &plus_wf_gc16, NULL);
        if (err != ESP_OK) goto failed;
        printf("\n=== S9 part 3: page A stands for %d s (rails off)\n", static_s);
        for (int s = 0; s < static_s; s += 60) {
            vTaskDelay(pdMS_TO_TICKS((static_s - s < 60 ? static_s - s : 60) * 1000));
            if ((s / 60) % 5 == 4) printf("  %d s of %d\n", s + 60, static_s);
        }
        memset(c.target, WHITE, img);
        err = show(&c, "S9.3 GC16 page A -> white (CLEAN after the hour)", &plus_wf_gc16, NULL);
        print_agg("part 3 (static)");
        if (err != ESP_OK) goto failed;
        s_late_ok = false;
        printf("%s", S9_LOOK);
        if (wait_key(&c, 2, "look at the WHITE screen for a ghost; then volume + shows a mid gray (CLEAN)") < 0) goto stopped;
        memset(c.target, 0x88, img);
        err = show(&c, "S9.4 GC16 -> gray 8", &plus_wf_gc16, NULL);
        if (err != ESP_OK) goto failed;
        printf("%s", S9_LOOK);
        if (wait_key(&c, 3, "look at the GRAY screen for a ghost; then volume + clears to white (CLEAN)") < 0) goto stopped;
        memset(c.target, WHITE, img);
        err = show(&c, "S9.5 GC16 -> white", &plus_wf_gc16, NULL);
        if (err != ESP_OK) goto failed;
        printf("\n=== S9 sequence complete (screen white).\n");
    } else if (stage == STAGE_RAMP) {
        printf("map:");
        for (int i = 0; i < 16; i++) printf(" %u", map[i]);
        printf("\n");
        if (wait_key(&c, 2, "ramp through the map (GL16 from white): 16 bands, black at the top to white at the bottom")
            < 0)
            goto stopped;
        s7_ramp_map(c.target, map);
        err = show(&c, "2 GL16 white -> mapped ramp", &plus_wf_gl16, NULL);
        if (err != ESP_OK) goto failed;
        if (wait_key(&c, 3, "look at the ramp (even steps? any two bands the same?), then volume + clears to white") < 0)
            goto stopped;
        memset(c.target, WHITE, img);
        err = show(&c, "3 GC16 ramp -> white", &plus_wf_gc16, NULL);
        if (err != ESP_OK) goto failed;
        printf("\n=== ramp check complete (screen white).\n");
    } else if (stage == 6) {
        printf("%s", S6_QUESTIONS);
        if (wait_key(&c, 2, "GRAY ramp (GL16 from white): 16 bands from black at the top to white at the bottom") < 0)
            goto stopped;
        s6_ramp(c.target);
        err = show(&c, "2 GL16 white -> ramp", &plus_wf_gl16, NULL);
        if (err != ESP_OK) goto failed;
        printf("%s%s", S6_QUESTIONS, S6_FLIPS_NOTE);
        if (wait_key(&c, 3, "FAST page turns (DU): ramp -> A, then A/B five more times, ends on B") < 0) goto stopped;
        for (int i = 0; i < 6; i++) {
            char nm[40];
            snprintf(nm, sizeof nm, "3.%d DU -> page %c", i + 1, (i & 1) ? 'B' : 'A');
            s6_page(c.target, i & 1);
            err = show(&c, nm, &plus_wf_du, NULL);
            if (err != ESP_OK) goto failed;
            vTaskDelay(pdMS_TO_TICKS(400));
        }
        printf("%s%s", S6_QUESTIONS, S6_BOX_NOTE);
        if (wait_key(&c, 4, "box updates: checkerboard (CLEAN), gray (GRAY), back to the page (FAST); only the box") < 0)
            goto stopped;
        s6_region_t rg = s6_region(S6_BOX_PX, S6_BOX_PY, S6_BOX_W, S6_BOX_H);
        uint8_t *page = heap_caps_malloc(img, MALLOC_CAP_SPIRAM);
        if (!page) { printf("PSRAM alloc failed\n"); err = ESP_ERR_NO_MEM; goto failed; }
        memcpy(page, c.glass, img);
        memcpy(c.target, c.glass, img);
        s6_checker(c.target, S6_BOX_PX, S6_BOX_PY, S6_BOX_W, S6_BOX_H, 40);
        err = show(&c, "4a GC16 box -> checkerboard", &plus_wf_gc16, &rg);
        if (err == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(400));
            s6_rect(c.target, S6_BOX_PX, S6_BOX_PY, S6_BOX_W, S6_BOX_H, 7);
            err = show(&c, "4b GL16 box -> gray 7", &plus_wf_gl16, &rg);
        }
        if (err == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(400));
            s6_copy_rect(c.target, page, S6_BOX_PX, S6_BOX_PY, S6_BOX_W, S6_BOX_H);
            err = show(&c, "4c DU box -> page B", &plus_wf_du, &rg);
        }
        heap_caps_free(page);
        if (err != ESP_OK) goto failed;
        printf("%s", S6_QUESTIONS);
        if (wait_key(&c, 5, "the page stays (rails off). Report Q1-Q3, THEN press volume + to clear to white (CLEAN)") < 0)
            goto stopped;
        memset(c.target, WHITE, img);
        err = show(&c, "5 GC16 page -> white", &plus_wf_gc16, NULL);
        if (err != ESP_OK) goto failed;
        printf("\n=== S6 sequence complete (screen white). Refreshes outside the 10 %% duration bound: %u\n", s_dur_fail);
    } else {
        printf("%s", S5_QUESTIONS);
        if (wait_key(&c, 2, "test image (GC16 from white): the screen flashes, then shows squares and two panels") < 0)
            goto stopped;
        s5_fill_target(c.target);
        err = refresh(&c, "2 GC16 white -> test image", &plus_wf_gc16, WHITE, KEEP);
        if (err != ESP_OK) goto failed;
        printf("%s", S5_QUESTIONS);
        if (wait_key(&c, 3, "the image stays (rails off). Report Q1 and Q2, THEN press volume + to clear to white") < 0)
            goto stopped;
        s5_fill_target(c.glass);
        err = refresh(&c, "3 GC16 test image -> white", &plus_wf_gc16, KEEP, WHITE);
        if (err != ESP_OK) goto failed;
        printf("\n=== S5 sequence complete (screen white).\n");
    }
    if (!c.autorun) { buzz(80); vTaskDelay(pdMS_TO_TICKS(150)); buzz(80); }
    rc = 0;
    goto out;
failed:
    printf("\n=== S%d stopped on a failure: %s (rails down, see read-back above)\n", stage, esp_err_to_name(err));
    if (!c.autorun) buzz(400);
    goto out;
stopped:
    printf("\n=== S%d stopped by volume - (rails off)\n", stage);
    rc = 0;
out:
    if (s_hog_run) hog_stop();
    s_late_ok = false;
    if (bus_up) plus_bus_deinit();
    gpio_set_level(PLUS_PIN_XOE, 0);
    gpio_set_level(PLUS_PIN_MODE, 0);
    heap_caps_free(c.glass); heap_caps_free(c.target); heap_caps_free(c.buf[0]); heap_caps_free(c.buf[1]);
    heap_caps_free(c.ts);
    printf("S%d end: rails %s\n", stage, rails_off() ? "off (verified)" : "NOT VERIFIED OFF");
    return rc;
}

int spike_s4_cmd(int argc, char **argv) { return run_stage(4, argc, argv); }
int spike_s5_cmd(int argc, char **argv) { return run_stage(5, argc, argv); }
int spike_s6_cmd(int argc, char **argv) { return run_stage(6, argc, argv); }
int spike_s7_cmd(int argc, char **argv) { return run_stage(7, argc, argv); }
int spike_s7ramp_cmd(int argc, char **argv) { return run_stage(STAGE_RAMP, argc, argv); }
int spike_s8_cmd(int argc, char **argv) { return run_stage(8, argc, argv); }
int spike_s9_cmd(int argc, char **argv) { return run_stage(9, argc, argv); }
