// S6 mode test images (design/004 §7 S6), drawn in portrait coordinates into native 4 bpp buffers.
// Pure C (also built by tests/host/test_s6_pattern.c).
//
// Portrait (device upright, touch keys at the bottom; S5): px = 0..683 left to right, py = 0..1215 top to bottom.
// Native: line y = 683 - px, pixel x = py; buffer byte y * 608 + x / 2, the earlier pixel in the high nibble.
// Levels are waveform levels: 0 = black .. 15 = white.
#pragma once

#include <stdint.h>

#define S6_W 684    // portrait width  = native lines
#define S6_H 1216   // portrait height = native pixels per line

// Native region of a portrait rectangle, in the units of plus_engine_cfg_t: lines [y0, y1), bus byte columns
// [col0, col1) of 4 px. py and h must be multiples of 4 (native pixels are grouped by 4 per bus byte).
typedef struct { uint16_t y0, y1, col0, col1; } s6_region_t;
s6_region_t s6_region(int px, int py, int w, int h);

// The box of the region step: px 172..511, py 408..807.
#define S6_BOX_PX 172
#define S6_BOX_PY 408
#define S6_BOX_W 340
#define S6_BOX_H 400

void s6_rect(uint8_t *buf, int px, int py, int w, int h, uint8_t level);   // clipped to the screen
int s6_get(const uint8_t *buf, int px, int py);                             // level at a portrait pixel

// GRAY ramp: 16 bands of 76 px from the top, level 0 (black) at the top to 15 (white) at the bottom.
void s6_ramp(uint8_t *buf);
// Page A (which = 0) or B (1) for the FAST flips: white, text-like black bars (20 px every 56 px from py 160),
// a 96 px black marker square at the top left (A) or top right (B); on page B every second bar is shorter.
void s6_page(uint8_t *buf, int which);
// Checkerboard of `cell` px in the rectangle, starting black at its top left.
void s6_checker(uint8_t *buf, int px, int py, int w, int h, int cell);
// Copy the rectangle from src into dst (both full native buffers).
void s6_copy_rect(uint8_t *dst, const uint8_t *src, int px, int py, int w, int h);
