// The charging voltage gate (src/charge_gate.c): stop and resume thresholds, readings in a row, the band between.
#include <stdio.h>

#include "charge_gate.h"

static int fails;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL line %d: ", __LINE__);                                                                        \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
            fails++;                                                                                                   \
        }                                                                                                              \
    } while (0)

static kiban_charge_gate_t g;
static void step(unsigned mv, int want)
{
    const int got = kiban_charge_gate_step(&g, (uint16_t)mv);
    CHECK(got == want, "%u mV: blocked %d, want %d", mv, got, want);
}

int main(void)
{
    // A charger that holds its limit: the gauge never reaches the stop figure.
    for (unsigned mv = 3600; mv <= 4200; mv += 20) step(mv, 0);
    step(KIBAN_CHARGE_STOP_MV - 1, 0);
    step(KIBAN_CHARGE_STOP_MV - 1, 0);

    // One reading at the stop figure is not enough, and a lower one between starts the count again.
    step(KIBAN_CHARGE_STOP_MV, 0);
    step(KIBAN_CHARGE_STOP_MV - 1, 0);
    step(KIBAN_CHARGE_STOP_MV, 0);
    step(4303, 1);

    // Blocked through the band between the two figures, whatever the direction.
    step(4260, 1);
    step(KIBAN_CHARGE_RESUME_MV + 1, 1);
    step(4300, 1);

    // Resume needs its readings in a row too.
    step(KIBAN_CHARGE_RESUME_MV, 1);
    step(KIBAN_CHARGE_RESUME_MV + 1, 1);
    step(KIBAN_CHARGE_RESUME_MV, 1);
    step(4100, 0);
    step(4200, 0);

    // A fresh state (a new start) is not blocked at a high reading until the count is met.
    g = (kiban_charge_gate_t){0};
    step(4270, 0);
    step(4270, 1);

    if (fails) return 1;
    printf("charge_gate: ok\n");
    return 0;
}
