// Front light.
// E-Ink 4 Plus: two LED channels through a YX6016N driver, cool on GPIO6 and warm on GPIO7, each pin its EN / PWM
// input, active high [source] vendor board config (github.com/CloudZao/Metalio-E-INK4-Plus, MIT) config.h:100-101.
// Driven by LEDC PWM at 20 kHz, 10-bit, as the vendor [source] frontlight.cc; the duty is capped inside kiban
// (design/007). Nothing about the light is measured on our unit yet [to-verify].
// E-Ink 4: no front light; kiban_light_present() is false and the other functions return ESP_ERR_NOT_SUPPORTED.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// The board has a front light.
bool kiban_light_present(void);

// brightness 0..100 (0 = both pins low, PWM stopped), warmth 0..100 (0 = cool only, 100 = warm only, 50 = both
// channels at the full level); values above 100 count as 100. Call after kiban_board_init()
// (ESP_ERR_INVALID_STATE before). Thread-safe.
esp_err_t kiban_light_set(uint8_t brightness, uint8_t warmth);

// The last values set (brightness 0 after kiban_light_off(); warmth is kept). Either pointer may be NULL.
esp_err_t kiban_light_get(uint8_t *brightness, uint8_t *warmth);

// Both pins low, PWM stopped (kiban_light_set(0, warmth)).
esp_err_t kiban_light_off(void);

#ifdef __cplusplus
}
#endif
