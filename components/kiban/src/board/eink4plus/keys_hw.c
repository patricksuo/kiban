// E-Ink 4 Plus key pins [measured] research/005: POWER = TCA9555 P17, VOL+ P10, VOL- P11 (all low while pressed),
// AI = the top key on GPIO61 (BOOT strap, no board pull-up). Port 1 is only read.
#include "keys_hw.h"

#include "driver/gpio.h"
#include "ioexp_port.h"
#include "kiban/ioexp.h"
#include "kiban/panel.h"
#include "pins.h"
#include "plus_power.h"

esp_err_t kiban_keys_hw_init(void)
{
    const gpio_config_t io = {.pin_bit_mask = 1ULL << KIBAN_PIN_TOP_KEY, .mode = GPIO_MODE_INPUT,
                              .pull_up_en = GPIO_PULLUP_ENABLE};
    return gpio_config(&io);
}

// While a refresh runs the expander is not read from here: the refresh reads both input ports once per slot
// (11.8 ms) and its last port-1 byte is taken instead. Outside its slots (power-up, power-down: no read for longer
// than SEEN_MAX_MS) the previous state is kept.
#define SEEN_MAX_MS 40

bool kiban_keys_hw_bus_quiet(void) { return kiban_panel_bus_quiet(); }

void kiban_keys_hw_sample(bool raw[KIBAN_KEY_COUNT], const bool prev[KIBAN_KEY_COUNT])
{
    raw[KIBAN_KEY_AI] = gpio_get_level(KIBAN_PIN_TOP_KEY) == 0;
    uint8_t in1;
    const bool got = kiban_panel_bus_quiet() ? plus_tca_in1_seen(&in1, SEEN_MAX_MS)
                                        : kiban_ioexp_read_regs(KIBAN_IOEXP_REG_INPUT + 1, &in1, 1) == ESP_OK;
    if (got) {
        raw[KIBAN_KEY_POWER] = !(in1 & KIBAN_IOEXP_P1_POWER);
        raw[KIBAN_KEY_VOL_UP] = !(in1 & KIBAN_IOEXP_P1_VOL_UP);
        raw[KIBAN_KEY_VOL_DOWN] = !(in1 & KIBAN_IOEXP_P1_VOL_DOWN);
    } else {   // keep the previous raw state on an isolated read failure, or with no reading in a refresh
        raw[KIBAN_KEY_POWER] = prev[KIBAN_KEY_POWER];
        raw[KIBAN_KEY_VOL_UP] = prev[KIBAN_KEY_VOL_UP];
        raw[KIBAN_KEY_VOL_DOWN] = prev[KIBAN_KEY_VOL_DOWN];
    }
}
