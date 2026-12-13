// Vibration motor on GPIO44 (plain on/off; vendor short pulse = 35 ms).
#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Blocking; capped at 1000 ms. On the E-Ink 4 Plus the motor is on the I/O expander, which shares the bus with the
// panel: a pulse asked for while kiban_panel_busy() is dropped (ESP_ERR_INVALID_STATE, counted), and a submit that
// starts during a pulse waits for its end before driving the panel (up to 150 ms, then cuts it short;
// kiban_panel_stats_t.haptic_wait_ms).
esp_err_t kiban_haptic_pulse(uint32_t ms);
uint32_t kiban_haptic_dropped(void);   // pulses dropped since boot (always 0 on the E-Ink 4)

#ifdef __cplusplus
}
#endif
