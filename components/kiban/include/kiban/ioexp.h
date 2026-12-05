// TCA9555 16-bit I2C IO expander at 0x20 (both boards). Low level: products normally use keys.h / board.h.
// Pin numbers 0..15: 0..7 = P0.0..P0.7, 8..15 = P1.0..P1.7. What each pin does is a board fact and not public
// (design/005 §2.3).
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KIBAN_IOEXP_ADDR 0x20

// Register pairs (low byte = port 0, high byte = port 1).
#define KIBAN_IOEXP_REG_INPUT    0x00
#define KIBAN_IOEXP_REG_OUTPUT   0x02
#define KIBAN_IOEXP_REG_POLARITY 0x04
#define KIBAN_IOEXP_REG_CONFIG   0x06  // 1 = input, 0 = output

// Probe the expander, retrying (with I2C bus recovery) for up to wait_ms.
// Some boards do not answer on I2C until ~2 s after power-up [community] FreeInk 29ae30b.
esp_err_t kiban_ioexp_init(i2c_master_bus_handle_t bus, uint32_t wait_ms);
esp_err_t kiban_ioexp_read16(uint8_t reg, uint16_t *out);
esp_err_t kiban_ioexp_write16(uint8_t reg, uint16_t value);
// Read-modify-write of the output latch; serialised with an internal mutex.
esp_err_t kiban_ioexp_set(uint8_t pin, bool high);
esp_err_t kiban_ioexp_get_input(uint8_t pin, bool *high);

#ifdef __cplusplus
}
#endif
