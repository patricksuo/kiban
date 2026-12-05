// E-Ink 4 Plus key pins [measured] research/005: POWER = TCA9555 P17, VOL+ P10, VOL- P11 (all low while pressed),
// AI = the top key on GPIO61 (BOOT strap, no board pull-up). Port 1 is only read.
#include "keys_hw.h"

#include "driver/gpio.h"
#include "ioexp_port.h"
#include "kiban/ioexp.h"
#include "pins.h"

esp_err_t kiban_keys_hw_init(void)
{
    const gpio_config_t io = {.pin_bit_mask = 1ULL << KIBAN_PIN_TOP_KEY, .mode = GPIO_MODE_INPUT,
                              .pull_up_en = GPIO_PULLUP_ENABLE};
    return gpio_config(&io);
}

void kiban_keys_hw_sample(bool raw[KIBAN_KEY_COUNT], const bool prev[KIBAN_KEY_COUNT])
{
    raw[KIBAN_KEY_AI] = gpio_get_level(KIBAN_PIN_TOP_KEY) == 0;
    uint8_t in1;
    if (kiban_ioexp_read_regs(KIBAN_IOEXP_REG_INPUT + 1, &in1, 1) == ESP_OK) {
        raw[KIBAN_KEY_POWER] = !(in1 & KIBAN_IOEXP_P1_POWER);
        raw[KIBAN_KEY_VOL_UP] = !(in1 & KIBAN_IOEXP_P1_VOL_UP);
        raw[KIBAN_KEY_VOL_DOWN] = !(in1 & KIBAN_IOEXP_P1_VOL_DOWN);
    } else {   // keep the previous raw state on an isolated read failure
        raw[KIBAN_KEY_POWER] = prev[KIBAN_KEY_POWER];
        raw[KIBAN_KEY_VOL_UP] = prev[KIBAN_KEY_VOL_UP];
        raw[KIBAN_KEY_VOL_DOWN] = prev[KIBAN_KEY_VOL_DOWN];
    }
}
