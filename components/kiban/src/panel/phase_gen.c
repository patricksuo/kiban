#include "phase_gen.h"

#include <string.h>

int phase_lut_build(uint8_t lut[PHASE_LUT_SIZE], const plus_wf_t *wf, unsigned phase)
{
    if (phase >= wf->phases) {
        memset(lut, 0, PHASE_LUT_SIZE);
        return -1;
    }
    // code[from][to] for this phase, then every (glass byte, target byte) pair from it.
    uint8_t code[16][16];
    for (unsigned from = 0; from < 16; from++)
        for (unsigned to = 0; to < 16; to++) code[from][to] = (uint8_t)plus_wf_code(wf, phase, from, to);

    for (unsigned g = 0; g < 256; g++) {
        const uint8_t *first = code[g >> 4];    // earlier pixel: high nibble
        const uint8_t *second = code[g & 15];
        uint8_t *row = lut + (g << 8);
        for (unsigned t = 0; t < 256; t++) {
            unsigned a = first[t >> 4], b = second[t & 15];
#if PHASE_BUS_PX0_MSB
            row[t] = (uint8_t)(a << 2 | b);
#else
            row[t] = (uint8_t)(b << 2 | a);
#endif
        }
    }
    return 0;
}

void phase_line(uint8_t *out, size_t out_bytes, const uint8_t *glass, const uint8_t *target,
                const uint8_t lut[PHASE_LUT_SIZE], size_t col_begin, size_t col_end)
{
    if (col_end > out_bytes) col_end = out_bytes;
    if (col_begin >= col_end) {
        memset(out, 0, out_bytes);
        return;
    }
    memset(out, 0, col_begin);
    memset(out + col_end, 0, out_bytes - col_end);

    const uint8_t *g = glass + 2 * col_begin;
    const uint8_t *t = target + 2 * col_begin;
    for (size_t c = col_begin; c < col_end; c++, g += 2, t += 2) {
        unsigned p01 = lut[(unsigned)g[0] << 8 | t[0]];   // pixels 0, 1 of this byte
        unsigned p23 = lut[(unsigned)g[1] << 8 | t[1]];   // pixels 2, 3
#if PHASE_BUS_PX0_MSB
        out[c] = (uint8_t)(p01 << 4 | p23);
#else
        out[c] = (uint8_t)(p23 << 4 | p01);
#endif
    }
}
