// S5 test image (examples/panel_spike_s31/main/s5_pattern.c) through the real phase generator, displayed by two
// models of the bus: the first pixel of a bus byte in bits 7..6 ("MSB") or in bits 1..0 ("LSB"). Checks that panel A
// is exact under MSB and broken under LSB, panel B the reverse, that the orientation squares and marks are exact
// under both, and reports which features discriminate. Build with PHASE_BUS_PX0_MSB = 1 (the device default).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "phase_gen.h"
#include "s5_pattern.h"

#define LINE_OUT (S5_PIXELS / 4)

static uint8_t lut[PHASE_LUT_SIZE];


// Does feature f of panel p, as shown under model m, look intact (a copy of the intended feature shifted by k px
// along the line, |k| <= 3) or broken? Returns the k with zero mismatches, or 99 if none.
static uint8_t shown_img[2][S5_LINES][S5_PIXELS];
static int intact_shift(int m, int p, int f)
{
    int y0 = p ? S5_PANEL_B_Y0 : S5_PANEL_A_Y0;
    int x0 = S5_PANEL_X0 + s5_feature_u[f][0], x1 = S5_PANEL_X0 + s5_feature_u[f][1];
    for (int k = 0; k <= 3; k++)
        for (int s = (k ? -1 : 1); s <= 1; s += 2) {
            int kk = k * s, bad = 0;
            for (int y = y0; y < y0 + S5_PANEL_H && !bad; y++)
                for (int x = x0 + 3; x < x1 - 3; x++)
                    if (shown_img[m][y][x] != s5_intended(y - y0 + S5_PANEL_A_Y0, x + kk)) { bad = 1; break; }
            if (!bad) return kk;
        }
    return 99;
}

int main(void)
{
    // One phase: target level 0 -> push black (01), level 15 -> push white (10), whatever the glass.
    static uint8_t codes[64];
    memset(codes + 0 * 4, 0x55, 4);
    memset(codes + 15 * 4, 0xAA, 4);
    const plus_wf_t wf = {.name = "S5TEST", .phases = 1, .codes = codes, .crc32 = 0};
    phase_lut_build(lut, &wf, 0);

    static uint8_t glass[S5_LINES][S5_PIXELS / 2], target[S5_LINES][S5_PIXELS / 2], out[LINE_OUT];
    memset(glass, 0xFF, sizeof glass);
    s5_fill_target(&target[0][0]);

    long diff[2][2][S5_F_COUNT] = {{{0}}};   // [model][panel][feature]
    long feat_px[S5_F_COUNT] = {0};
    long other_diff[2] = {0, 0}, other_black = 0;
    for (int y = 0; y < S5_LINES; y++) {
        phase_line(out, LINE_OUT, glass[y], target[y], lut, 0, LINE_OUT);
        for (int x = 0; x < S5_PIXELS; x++) {
            int c = x / 4, j = x % 4, want = s5_intended(y, x), panel = -1;
            int f = s5_feature_at(y, x, &panel);
            if (f >= 0 && panel == 0) feat_px[f] += want;
            if (f < 0) other_black += want;
            for (int m = 0; m < 2; m++) {
                int shift = m == 0 ? 6 - 2 * j : 2 * j;   // MSB model: pixel j in bits 7-2j..6-2j; LSB: bits 2j+1..2j
                int code = (out[c] >> shift) & 3;
                if (code != 1 && code != 2) { printf("FAIL: no-drive code at %d,%d\n", y, x); return 1; }
                int shown = code == 1;
                shown_img[m][y][x] = (uint8_t)shown;
                if (shown == want) continue;
                if (f >= 0) diff[m][panel][f]++;
                else other_diff[m]++;
            }
        }
    }

    static const char *model[2] = {"MSB (bits 7..6 first)", "LSB (bits 1..0 first)"};
    int fail = 0;
    for (int m = 0; m < 2; m++) {
        printf("bus model %s: squares and marks wrong pixels %ld (of %ld black)\n", model[m], other_diff[m], other_black);
        if (other_diff[m]) fail = 1;
        for (int p = 0; p < 2; p++) {
            long tot = 0;
            for (int f = 0; f < S5_F_COUNT; f++) tot += diff[m][p][f];
            printf("  panel %c (%s mark%s): %ld wrong pixels:", "AB"[p], p ? "two" : "one", p ? "s" : "", tot);
            for (int f = 0; f < S5_F_COUNT; f++) printf(" %s %ld;", s5_feature_name[f], diff[m][p][f]);
            printf("\n");
            int should_be_clean = (m == p);   // A clean under MSB, B clean under LSB
            if (should_be_clean && tot) fail = 1;
            if (!should_be_clean && !tot) fail = 1;
        }
    }
    // Looks: a feature shown under a model is "intact" if it equals the intended feature shifted by k px along the
    // line, else "broken". Under the right model every feature must be intact with k = 0. Under the wrong one the
    // discriminating features (lines, hatches) must be broken; the controls (checkerboard, stripes) stay intact.
    printf("feature looks (k = shift in px, broken = not a shifted copy):\n");
    for (int f = 0; f < S5_F_COUNT; f++) {
        int a_msb = intact_shift(0, 0, f), b_msb = intact_shift(0, 1, f);
        int a_lsb = intact_shift(1, 0, f), b_lsb = intact_shift(1, 1, f);
        printf("  %-34s MSB: A %s, B %s | LSB: A %s, B %s\n", s5_feature_name[f],
               a_msb == 99 ? "broken" : a_msb ? "shifted" : "exact", b_msb == 99 ? "broken" : b_msb ? "shifted" : "exact",
               a_lsb == 99 ? "broken" : a_lsb ? "shifted" : "exact", b_lsb == 99 ? "broken" : b_lsb ? "shifted" : "exact");
        if (a_msb != 0 || b_lsb != 0) fail = 1;
        int control = f == S5_F_CHECKER || f == S5_F_STRIPES;
        if (!control && (b_msb != 99 || a_lsb != 99)) { printf("FAIL: %s does not break\n", s5_feature_name[f]); fail = 1; }
        if (control && (b_msb == 99 || a_lsb == 99)) { printf("FAIL: control %s breaks\n", s5_feature_name[f]); fail = 1; }
    }
    printf(fail ? "FAIL\n" : "ok\n");
    return fail;
}
