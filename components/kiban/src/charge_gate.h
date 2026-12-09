// Internal: the charging voltage gate's decision (pure C; host test tests/host/test_charge_gate.c).
#pragma once

#include <stdbool.h>
#include <stdint.h>

// Charging is turned off when the gauge reads this or more, and on again when it reads the lower figure or less.
// A charger that regulates to its 4200 mV limit never shows the gauge more than about 4180 mV, so the gate leaves it
// alone; a charge that passes the limit (measured on one E-Ink 4: ended only by the charger's over-voltage protection,
// 4261-4303 mV by the gauge) is stopped here.
#define KIBAN_CHARGE_STOP_MV   4250
#define KIBAN_CHARGE_RESUME_MV 4150
// Readings in a row before the gate changes state (one noisy reading does not switch the charger).
#define KIBAN_CHARGE_GATE_READINGS 2

typedef struct {
    bool blocked;
    uint8_t n;   // readings in a row that ask for the other state
} kiban_charge_gate_t;

// One gauge reading; returns whether charging should be blocked now.
bool kiban_charge_gate_step(kiban_charge_gate_t *g, uint16_t mv);
