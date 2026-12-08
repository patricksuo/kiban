// The front light's duties (src/light_duty.c): off at 0, the cap never passed, the warmth mix, clamping above 100.
#include <stdio.h>

#include "light_duty.h"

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

static void expect(unsigned b, unsigned w, uint32_t cool, uint32_t warm)
{
    uint32_t c, m;
    kiban_light_duties((uint8_t)b, (uint8_t)w, &c, &m);
    CHECK(c == cool && m == warm, "b %u w %u: cool %u warm %u, want %u %u", b, w, (unsigned)c, (unsigned)m,
          (unsigned)cool, (unsigned)warm);
}

int main(void)
{
    const uint32_t cap = KIBAN_LIGHT_DUTY_FULL * KIBAN_LIGHT_MAX_DUTY_PERCENT / 100; // 102 of 1023 at 10 %
    expect(0, 0, 0, 0);
    expect(0, 50, 0, 0);
    expect(100, 50, cap, cap);   // both channels full
    expect(100, 0, cap, 0);      // cool only
    expect(100, 100, 0, cap);    // warm only
    expect(100, 25, cap, cap / 2);
    expect(100, 75, cap / 2, cap);
    expect(50, 50, 51, 51);      // 1023 * 50 * 10 / 10000
    expect(255, 255, 0, cap);    // above 100 counts as 100
    expect(200, 50, cap, cap);
    uint32_t prev = 0;
    for (unsigned b = 0; b <= 100; b++)
        for (unsigned w = 0; w <= 100; w++) {
            uint32_t c, m;
            kiban_light_duties((uint8_t)b, (uint8_t)w, &c, &m);
            CHECK(c <= cap && m <= cap, "b %u w %u: %u / %u above the cap %u", b, w, (unsigned)c, (unsigned)m,
                  (unsigned)cap);
            if (w == 50) {
                CHECK(c >= prev, "b %u: not monotonic", b);
                prev = c;
            }
        }
    if (fails) {
        printf("%d failure(s)\n", fails);
        return 1;
    }
    printf("light_duty: all passed\n");
    return 0;
}
