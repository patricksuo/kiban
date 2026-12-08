// The front light's duties (light_duty.h). Pure C.
#include "light_duty.h"

void kiban_light_duties(uint8_t brightness, uint8_t warmth, uint32_t *cool, uint32_t *warm)
{
    const uint32_t b = brightness > 100 ? 100 : brightness, w = warmth > 100 ? 100 : warmth;
    const uint32_t duty = KIBAN_LIGHT_DUTY_FULL * b * KIBAN_LIGHT_MAX_DUTY_PERCENT / 10000;
    const uint32_t cool_mix = 2 * (100 - w) > 100 ? 100 : 2 * (100 - w);
    const uint32_t warm_mix = 2 * w > 100 ? 100 : 2 * w;
    *cool = duty * cool_mix / 100;
    *warm = duty * warm_mix / 100;
}
