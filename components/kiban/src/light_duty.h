// Internal: the front light's brightness and warmth as two PWM duties (pure C; host test tests/host/test_light_duty.c).
#pragma once

#include <stdint.h>

#define KIBAN_LIGHT_DUTY_BITS 10
#define KIBAN_LIGHT_DUTY_FULL ((1u << KIBAN_LIGHT_DUTY_BITS) - 1)   // 1023

// Each channel's duty is capped at this share of the full duty, in percent: the vendor's
// BOARD_FRONTLIGHT_MAX_OUTPUT_PERCENT [source] config.h:103, frontlight.cc:328. Why the vendor caps it is not stated
// in its source (unknown: the LEDs' or the driver's rating, heat, the battery). Do not raise it without a
// measurement on the device.
#define KIBAN_LIGHT_MAX_DUTY_PERCENT 10

// brightness and warmth 0..100 (above 100 counts as 100) to the cool and warm channels' duties (0..1023), as the
// vendor mixes them [source] frontlight.cc:328-334: duty = 1023 * brightness * cap / 10000; cool gets
// min(100, 2 * (100 - warmth)) % of it, warm min(100, 2 * warmth) %.
void kiban_light_duties(uint8_t brightness, uint8_t warmth, uint32_t *cool, uint32_t *warm);
