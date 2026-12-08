// Sleep, wake and power-off.
// E-Ink 4: ESP32 deep sleep does NOT power the board down: the main and panel/SD rails, the modem and the BT audio
// module stay powered [community] FreeInk metalio-eink4-support.md:117-121. kiban_power_off() cuts power within
// ~2 s even with USB attached, and the PCF8563 INT line can power the board back on (kiban_rtc_wake_after() before
// power-off) [measured] research/003 P7.
// E-Ink 4 Plus, first round (design/005 §3, §4.5): light sleep and power-off (P13 pulse train, being verified on
// the device). No wake-capable GPIO for the POWER key is known, so kiban_power_deep_sleep() and
// kiban_power_off_for() are not declared on the Plus.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_sleep.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t timer_ms;      // 0 = no timer wake
    bool power_key;         // wake on POWER (E-Ink 4 GPIO3, active low; Plus: see kiban_power_light_sleep())
} kiban_wake_cfg_t;

// Amplifier off and touch controller to sleep (low level; prefer kiban_power_prepare()). Plus: nothing to do yet.
esp_err_t kiban_power_quiesce(void);

// Close everything kiban owns before sleep / power-off: audio (amp off, I2S/UART released), panel to deep
// sleep if initialised, touch to sleep, SD card unmounted, motor off. The caller closes its own files first.
// Plus: front light off (kiban/light.h), SD card unmounted, motor off, panel rails forced off.
esp_err_t kiban_power_prepare(void);

// Light sleep: RAM and peripherals keep state; returns the wake cause. USB-Serial/JTAG may drop.
// Plus: power_key wakes on the expander INT line (GPIO2, low), which the TCA9555 pulls low when an input changes
// (POWER is TCA P17); the inputs are read just before sleeping so the line starts high [to-verify on the device].
// The front light is off while asleep and back at its last setting after (design/007).
esp_sleep_wakeup_cause_t kiban_power_light_sleep(const kiban_wake_cfg_t *wake);

// Hardware power-off via the power-switch chip. On battery it does not return. Returns
// ESP_ERR_TIMEOUT after max_ms when external power keeps the board on (caller then falls back,
// e.g. to deep sleep with POWER wake). Call kiban_power_quiesce() and put the panel to sleep first.
// Plus: 100 ms high / 100 ms low pulses on TCA P13 (idle low), the vendor's sequence. The panel rails are forced
// off first and the call is refused if that fails; never call it while kiban_panel_submit() runs in another task
// (the refresh could power the rails up again).
esp_err_t kiban_power_off(uint32_t max_ms);

#if !CONFIG_KIBAN_BOARD_EINK4PLUS
// Power off and come back after `seconds` (0 = stay off until POWER): kiban_power_prepare(), arm the RTC
// (1 Hz up to 255 s, 1/60 Hz up to 255 min), pulse the power-switch chip. If power stays on (it did not on
// this unit, even with USB [measured]), falls back to deep sleep with the same timer and POWER wake.
// Does not return.
void kiban_power_off_for(uint32_t seconds) __attribute__((noreturn));
#endif

// USB attach on battery. With no VBUS, the USB-Serial/JTAG keeps its D+ pull-up on, and a Type-C host plugged in
// then never attaches: no CC event, no VBUS, no charging, no USB, until a deep sleep (which cuts the pad) [measured].
// Forcing the pull-up off made the host attach within ~1 s [measured]. [inference] D+ feeds VBUS through the board,
// so the host never sees vSafe0V. Call this every few seconds while awake: it reads VBUS (kiban_charger_vbus_present)
// and forces the D+ pull-up off while there is none, and gives it back to the USB-Serial/JTAG when VBUS comes so the
// host enumerates. On a read error the pull-up is left as it is. `vbus` may be NULL.
// Plus: reads VBUS only (the S31's USB routing differs; the pull-up is not touched).
esp_err_t kiban_power_usb_poll(bool *vbus);

#if !CONFIG_KIBAN_BOARD_EINK4PLUS
// Deep sleep: wakes through a reset. Does not return.
void kiban_power_deep_sleep(const kiban_wake_cfg_t *wake) __attribute__((noreturn));
#endif

#ifdef __cplusplus
}
#endif
