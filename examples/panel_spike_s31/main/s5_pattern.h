// S5 geometry test image (design/004 §7 S5), in native coordinates: line y = 0..683, pixel x = 0..1215.
// Pure C (also built by tests/host/test_s5_pattern.c).
//
// Orientation: solid black squares, all 4-px aligned so the in-byte pixel order cannot move them:
//   BIG    120 x 120 at lines 0..119,   pixels 0..119      (native origin)
//   SMALL   32 x 32  at lines 0..31,    pixels 1184..1215  (line 0, last pixel)
//   MEDIUM  64 x 64  at lines 620..683, pixels 0..63       (last line, pixel 0)
// In-byte pixel order: two panels over pixels 300..915 with the same content, panel A at lines 140..319, panel B at
// lines 364..543. A is drawn as is (clean if the first pixel of a bus byte is in bits 7..6, PHASE_BUS_PX0_MSB = 1 as
// built); B is pre-permuted within every group of 4 pixels (clean if the first pixel is in bits 1..0). Marks next to
// the panels (pixels 268..291): one 24 x 24 square beside A, two beside B.
#pragma once

#include <stdint.h>

#define S5_LINES 684
#define S5_PIXELS 1216

#define S5_PANEL_X0 300
#define S5_PANEL_X1 916   // exclusive
#define S5_PANEL_H 180
#define S5_PANEL_A_Y0 140
#define S5_PANEL_B_Y0 364

// Feature columns inside a panel (u = x - S5_PANEL_X0): index, name, [u0, u1).
enum { S5_F_LINES, S5_F_HATCH2, S5_F_HATCH1, S5_F_CHECKER, S5_F_STRIPES, S5_F_COUNT };
extern const char *const s5_feature_name[S5_F_COUNT];
extern const uint16_t s5_feature_u[S5_F_COUNT][2];

// The intended picture: 1 = black, 0 = white.
int s5_intended(int y, int x);
// Feature index of (y, x) if it lies in a panel feature column (panel 0 = A, 1 = B in *panel), else -1.
int s5_feature_at(int y, int x, int *panel);
// Fill a native 4 bpp target (S5_LINES x S5_PIXELS / 2 bytes, earlier pixel in the high nibble) with the test image
// in waveform levels (black 0, white 15), panel B pre-permuted.
void s5_fill_target(uint8_t *target);
