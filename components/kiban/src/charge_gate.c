#include "charge_gate.h"

bool kiban_charge_gate_step(kiban_charge_gate_t *g, uint16_t mv)
{
    const bool other = g->blocked ? mv <= KIBAN_CHARGE_RESUME_MV : mv >= KIBAN_CHARGE_STOP_MV;
    if (!other) {
        g->n = 0;
    } else if (++g->n >= KIBAN_CHARGE_GATE_READINGS) {
        g->blocked = !g->blocked;
        g->n = 0;
    }
    return g->blocked;
}
