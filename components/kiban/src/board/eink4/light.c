// E-Ink 4: no front light (kiban/light.h, design/005 §3 "later" rule, design/007).
#include "kiban/light.h"

bool kiban_light_present(void) { return false; }

esp_err_t kiban_light_set(uint8_t brightness, uint8_t warmth)
{
    (void)brightness;
    (void)warmth;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t kiban_light_get(uint8_t *brightness, uint8_t *warmth)
{
    if (brightness) *brightness = 0;
    if (warmth) *warmth = 0;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t kiban_light_off(void) { return ESP_ERR_NOT_SUPPORTED; }
