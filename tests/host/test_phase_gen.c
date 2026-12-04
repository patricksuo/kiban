// Host test: the phase generator (components/kiban/src/panel/phase_gen.c) against a deliberately naive
// per-pixel reference, bit-exact, for GC16, GL16 and DU, every phase. Built twice by tests/host/CMakeLists.txt,
// with PHASE_BUS_PX0_MSB = 1 and = 0.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "phase_gen.h"

static int failures;
static long checks;
#define CHECK(cond)                                                              \
    do {                                                                         \
        checks++;                                                                \
        if (!(cond)) {                                                           \
            if (failures < 20) printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                          \
        }                                                                        \
    } while (0)

static const plus_wf_t *const WF[] = {&plus_wf_gc16, &plus_wf_gl16, &plus_wf_du};
#define N_WF 3

// ---- reference: one pixel at a time, straight from the table bytes, nothing shared with phase_gen.c ----

static unsigned ref_nibble(const uint8_t *buf4, size_t x)   // 4 bpp, earlier pixel in the high nibble
{
    uint8_t b = buf4[x / 2];
    return (x % 2 == 0) ? (unsigned)(b >> 4) : (unsigned)(b & 0x0F);
}

static unsigned ref_code(const plus_wf_t *wf, unsigned phase, unsigned from, unsigned to)
{
    if (phase >= wf->phases) return 0;
    const uint8_t *block = wf->codes + 64 * phase;   // [to][from / 4]
    uint8_t packed = block[4 * to + from / 4];
    switch (from % 4) {   // from 0 in bits 7..6
    case 0: return (packed >> 6) & 3;
    case 1: return (packed >> 4) & 3;
    case 2: return (packed >> 2) & 3;
    default: return packed & 3;
    }
}

static void ref_line(uint8_t *out, size_t out_bytes, const uint8_t *glass, const uint8_t *target,
                     const plus_wf_t *wf, unsigned phase, size_t c0, size_t c1)
{
    for (size_t i = 0; i < out_bytes; i++) out[i] = 0;
    for (size_t x = 0; x < 4 * out_bytes; x++) {
        size_t col = x / 4;
        if (col < c0 || col >= c1) continue;
        unsigned code = ref_code(wf, phase, ref_nibble(glass, x), ref_nibble(target, x));
        unsigned slot = (unsigned)(x % 4);
        unsigned shift = PHASE_BUS_PX0_MSB ? 6 - 2 * slot : 2 * slot;
        out[col] |= (uint8_t)(code << shift);
    }
}

// ---- helpers ----

static uint32_t rng = 0x12345678u;
static uint32_t rnd(void)   // xorshift32, deterministic
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

static uint32_t crc32_bytes(const uint8_t *p, size_t n)   // zlib CRC-32
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

#define LINE_OUT 304   // 1216 px / 4
#define LINE_4BPP (2 * LINE_OUT)
#define PAIR_OUT 32768 // one "line" holding all 65,536 (glass byte, target byte) pairs

static uint8_t lut[PHASE_LUT_SIZE];
static uint8_t pg[2 * PAIR_OUT], pt[2 * PAIR_OUT], pout[PAIR_OUT], pref[PAIR_OUT];

static int run_region(const plus_wf_t *wf, unsigned phase, const uint8_t *glass, const uint8_t *target,
                      size_t c0, size_t c1)
{
    uint8_t out[LINE_OUT], ref[LINE_OUT];
    memset(out, 0xA5, sizeof out);   // sentinel: every byte must be written
    phase_line(out, LINE_OUT, glass, target, lut, c0, c1);
    size_t e = c1 > LINE_OUT ? LINE_OUT : c1;
    ref_line(ref, LINE_OUT, glass, target, wf, phase, c0, e);
    return memcmp(out, ref, LINE_OUT) == 0;
}

int main(void)
{
    printf("bus pixel order: PHASE_BUS_PX0_MSB = %d\n", PHASE_BUS_PX0_MSB);

    // Tables: sizes, CRC-32 recorded by tools/plus_waveforms.py (from the vendor bytes), anchors.
    CHECK(plus_wf_gc16.phases == 48 && plus_wf_gl16.phases == 48 && plus_wf_du.phases == 20);
    for (int w = 0; w < N_WF; w++) CHECK(crc32_bytes(WF[w]->codes, 64u * WF[w]->phases) == WF[w]->crc32);
    CHECK(WF[0]->crc32 == 0x67EE5668u && WF[1]->crc32 == 0x88C6D990u && WF[2]->crc32 == 0x4E9814B1u);
    // Hand-read from my_waveform_gc.h: phase 1 row, to = 14 is {0x80,...}: from 0 -> code 10 (toward white).
    CHECK(ref_code(&plus_wf_gc16, 0, 0, 14) == PLUS_DRIVE_WHITE && plus_wf_code(&plus_wf_gc16, 0, 0, 14) == 2);
    CHECK(plus_wf_gc16.codes[14 * 4] == 0x80);
    // Orientation: black -> white only ever pushes white, white -> black only black; code 11 never occurs.
    for (int w = 0; w < N_WF; w++)
        for (unsigned p = 0; p < WF[w]->phases; p++) {
            CHECK(ref_code(WF[w], p, 0, 15) != PLUS_DRIVE_BLACK);
            CHECK(ref_code(WF[w], p, 15, 0) != PLUS_DRIVE_WHITE);
            for (unsigned i = 0; i < 64; i++) {
                uint8_t b = WF[w]->codes[64 * p + i];
                for (int s = 0; s < 8; s += 2) CHECK(((b >> s) & 3) != 3);
            }
        }

    // Literal bus byte: all pixels black, only the first of the 4 pixels wants white, DU phase where 0 -> 15
    // pushes white (DU leaves black -> black undriven). Expected 0x80 with PHASE_BUS_PX0_MSB = 1, 0x02 with 0.
    {
        unsigned p = 0;
        while (p < plus_wf_du.phases && plus_wf_code(&plus_wf_du, p, 0, 15) != PLUS_DRIVE_WHITE) p++;
        CHECK(p < plus_wf_du.phases);
        const uint8_t g4[2] = {0x00, 0x00}, t4[2] = {0xF0, 0x00};
        uint8_t byte = 0xA5;
        phase_lut_build(lut, &plus_wf_du, p);
        phase_line(&byte, 1, g4, t4, lut, 0, 1);
        CHECK(byte == (PHASE_BUS_PX0_MSB ? 0x80 : 0x02));
    }

    // Pair line: glass[i] = i >> 8, target[i] = i & 0xFF covers every LUT index, both nibble positions.
    for (unsigned i = 0; i < 2 * PAIR_OUT; i++) {
        pg[i] = (uint8_t)(i >> 8);
        pt[i] = (uint8_t)(i & 0xFF);
    }

    long pair_lines = 0, random_lines = 0, region_lines = 0;
    for (int w = 0; w < N_WF; w++) {
        const plus_wf_t *wf = WF[w];
        for (unsigned phase = 0; phase <= wf->phases; phase++) {   // one past the end = no-drive phase
            int rc = phase_lut_build(lut, wf, phase);
            CHECK(rc == (phase < wf->phases ? 0 : -1));
            for (unsigned i = 0; i < PHASE_LUT_SIZE; i++) CHECK((lut[i] & 0xF0) == 0);

            // (1) all 256 (from, to) pairs at all 4 positions of a bus byte, all 65,536 LUT entries.
            memset(pout, 0xA5, sizeof pout);
            phase_line(pout, PAIR_OUT, pg, pt, lut, 0, PAIR_OUT);
            ref_line(pref, PAIR_OUT, pg, pt, wf, phase, 0, PAIR_OUT);
            CHECK(memcmp(pout, pref, PAIR_OUT) == 0);
            pair_lines++;

            // (2) random frames, full width.
            uint8_t glass[LINE_4BPP], target[LINE_4BPP];
            for (int k = 0; k < 16; k++) {
                for (int i = 0; i < LINE_4BPP; i++) {
                    glass[i] = (uint8_t)rnd();
                    // mix of random, unchanged and black/white targets
                    unsigned m = rnd() % 4;
                    target[i] = m == 0 ? glass[i] : m == 1 ? (uint8_t)((rnd() & 1) ? 0x00 : 0xFF) : (uint8_t)rnd();
                }
                CHECK(run_region(wf, phase, glass, target, 0, LINE_OUT));
                random_lines++;
            }

            // (3) regions: edges, single columns, empty, clamped, random ranges.
            static const size_t edges[][2] = {
                {0, 0}, {0, 1}, {1, 2}, {LINE_OUT - 1, LINE_OUT}, {LINE_OUT, LINE_OUT}, {0, LINE_OUT},
                {10, 5}, {150, 151}, {7, LINE_OUT + 50}, {LINE_OUT + 3, LINE_OUT + 9},
            };
            for (size_t e = 0; e < sizeof edges / sizeof edges[0]; e++) {
                CHECK(run_region(wf, phase, glass, target, edges[e][0], edges[e][1]));
                region_lines++;
            }
            for (int k = 0; k < 16; k++) {
                size_t a = rnd() % (LINE_OUT + 1), b = rnd() % (LINE_OUT + 1);
                if (a > b) { size_t t = a; a = b; b = t; }
                CHECK(run_region(wf, phase, glass, target, a, b));
                region_lines++;
            }
        }
    }

    printf("pair lines %ld (65,536 LUT entries each), random lines %ld, region lines %ld, checks %ld\n",
           pair_lines, random_lines, region_lines, checks);
    printf("%s (%d failures)\n", failures ? "FAILED" : "OK", failures);
    return failures != 0;
}
