// Internal: phase generator for the E-Ink 4 Plus parallel panel (design/004 §3.2).
// Pure C, no ESP-IDF includes, so it also builds on the host (tests/host).
//
// Buffers, in native scan order (one native line = 1216 px):
//   glass, target  4 bpp waveform levels (0 = black .. 15 = white), 2 px per byte, the earlier pixel in the
//                  high nibble. Internal to kiban; this order is our choice.
//   out            one phase of drive codes for the bus, 4 px per byte, 2-bit code per pixel
//                  (PLUS_DRIVE_* in plus_waveforms.h).
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "plus_waveforms.h"

// Where the earliest of the 4 pixels of a bus byte sits.
//   1: bits 7..6 (then 5..4, 3..2, 1..0). The vendor driver does this on the S31; its comment says the
//      first pixel maps to bits 7:6 on the S31 ([source] VD/output_common/lut.c:153-163, design/004 §1.1).
//   0: bits 1..0 (then 3..2, 5..4, 7..6).
// [to-verify] on the glass in spike S5 (design/004 §7). This is the only place that decides it.
#ifndef PHASE_BUS_PX0_MSB
#define PHASE_BUS_PX0_MSB 1
#endif

// Pair LUT: index = glass byte << 8 | target byte (2 px each), entry = 4 drive bits for those 2 px,
// already in bus order: shifted left by 4 it is the bus byte's first pixel pair when PHASE_BUS_PX0_MSB is 1,
// its second pair when it is 0. Bits 7..4 of every entry are 0.
#define PHASE_LUT_SIZE 65536u

// Fill `lut` for phase `phase` (0-based) of `wf`. A phase at or past wf->phases is a no-drive phase:
// the LUT is all zero and the function returns -1; otherwise 0.
int phase_lut_build(uint8_t lut[PHASE_LUT_SIZE], const plus_wf_t *wf, unsigned phase);

// Generate one native line of drive bytes. `out` has `out_bytes` bytes (4 px each); `glass` and
// `target` have 2 * out_bytes bytes. Output byte columns [col_begin, col_end) are generated from the LUT;
// every other byte of `out` is written 00 (no drive). col_end is clamped to out_bytes; an empty range
// gives an all-00 line.
void phase_line(uint8_t *out, size_t out_bytes, const uint8_t *glass, const uint8_t *target,
                const uint8_t lut[PHASE_LUT_SIZE], size_t col_begin, size_t col_end);
