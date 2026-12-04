// Host micro-benchmark of the phase generator: LUT build and one full-screen phase (684 native lines of
// 1216 px). Informative only: host CPU numbers say nothing about the ESP32-S31 (design/004 §3.3, spike S3).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "phase_gen.h"

#define LINES 684
#define LINE_OUT 304
#define LINE_4BPP (2 * LINE_OUT)

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static uint8_t lut[PHASE_LUT_SIZE];

int main(void)
{
    uint8_t *glass = malloc((size_t)LINES * LINE_4BPP), *target = malloc((size_t)LINES * LINE_4BPP);
    uint8_t *out = malloc((size_t)LINES * LINE_OUT);
    if (!glass || !target || !out) return 1;
    uint32_t r = 1;
    for (size_t i = 0; i < (size_t)LINES * LINE_4BPP; i++) {
        r = r * 1664525u + 1013904223u;
        glass[i] = (uint8_t)(r >> 24);
        target[i] = (uint8_t)(r >> 16);
    }

    const int builds = 400;
    unsigned sink = 0;
    double t0 = now_s();
    for (int i = 0; i < builds; i++) {
        phase_lut_build(lut, &plus_wf_gl16, (unsigned)(i % 46));
        sink += lut[(unsigned)i * 977u & 0xFFFFu];
    }
    double t_lut = (now_s() - t0) / builds;

    const int phases = 100;
    phase_lut_build(lut, &plus_wf_gc16, 20);
    t0 = now_s();
    for (int p = 0; p < phases; p++)
        for (int y = 0; y < LINES; y++)
            phase_line(out + (size_t)y * LINE_OUT, LINE_OUT, glass + (size_t)y * LINE_4BPP,
                       target + (size_t)y * LINE_4BPP, lut, 0, LINE_OUT);
    double t_phase = (now_s() - t0) / phases;
    for (size_t i = 0; i < (size_t)LINES * LINE_OUT; i += 4099) sink += out[i];

    printf("host only (not the S31): LUT build %.1f us; full-screen phase %.3f ms = %.2f ns/px (sink %u)\n",
           t_lut * 1e6, t_phase * 1e3, t_phase * 1e9 / (LINES * 4.0 * LINE_OUT), sink);
    free(glass);
    free(target);
    free(out);
    return 0;
}
