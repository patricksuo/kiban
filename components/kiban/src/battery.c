#include "kiban/battery.h"

#include "esp_check.h"
#include "esp_log.h"

#include "charge_gate.h"

static const char *TAG = "kiban.battery";
static bool s_temp_blocked;       // the temperature asks for charging off
static kiban_charge_gate_t s_vgate;   // the cell's voltage asks for charging off
static bool s_off;                // charging is off by these gates

// Two reasons to keep charging off, one switch: the temperature (outside 0-45 C) and the cell's voltage (at
// KIBAN_CHARGE_STOP_MV until back at KIBAN_CHARGE_RESUME_MV, charge_gate.h). Charging is on only when neither asks.
static void charge_gates(const kiban_gauge_basic_t *gb, kiban_battery_t *o)
{
    o->temp_blocked = s_temp_blocked;
    o->volt_blocked = s_vgate.blocked;
    if (!kiban_charger_policy_ok()) return;   // charging is not ours to enable
    const int16_t t = gb->temp_c_x10;
    if (!s_temp_blocked) {
        s_temp_blocked = t < KIBAN_CHARGE_TEMP_MIN_C_X10 || t > KIBAN_CHARGE_TEMP_MAX_C_X10;
    } else if (t >= KIBAN_CHARGE_TEMP_MIN_C_X10 + KIBAN_CHARGE_TEMP_HYST_C_X10 &&
               t <= KIBAN_CHARGE_TEMP_MAX_C_X10 - KIBAN_CHARGE_TEMP_HYST_C_X10) {
        s_temp_blocked = false;
    }
    kiban_charge_gate_step(&s_vgate, gb->voltage_mv);
    const bool want_off = s_temp_blocked || s_vgate.blocked;
    // A failed write leaves s_off as it was, so the next poll tries again.
    if (want_off != s_off && kiban_charger_set_enabled(!want_off) == ESP_OK) {
        s_off = want_off;
        ESP_LOGW(TAG, "charging %s: %u mV, %d.%d C%s%s", want_off ? "stopped" : "resumed", (unsigned)gb->voltage_mv,
                 t / 10, t % 10 < 0 ? -(t % 10) : t % 10, s_temp_blocked ? ", temperature" : "",
                 s_vgate.blocked ? ", voltage" : "");
    }
    o->temp_blocked = s_temp_blocked;
    o->volt_blocked = s_vgate.blocked;
}

esp_err_t kiban_battery_poll(kiban_soc_t *soc, int64_t now_us, kiban_battery_t *o)
{
    ESP_RETURN_ON_ERROR(kiban_gauge_read_basic(&o->gauge), TAG, "gauge");
    ESP_RETURN_ON_ERROR(kiban_charger_status(&o->charger), TAG, "charger");
    o->charger_ok = kiban_charger_policy_ok();
    charge_gates(&o->gauge, o);

    // The charger can report pre-charge/CC while the cell is actually discharging, e.g. when the cell is
    // above VREG (measured: CHRG_STAT 1 at 4300 mV with VREG 4200, gauge -45 mA). Require current in.
    const bool charging = o->charger.chrg_stat >= 1 && o->gauge.avg_current_ma > 5;
    // Charging stopped by the voltage gate with nothing leaving the cell is a full cell on external power.
    const bool full = !charging && (o->charger.en_chg || o->volt_blocked) && o->gauge.avg_current_ma >= -5 &&
                      o->gauge.voltage_mv + 80 >= o->charger.vreg_mv;
    o->state = charging ? KIBAN_BAT_CHARGING : full ? KIBAN_BAT_FULL : KIBAN_BAT_DISCHARGING;

    const kiban_soc_sample_t in = {
        .mv = o->gauge.voltage_mv, .ma_now = o->gauge.current_ma, .ma_avg = o->gauge.avg_current_ma,
        .charging = charging, .terminated = full, .vreg_mv = (uint16_t)o->charger.vreg_mv, .now_us = now_us,
    };
    o->soc_pct = kiban_soc_update(soc, &in);
    o->display_pct = kiban_soc_display(soc, now_us, charging);
    o->critical = soc->critical;
    return ESP_OK;
}
