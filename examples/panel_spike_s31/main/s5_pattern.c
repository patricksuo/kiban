#include "s5_pattern.h"

#include <stddef.h>

const char *const s5_feature_name[S5_F_COUNT] = {
    "1-px lines (4 slopes)", "45-deg hatch, 2-px lines, pitch 4", "1-px hatch, pitch 12", "1-px checkerboard",
    "4-px stripes",
};
const uint16_t s5_feature_u[S5_F_COUNT][2] = {{0, 140}, {152, 292}, {304, 444}, {456, 536}, {540, 616}};

static int in(int v, int a, int b) { return v >= a && v < b; }

static int feature_pixel(int f, int u, int v)
{
    switch (f) {
    case S5_F_LINES:   // one pixel per line for each of four lines: slopes 2/3, 1/2, 1/4 and -13/18
        return u == 4 + v * 2 / 3 || u == 40 + v / 2 || u == 96 + v / 4 || u == 136 - v * 13 / 18;
    case S5_F_HATCH2:  // ((u - v) mod 4) < 2: 2-px lines at 45 degrees, period 4. Lines 0..31: a reference diagonal
                       // of 4 x 4 blocks running the same way, which no in-byte order can change. In the wrong
                       // order the fine hatch runs the other way, across the reference.
        if (v < 32) return (((u >> 2) - (v >> 2)) & 3) == 0;
        if (v < 36) return 0;
        return ((u - v) & 3) < 2;
    case S5_F_HATCH1:  // 1-px anti-diagonal lines every 12 px
        return (u + v) % 12 == 0;
    case S5_F_CHECKER: // control: invariant under the permutation (see the host test)
        return (u + v) & 1;
    case S5_F_STRIPES: // control: 4-px stripes on 4-px boundaries
        return (u >> 2) & 1;
    }
    return 0;
}

int s5_feature_at(int y, int x, int *panel)
{
    if (!in(x, S5_PANEL_X0, S5_PANEL_X1)) return -1;
    int p = in(y, S5_PANEL_A_Y0, S5_PANEL_A_Y0 + S5_PANEL_H) ? 0 : in(y, S5_PANEL_B_Y0, S5_PANEL_B_Y0 + S5_PANEL_H) ? 1 : -1;
    if (p < 0) return -1;
    int u = x - S5_PANEL_X0;
    for (int f = 0; f < S5_F_COUNT; f++)
        if (in(u, s5_feature_u[f][0], s5_feature_u[f][1])) {
            if (panel) *panel = p;
            return f;
        }
    return -1;
}

int s5_intended(int y, int x)
{
    if (in(y, 0, 120) && in(x, 0, 120)) return 1;                      // BIG
    if (in(y, 0, 32) && in(x, 1184, 1216)) return 1;                   // SMALL
    if (in(y, 620, 684) && in(x, 0, 64)) return 1;                     // MEDIUM
    if (in(x, 268, 292)) {                                             // panel marks
        if (in(y, 218, 242)) return 1;                                 // one beside A
        if (in(y, 410, 434) || in(y, 474, 498)) return 1;              // two beside B
    }
    int panel;
    int f = s5_feature_at(y, x, &panel);
    if (f < 0) return 0;
    int y0 = panel ? S5_PANEL_B_Y0 : S5_PANEL_A_Y0;
    return feature_pixel(f, x - S5_PANEL_X0, y - y0);
}

void s5_fill_target(uint8_t *target)
{
    for (int y = 0; y < S5_LINES; y++) {
        uint8_t *row = target + (size_t)y * (S5_PIXELS / 2);
        for (int x = 0; x < S5_PIXELS; x += 2) {
            int px[2];
            for (int k = 0; k < 2; k++) {
                int xx = x + k, panel = -1;
                // Panel B: our pixel 4c + j carries the content meant for 4c + 3 - j.
                if (s5_feature_at(y, xx, &panel) >= 0 && panel == 1) xx = (xx & ~3) + 3 - (xx & 3);
                px[k] = s5_intended(y, xx) ? 0 : 15;
            }
            row[x / 2] = (uint8_t)(px[0] << 4 | px[1]);
        }
    }
}
