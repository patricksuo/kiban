// E-Ink 4 key pins: POWER GPIO3 (external pull-up), AI GPIO0 (BOOT strap, internal pull-up), VOL+ P1.0, VOL- P0.7.
#include "keys_hw.h"

#include "driver/gpio.h"
#include "kiban/ioexp.h"
#include "pins.h"

esp_err_t kiban_keys_hw_init(void)
{
    const gpio_config_t io = {.pin_bit_mask = (1ULL << KIBAN_PIN_BOOT_KEY) | (1ULL << KIBAN_PIN_POWER_KEY),
                              .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    return gpio_config(&io);   // GPIO0 has no external pull-up [measured]
}

void kiban_keys_hw_sample(bool raw[KIBAN_KEY_COUNT], const bool prev[KIBAN_KEY_COUNT])
{
    raw[KIBAN_KEY_POWER] = gpio_get_level(KIBAN_PIN_POWER_KEY) == 0;
    raw[KIBAN_KEY_AI] = gpio_get_level(KIBAN_PIN_BOOT_KEY) == 0;
    uint16_t in;
    if (kiban_ioexp_read16(KIBAN_IOEXP_REG_INPUT, &in) == ESP_OK) {
        raw[KIBAN_KEY_VOL_UP] = !((in >> KIBAN_IOEXP_VOL_UP) & 1);
        raw[KIBAN_KEY_VOL_DOWN] = !((in >> KIBAN_IOEXP_VOL_DOWN) & 1);
    } else {   // keep the previous raw state on an isolated read failure
        raw[KIBAN_KEY_VOL_UP] = prev[KIBAN_KEY_VOL_UP];
        raw[KIBAN_KEY_VOL_DOWN] = prev[KIBAN_KEY_VOL_DOWN];
    }
}

bool kiban_keys_hw_bus_quiet(void) { return false; }
