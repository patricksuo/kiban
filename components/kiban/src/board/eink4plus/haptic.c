// Vibration motor on TCA9555 P03 (high = on) [measured] research/005: one-byte write of output port 0 under the
// expander's lock (ioexp_port.h), so it cannot race the panel power bits on the same port.
//
// The motor and the panel share the bus, and no other I2C may run in a refresh's quiet window (design/005 §8). A
// pulse asked for while a submit is under way is dropped (counted); a submit that starts while a pulse runs waits for
// its off write before its window (plus_haptic_settle). Two atomics in the order store-then-load on both sides:
// either the pulse sees the submit (and drops) or the submit sees the pulse (and waits), never neither.
#include "kiban/haptic.h"

#include <stdatomic.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ioexp_port.h"
#include "kiban/panel.h"
#include "pins.h"
#include "plus_haptic.h"

#define CUT_WAIT_MS 100   // after a cut: the off write (≤ one transfer and the expander's lock)

static atomic_int s_on;          // pulses between their start and their off write
static atomic_bool s_cut;        // a submit asks the pulse to end now
static atomic_uint s_dropped;

esp_err_t kiban_haptic_pulse(uint32_t ms)
{
    if (ms > 1000) ms = 1000;
    atomic_fetch_add(&s_on, 1);
    if (kiban_panel_busy()) {
        atomic_fetch_sub(&s_on, 1);
        atomic_fetch_add_explicit(&s_dropped, 1, memory_order_relaxed);
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&s_cut, false);   // only here: a dropped pulse must not undo a cut meant for one that runs
    esp_err_t err = kiban_ioexp_port_update(0, KIBAN_IOEXP_P0_MOTOR, KIBAN_IOEXP_P0_MOTOR);
    if (err == ESP_OK) {
        const int64_t end = esp_timer_get_time() + (int64_t)ms * 1000;
        while (esp_timer_get_time() < end && !atomic_load(&s_cut)) vTaskDelay(1);
    }
    const esp_err_t off = kiban_ioexp_port_update(0, KIBAN_IOEXP_P0_MOTOR, 0);   // after a failed on as well
    atomic_fetch_sub(&s_on, 1);
    return err != ESP_OK ? err : off;
}

uint32_t kiban_haptic_dropped(void) { return atomic_load_explicit(&s_dropped, memory_order_relaxed); }

uint32_t plus_haptic_settle(uint32_t max_ms)
{
    if (atomic_load(&s_on) <= 0) return 0;
    const int64_t t0 = esp_timer_get_time();
    while (atomic_load(&s_on) > 0 && esp_timer_get_time() - t0 < (int64_t)max_ms * 1000) vTaskDelay(1);
    if (atomic_load(&s_on) > 0) {
        atomic_store(&s_cut, true);
        while (atomic_load(&s_on) > 0 && esp_timer_get_time() - t0 < (int64_t)(max_ms + CUT_WAIT_MS) * 1000)
            vTaskDelay(1);
    }
    return (uint32_t)((esp_timer_get_time() - t0 + 999) / 1000);
}
