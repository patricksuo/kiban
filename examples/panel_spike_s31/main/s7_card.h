// S7 gray calibration card (design/004 §6), drawn in portrait coordinates (s6_pattern.h) into native 4 bpp buffers.
// Pure C (also built by tests/host/test_s6_pattern.c). tools/plus_gray_calib.py repeats this geometry: keep both in
// step.
//
// White (level 15) background, which is the paper reference between the patches.
// Fiducials: four black 64 x 64 squares with their outer corner 32 px from the screen corners; a black 24 x 24
// orientation dot at px 104, py 40 (right of the top-left fiducial).
// Patches: 4 x 4, 124 x 208 px, level r * 4 + c at px 72 + 139 c, py 150 + 234 r (level 0 top left, 15 bottom right).
// Path marks: 1..3 black 24 x 24 squares centred on px 342 at py 1092..1115, 48 px apart (1 = CLEAN from white,
// 2 = GRAY from white, 3 = GRAY from gray).
#pragma once

#include <stdint.h>

#define S7_FID 64
#define S7_FID_INSET 32
#define S7_DOT 24
#define S7_DOT_PX 104
#define S7_DOT_PY 40
#define S7_PATCH_W 124
#define S7_PATCH_H 208
#define S7_PATCH_PX0 72
#define S7_PATCH_PY0 150
#define S7_PATCH_DX 139
#define S7_PATCH_DY 234
#define S7_MARK_PY 1092
#define S7_MARK_CX 342
#define S7_MARK_DX 48

void s7_card(uint8_t *buf, int path_id);   // path_id 1..3; levels are waveform levels (no map)
// Ramp for the eye check: 16 bands of 76 px from the top, band i at waveform level map[i] (input level i, 0 = black).
void s7_ramp_map(uint8_t *buf, const uint8_t map[16]);
