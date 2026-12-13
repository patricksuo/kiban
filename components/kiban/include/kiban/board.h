// Board bring-up. One kiban, two boards, chosen at build time by CONFIG_KIBAN_BOARD_* (design/005 §1):
// the Metalio E-Ink 4 (ESP32-S3) and the Metalio E-Ink 4 Plus (ESP32-S31). Pins and expander bits are board
// facts and live inside kiban (src/board/<board>/pins.h), not in public headers.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "kiban/charger.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KIBAN_RAIL_MAIN = 0,      // E-Ink 4 P0.6: BT audio module, modem
    KIBAN_RAIL_PANEL_SD,      // E-Ink 4 P0.5: e-paper panel socket + SD card
} kiban_rail_t;

typedef struct {
    uint32_t i2c_hz;           // 0 = the board default (E-Ink 4 400 kHz, Plus 100 kHz)
    uint32_t expander_wait_ms; // how long to retry the expander at boot; default 3000
    kiban_charge_policy_t charge;   // applied at init; zero fields take the defaults (4200 mV, 480 mA, EN_TERM)
    bool leave_charger;             // true: do not touch the charger at all (diagnostics only). Always so on the Plus
} kiban_board_cfg_t;

#if CONFIG_KIBAN_BOARD_EINK4PLUS
// The Plus panel timing was validated with the shared bus at 100 kHz (design/004 S1-S9).
#define KIBAN_BOARD_I2C_HZ_DEFAULT 100000
#else
#define KIBAN_BOARD_I2C_HZ_DEFAULT 400000
#endif

#define KIBAN_BOARD_CFG_DEFAULT() { .i2c_hz = KIBAN_BOARD_I2C_HZ_DEFAULT, .expander_wait_ms = 3000, .charge = KIBAN_CHARGE_POLICY_DEFAULT() }

// E-Ink 4 bring-up, in this order:
//  1. I2C master bus on SDA41/SCL42.
//  2. TCA9555 with retries; output latch written BEFORE direction so no pin glitches:
//     USB mux -> ESP, PA switch -> ESP, amp OFF, main rail ON, power-off pulse line idle HIGH,
//     touch held in reset.
//  3. Panel/SD rail ON, 10 ms, release touch reset, 120 ms settle.
//  4. Motor GPIO low.
//  5. Charge policy applied and verified (3 attempts); if it cannot be applied, charging is left
//     disabled (fail closed) and kiban_board_charger_ok() returns false. init still returns ESP_OK.
// Mirrors the vendor boot levels; no power-off pulses.
// Plus bring-up: design/005 §4.1 (src/board/eink4plus/board.c). The charger is never written on the Plus.
esp_err_t kiban_board_init(const kiban_board_cfg_t *cfg);

i2c_master_bus_handle_t kiban_board_i2c(void);
uint32_t kiban_board_i2c_hz(void);

// Failed transfers on kiban's locked I2C path (every kiban I2C access except the E-Ink 4's touch reads, which NACK
// while the controller idles). A failure is also logged with its error, at the start of a run of failures and at
// most once a second during it. For a debug console; a snapshot, not synchronised.
typedef struct {
    uint32_t failures;         // failed transfers since boot
    uint32_t timeouts;         // of them ESP_ERR_TIMEOUT
    uint32_t cleansed;         // Plus: recovery reads that succeeded (design/005 §8)
    uint32_t run;              // consecutive failures right now (0: the last transfer succeeded)
    uint32_t run_ms;           // how long the current run has lasted
    uint32_t longest_run;      // the longest finished run, and its duration
    uint32_t longest_run_ms;
    esp_err_t last_err;        // the last failure: its error, the device (0xFF: a handle kiban_i2c does not know)
    uint8_t last_addr;
    uint8_t last_sda, last_scl; // the bus lines' levels read right after it (1 = idle high)
    uint32_t lock_timeouts;    // callers that gave up waiting for the bus lock (ESP_ERR_TIMEOUT, not in failures)
    uint32_t quiet_waits;      // Plus: public calls that waited for the panel's quiet window to end (panel.h)
    uint32_t quiet_wait_max_ms;
    uint32_t quiet_overruns;   // of them, waits that gave up after 3.5 s and transferred anyway
} kiban_i2c_stats_t;
void kiban_board_i2c_stats(kiban_i2c_stats_t *out);
// True when kiban's charge policy is in force. Always false on the Plus (charger read-only, design/005 §4.3).
bool kiban_board_charger_ok(void);

// "eink4" or "eink4plus", for logs.
const char *kiban_board_name(void);
// Battery capacity used for the state-of-charge estimate (battery_soc.h).
float kiban_board_battery_mah(void);
// Whether the USB-C port is routed to the ESP (USB-Serial/JTAG / OTG PHY). E-Ink 4: TCA9555 P0.0 high.
// E-Ink 4 Plus: always true (its analog switch on GPIO36 only chooses between the ESP's two USB PHYs).
// Read only; never changes the routing.
esp_err_t kiban_board_usb_on_esp(bool *on_esp);

// E-Ink 4 Plus: route the USB-C port to the high-speed OTG PHY (otg = true, USB drive mode) or back to
// USB-Serial/JTAG (otg = false: console, esptool): GPIO36 low / high (research/005). For kiban_usb; products do
// not call it. Board init routes to USB-Serial/JTAG. E-Ink 4: ESP_ERR_NOT_SUPPORTED (its OTG and USB-Serial/JTAG
// share one PHY, switched inside the chip).
esp_err_t kiban_board_usb_route_otg(bool otg);
// E-Ink 4 Plus: true while GPIO36 routes the port to the OTG PHY. E-Ink 4: false.
bool kiban_board_usb_routed_otg(void);

// Captured by kiban_board_init() before it touches the expander: shows whether the TCA9555 kept its state
// (output/config differ from the power-on default 0xffff) across the last power-off (open item B1).
typedef struct {
    int reset_reason;           // esp_reset_reason()
    uint16_t ioexp_output;      // TCA9555 output latch before init
    uint16_t ioexp_config;      // TCA9555 config before init
    bool ioexp_valid;
} kiban_board_boot_info_t;
kiban_board_boot_info_t kiban_board_boot_info(void);
// E-Ink 4 only; ESP_ERR_NOT_SUPPORTED on the Plus (its rails are shared and not kiban's to switch).
esp_err_t kiban_board_rail_set(kiban_rail_t rail, bool on);

#ifdef __cplusplus
}
#endif
