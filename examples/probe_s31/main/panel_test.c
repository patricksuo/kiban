// `panel`: kiban/panel.h on the glass, one step per volume + (volume - stops). Hands-on: the user looks at each
// step. `panel auto` runs the same steps on the glass without waiting for keys (nobody needs to look).
//   1. init; first submit = recovery, then the whole frame with CLEAN (stats.recovered)
//   2. GRAY, whole screen: 16 bands, ink 0 (top) .. 15 (bottom)
//   3. FAST, whole screen: page of black bars
//   4. CLEAN, region: checkerboard box (portrait 172, 408, 340 x 400), nothing outside it changes
//   5. GRAY, region: the box gray 8
//   6. FAST, region: the box white with two black bars
//   7. CLEAN, whole screen: white; then deinit, init again (heap back), first submit recovers to white
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kiban/haptic.h"
#include "kiban/keys.h"
#include "kiban/panel.h"
#include "kiban/power.h"
#include "guard.h"
#include "panel_test.h"

#define W 684
#define H 1216
#define STRIDE (W / 2)
#define BOX_X 172
#define BOX_Y 408
#define BOX_W 340
#define BOX_H 400

static uint8_t *s_fb;

static void px(int x, int y, uint8_t ink)
{
    uint8_t *b = s_fb + (size_t)y * STRIDE + x / 2;
    *b = (x & 1) ? (uint8_t)((*b & 0xF0) | ink) : (uint8_t)((*b & 0x0F) | (ink << 4));
}

static void rect(int x, int y, int w, int h, uint8_t ink)
{
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++) px(i, j, ink);
}

static const char *MODE[] = {"CLEAN", "GRAY", "FAST"};

static void print_stats(void)
{
    const kiban_panel_stats_t s = kiban_panel_last_stats();
    printf("  %s %s region (%d,%d %dx%d)%s: %s; temp %d C%s; up %u ms, scan %u ms, down %u ms; phases %u, late %u,"
           " refused %u, underruns %u%s\n",
           MODE[s.mode], s.recovered ? "(after RECOVERY)" : "", s.region.x, s.region.y, s.region.w, s.region.h,
           "", esp_err_to_name(s.err), s.temp_c, s.temp_out_of_range ? " (out of range)" : "", s.power_up_ms,
           s.scan_ms, s.power_down_ms, s.phases, s.late, s.refused, s.underruns, s.aborted ? ", ABORTED" : "");
}

// true = go on; false = volume - (stop).
static bool wait_step(bool dry, int n, const char *what)
{
    printf("\n=== step %d: %s\n", n, what);
    if (dry) return true;
    printf("=== volume + = run this step, volume - = stop\n");
    kiban_haptic_pulse(60);
    for (;;) {
        kiban_key_event_t ev[8];
        size_t k = kiban_keys_poll(esp_timer_get_time(), ev, 8);
        for (size_t i = 0; i < k; i++) {
            if (ev[i].action != KIBAN_KEY_PRESS) continue;
            if (ev[i].key == KIBAN_KEY_VOL_UP) return true;
            if (ev[i].key == KIBAN_KEY_VOL_DOWN) return false;
        }
        vTaskDelay(pdMS_TO_TICKS(15));
    }
}

static esp_err_t show(kiban_rect_t r, kiban_panel_mode_t m)
{
    int64_t t = esp_timer_get_time();
    esp_err_t err = kiban_panel_submit(s_fb, STRIDE, r, m, 0);
    printf("  submit %s: %lld ms\n", esp_err_to_name(err), (long long)((esp_timer_get_time() - t) / 1000));
    print_stats();
    return err;
}

int panel_test_cmd(int argc, char **argv)
{
    const bool dry = argc > 1 && !strcmp(argv[1], "auto");   // no key waits
    const kiban_keys_cfg_t kc = {.debounce_ms = 20, .long_ms = 600, .cover_keys = false};
    if (!dry && kiban_keys_init(&kc) != ESP_OK) { printf("keys init failed\n"); return 1; }
    s_fb = heap_caps_malloc((size_t)STRIDE * H, MALLOC_CAP_SPIRAM);
    if (!s_fb) { printf("no PSRAM for the frame\n"); return 1; }
    const kiban_rect_t all = {0}, box = {BOX_X, BOX_Y, BOX_W, BOX_H};
    esp_err_t err = ESP_OK;
    int rc = 1;

    size_t int0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), ps0 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    guard_busy(true);
    err = kiban_panel_init(NULL);
    size_t int1 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), ps1 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    printf("panel init: %s; internal -%u B, PSRAM -%u B\n", esp_err_to_name(err), (unsigned)(int0 - int1),
           (unsigned)(ps0 - ps1));
    if (err != ESP_OK) goto out;
    const kiban_panel_caps_t *c = kiban_panel_caps();
    printf("caps: %ux%u, %u bpp, %u levels, modes 0x%x, region modes 0x%x, align %u/%u, typ %u/%u/%u ms\n", c->width,
           c->height, c->fb_bpp, c->levels, c->modes, c->region_modes, c->align_x, c->align_y, c->typ_ms[0],
           c->typ_ms[1], c->typ_ms[2]);

    if (!wait_step(dry, 1, "first submit: recovery (several flashes), then white")) goto stop;
    memset(s_fb, 0x00, (size_t)STRIDE * H);
    if ((err = show(all, KIBAN_PANEL_GRAY)) != ESP_OK) goto out;

    if (!wait_step(dry, 2, "GRAY: 16 bands, white at the top to black at the bottom")) goto stop;
    for (int b = 0; b < 16; b++) rect(0, b * 76, W, 76, (uint8_t)b);
    if ((err = show(all, KIBAN_PANEL_GRAY)) != ESP_OK) goto out;

    if (!wait_step(dry, 3, "FAST: white page with black bars")) goto stop;
    memset(s_fb, 0x00, (size_t)STRIDE * H);
    for (int y = 160; y + 20 <= H - 60; y += 56) rect(60, y, W - 120, 20, 15);
    if ((err = show(all, KIBAN_PANEL_FAST)) != ESP_OK) goto out;

    if (!wait_step(dry, 4, "CLEAN, region: a checkerboard box in the middle; the bars outside do not flash")) goto stop;
    for (int y = BOX_Y; y < BOX_Y + BOX_H; y++)
        for (int x = BOX_X; x < BOX_X + BOX_W; x++) px(x, y, (((x - BOX_X) / 20 + (y - BOX_Y) / 20) & 1) ? 15 : 0);
    if ((err = show(box, KIBAN_PANEL_CLEAN)) != ESP_OK) goto out;

    if (!wait_step(dry, 5, "GRAY, region: the box turns mid gray")) goto stop;
    rect(BOX_X, BOX_Y, BOX_W, BOX_H, 8);
    if ((err = show(box, KIBAN_PANEL_GRAY)) != ESP_OK) goto out;

    if (!wait_step(dry, 6, "FAST, region: the box turns white with two black bars")) goto stop;
    rect(BOX_X, BOX_Y, BOX_W, BOX_H, 0);
    rect(BOX_X + 20, BOX_Y + 100, BOX_W - 40, 30, 15);
    rect(BOX_X + 20, BOX_Y + 260, BOX_W - 40, 30, 15);
    if ((err = show(box, KIBAN_PANEL_FAST)) != ESP_OK) goto out;

    if (!wait_step(dry, 7, "CLEAN to white; then deinit, init again, and the first submit recovers to white")) goto stop;
    memset(s_fb, 0x00, (size_t)STRIDE * H);
    if ((err = show(all, KIBAN_PANEL_CLEAN)) != ESP_OK) goto out;
    kiban_panel_deinit();
    size_t int2 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), ps2 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    printf("deinit: internal back to %+d B, PSRAM %+d B of before init\n", (int)(int2 - int0), (int)(ps2 - ps0));
    if ((err = kiban_panel_init(NULL)) != ESP_OK) goto out;
    if ((err = show(all, KIBAN_PANEL_FAST)) != ESP_OK) goto out;
    printf("\n=== panel test complete (screen white)\n");
    rc = 0;
    goto out;
stop:
    printf("stopped by volume -\n");
    rc = 0;
out:
    if (err != ESP_OK) printf("panel test FAILED: %s\n", esp_err_to_name(err));
    kiban_panel_deinit();
    guard_busy(false);
    free(s_fb);
    s_fb = NULL;
    printf("panel end\n");
    return rc;
}

// `poweroff` (design/005 §4.5): the screen gets a mark (white with a black square in the middle, through
// panel.h), then at volume + kiban_power_off() pulses TCA P13. On battery the board should go dead; the POWER key
// then powers it on, and the next boot buzzes and reports the power-cut evidence (`board`). With USB attached the
// call may return ESP_ERR_TIMEOUT after 5 s.
int poweroff_cmd(int argc, char **argv)
{
    (void)argc; (void)argv;
    const kiban_keys_cfg_t kc = {.debounce_ms = 20, .long_ms = 600, .cover_keys = false};
    if (kiban_keys_init(&kc) != ESP_OK) { printf("keys init failed\n"); return 1; }
    s_fb = heap_caps_malloc((size_t)STRIDE * H, MALLOC_CAP_SPIRAM);
    if (!s_fb) { printf("no PSRAM for the frame\n"); return 1; }
    memset(s_fb, 0x00, (size_t)STRIDE * H);
    rect(192, 458, 300, 300, 15);
    guard_busy(true);
    esp_err_t err = kiban_panel_init(NULL);
    if (err == ESP_OK) err = kiban_panel_submit(s_fb, STRIDE, (kiban_rect_t){0}, KIBAN_PANEL_FAST, 0);
    printf("mark on the screen: %s\n", esp_err_to_name(err));
    kiban_panel_deinit();
    guard_busy(false);
    free(s_fb);
    s_fb = NULL;
    if (!wait_step(false, 1, "power off: the board should go dead (no buzz, no USB)")) {
        printf("poweroff end (stopped)\n");
        return 0;
    }
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(100));
    guard_busy(true);
    guard_note_poweroff();
    err = kiban_power_off(5000);
    guard_busy(false);
    printf("power off returned %s: the board is still powered\npoweroff end\n", esp_err_to_name(err));
    return 0;
}
