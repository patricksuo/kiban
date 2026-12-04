#include "phase_gen.h"

#include <stdint.h>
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

    // Row g, entry t = f(first[t >> 4], second[t & 15]): the 16 entries sharing t >> 4 are one constant
    // (from the first pixel) OR-ed with a 16-byte pattern (from the second), written 4 bytes at a time.
    for (unsigned g = 0; g < 256; g++) {
        const uint8_t *first = code[g >> 4];    // earlier pixel: high nibble
        const uint8_t *second = code[g & 15];
        uint8_t pat[16];
        for (unsigned lo = 0; lo < 16; lo++)
#if PHASE_BUS_PX0_MSB
            pat[lo] = second[lo];
#else
            pat[lo] = (uint8_t)(second[lo] << 2);
#endif
        uint32_t pw[4];
        memcpy(pw, pat, 16);
        uint8_t *row = lut + (g << 8);
        for (unsigned hi = 0; hi < 16; hi++) {
#if PHASE_BUS_PX0_MSB
            uint32_t k = (uint32_t)(first[hi] << 2) * 0x01010101u;
#else
            uint32_t k = (uint32_t)first[hi] * 0x01010101u;
#endif
            uint32_t w[4] = {pw[0] | k, pw[1] | k, pw[2] | k, pw[3] | k};
            memcpy(row + hi * 16, w, 16);
        }
    }
    return 0;
}

// One output byte (4 px) from 2 glass and 2 target bytes.
static inline uint8_t phase_byte(const uint8_t *lut, const uint8_t *g, const uint8_t *t)
{
    unsigned p01 = lut[(unsigned)g[0] << 8 | t[0]];   // pixels 0, 1 of this byte
    unsigned p23 = lut[(unsigned)g[1] << 8 | t[1]];   // pixels 2, 3
#if PHASE_BUS_PX0_MSB
    return (uint8_t)(p01 << 4 | p23);
#else
    return (uint8_t)(p23 << 4 | p01);
#endif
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
    size_t c = col_begin;
    // Single bytes until `glass` is 4-byte aligned, then 2 output bytes per 32-bit load of each input
    // (4x fewer loads from PSRAM on the device), then the tail.
    for (; c < col_end && ((uintptr_t)g & 3u); c++, g += 2, t += 2) out[c] = phase_byte(lut, g, t);
    for (; c + 2 <= col_end; c += 2, g += 4, t += 4) {
        uint32_t gw, tw;
        memcpy(&gw, g, 4);
        memcpy(&tw, t, 4);
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        uint32_t g0 = gw & 0xFFu, g1 = gw >> 8 & 0xFFu, g2 = gw >> 16 & 0xFFu, g3 = gw >> 24;
        uint32_t t0 = tw & 0xFFu, t1 = tw >> 8 & 0xFFu, t2 = tw >> 16 & 0xFFu, t3 = tw >> 24;
#else
        uint32_t g0 = gw >> 24, g1 = gw >> 16 & 0xFFu, g2 = gw >> 8 & 0xFFu, g3 = gw & 0xFFu;
        uint32_t t0 = tw >> 24, t1 = tw >> 16 & 0xFFu, t2 = tw >> 8 & 0xFFu, t3 = tw & 0xFFu;
#endif
        unsigned a = lut[g0 << 8 | t0], b = lut[g1 << 8 | t1], d = lut[g2 << 8 | t2], e = lut[g3 << 8 | t3];
#if PHASE_BUS_PX0_MSB
        out[c] = (uint8_t)(a << 4 | b);
        out[c + 1] = (uint8_t)(d << 4 | e);
#else
        out[c] = (uint8_t)(b << 4 | a);
        out[c + 1] = (uint8_t)(e << 4 | d);
#endif
    }
    for (; c < col_end; c++, g += 2, t += 2) out[c] = phase_byte(lut, g, t);
}
