// Internal: the TCA9555 has one owner, ioexp.c (design/005 §2.2). Other kiban modules (the Plus panel power,
// motor, power-off and board init) reach it only through these calls, which take ioexp.c's lock and write one
// port's byte at a time, so a write never rewrites the other port.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    IOEXP_OWNER_ANY = 0,
    IOEXP_OWNER_PANEL,      // the Plus panel power (plus_power.c): P00..P02
    IOEXP_OWNER_POWEROFF,   // kiban_power_off on the Plus: P13 high
} kiban_ioexp_owner_t;

// Raw read of n (1 or 2) consecutive registers starting at reg (e.g. KIBAN_IOEXP_REG_INPUT + 1 = input port 1).
esp_err_t kiban_ioexp_read_regs(uint8_t reg, uint8_t *buf, size_t n);

// Loads the shadow of the output and configuration registers from the chip: two pairs of reads that must agree
// (up to 5 attempts). Required once before any port write. out / conf (optional) get the values.
esp_err_t kiban_ioexp_shadow_load(uint16_t *out, uint16_t *conf);

// Diagnostics: reads the output registers and compares them with the shadow (never writes from the read).
// ESP_OK = equal; ESP_ERR_INVALID_STATE = they differ (both values returned); other = the read failed.
esp_err_t kiban_ioexp_shadow_check(uint16_t *real_out, uint16_t *shadow_out);

// Write of one output port (0 or 1) from the shadow: bits in mask take value; nothing is read back. On the Plus the
// guards in ioexp.c apply (P05 / P12 / P14 never fall, P13 high only by the power-off, P00..P02 only by the panel
// power): a refused write returns ESP_ERR_NOT_ALLOWED and writes nothing.
esp_err_t kiban_ioexp_port_update(uint8_t port, uint8_t mask, uint8_t value);
esp_err_t kiban_ioexp_port_update_as(kiban_ioexp_owner_t owner, uint8_t port, uint8_t mask, uint8_t value);

// Same, for the configuration register of one port (1 = input, 0 = output).
esp_err_t kiban_ioexp_port_config(uint8_t port, uint8_t mask, uint8_t value);
