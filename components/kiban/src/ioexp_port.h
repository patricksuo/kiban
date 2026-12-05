// Internal: the TCA9555 has one owner, ioexp.c (design/005 §2.2). Other kiban modules (the Plus panel power,
// motor and board init) reach it only through these calls, which take ioexp.c's lock and touch one port's
// output byte at a time, so a write never rewrites the other port.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

// Raw read of n (1 or 2) consecutive registers starting at reg (e.g. KIBAN_IOEXP_REG_INPUT + 1 = input port 1).
esp_err_t kiban_ioexp_read_regs(uint8_t reg, uint8_t *buf, size_t n);

// Read-modify-write of one output port (0 or 1): bits in mask take value. One data byte, so the other port is
// never written. If the read fails, the last value read or written on this port is used when there is one (so
// a power-down still drives its lines low); the read error is returned even when the write succeeded. Without
// such a value nothing is written.
esp_err_t kiban_ioexp_port_update(uint8_t port, uint8_t mask, uint8_t value);

// Same, for the configuration register of one port (1 = input, 0 = output).
esp_err_t kiban_ioexp_port_config(uint8_t port, uint8_t mask, uint8_t value);
