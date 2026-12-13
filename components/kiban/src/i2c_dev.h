// Internal: shared, locked I2C device handles for the board's register-mapped chips, and the one transfer path
// every kiban I2C access uses.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

#define KIBAN_I2C_XFER_TIMEOUT_MS 50
#define KIBAN_I2C_RX_MAX 32

// Every kiban I2C transfer goes through here (design/005 §8, 2026-12-05):
// - one bus-wide lock: transfers never overlap, whichever task or device;
// - reads land in a static bounce buffer and are copied out only on success, so an interrupt that completes after
//   the caller gave up (timeout) cannot write into the caller's stack;
// - on the E-Ink 4 Plus, after any failed transfer, a short pause and a "cleanser": one successful 1-byte read from
//   the TCA9555 (always present). Reason: in ESP-IDF 6.1.1's i2c_master a read that NACKs or times out leaves
//   `contains_read` set (cleared only by the receive ISR, i2c_master.c:292 / :777; not by the next transaction start
//   nor by i2c_master_probe), so a later transaction's ISR copies RX bytes through stale read state. On the Plus this
//   corrupted TCA9555 read-modify-writes (P05 cleared) and stacks (two panics). The cleanser's completion clears it.
// w/wn: bytes to write (wn > 0); r/rn: bytes to read after a repeated start (rn = 0: write only, rn <= KIBAN_I2C_RX_MAX).
esp_err_t kiban_i2c_xfer(i2c_master_dev_handle_t h, const uint8_t *w, size_t wn, uint8_t *r, size_t rn, int timeout_ms);
void kiban_i2c_counts(uint32_t *failures, uint32_t *cleansed);

// The quiet window made binding (design/005 §8): kiban's public I2C entry points call this first, before any kiban
// lock, and wait while kiban_panel_bus_quiet() (bounded, 3.5 s; counted in kiban_i2c_stats_t). The panel's own paths
// (plus_power.c, the rail guard, the shutdown handler) and ioexp_port.h's internal calls do not: they must not wait
// for the window they are part of. Not inside kiban_i2c_xfer: a caller holding the expander's lock would stall the
// panel, which needs that lock in its window. The E-Ink 4: nothing (its panel is on SPI).
void kiban_i2c_quiet_wait(void);

// kiban_i2c_rd / wr / wr_buf / wr16 wait for the quiet window (above); the device modules that use them (charger,
// gauge, RTC, IMU) are the products' I2C, never the panel's.   // failed transfers / cleansers that succeeded
// A handle made outside dev_for (the expander's), so a failure's log line and kiban_board_i2c_stats name its address.
void kiban_i2c_know(i2c_master_dev_handle_t h, uint8_t addr);

esp_err_t kiban_i2c_rd(uint8_t addr, uint8_t reg, uint8_t *buf, size_t n);
esp_err_t kiban_i2c_wr(uint8_t addr, uint8_t reg, uint8_t val);
esp_err_t kiban_i2c_wr_buf(uint8_t addr, uint8_t reg, const uint8_t *data, size_t n);   // n <= 15
esp_err_t kiban_i2c_wr16(uint8_t addr, uint8_t reg, uint16_t val);   // little-endian word, one transaction
