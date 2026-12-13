// Capacitive touch. E-Ink 4: CST816S at 0x15, portrait 480x800; the cover's three virtual keys report y beyond
// the panel (vendor: HOME (80,900), NEXT (240,900), PREV (400,900)).
// E-Ink 4 Plus: FT6336U at 0x38, portrait 684x1216 (x 0..683, y 0..1215); cover keys at y = 1600, x = 100 / 200 /
// 300 [measured] research/005. Its reset line (TCA P12) is shared with the modem and camera, so
// kiban_touch_sleep() and kiban_touch_reset() return ESP_ERR_NOT_SUPPORTED there (the vendor does the same).
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KIBAN_TOUCH_EV_DOWN = 0,
    KIBAN_TOUCH_EV_UP = 1,
    KIBAN_TOUCH_EV_CONTACT = 2,
    KIBAN_TOUCH_EV_NONE = 3,
} kiban_touch_event_t;

typedef struct {
    uint8_t fingers;        // 0 or 1
    uint8_t gesture;        // controller gesture code (0 = none)
    kiban_touch_event_t event;
    uint16_t x;             // native portrait, 0..479 on the panel
    uint16_t y;             // native portrait, 0..799 on the panel; larger = cover key area
} kiban_touch_point_t;

// Cover keys (the printed areas below the panel), named by physical position. Each reports a fixed
// coordinate while held [measured] research/003 P3: LEFT (80,900), MIDDLE (400,900), RIGHT (240,900);
// the vendor source comments swap MIDDLE and RIGHT. Their meaning (home / previous / next) is product policy.
typedef enum { KIBAN_COVER_NONE = 0, KIBAN_COVER_LEFT, KIBAN_COVER_MIDDLE, KIBAN_COVER_RIGHT } kiban_cover_key_t;
kiban_cover_key_t kiban_touch_cover_key(uint16_t x, uint16_t y);

// Finger taps land about +15..+22 px below the aimed point (y) [measured]; not corrected here.

// Requires kiban_board_init() (I2C bus up, touch reset released). Does not read a chip ID:
// the CST816S may NACK while nothing touches it.
esp_err_t kiban_touch_init(void);
// One read of the report registers. ESP_ERR_INVALID_RESPONSE / timeout while idle is normal (NACK). E-Ink 4 Plus:
// ESP_ERR_NOT_FINISHED, nothing read, while kiban_panel_bus_quiet() (read again after it; kiban_touch_contacts()).
esp_err_t kiban_touch_read(kiban_touch_point_t *out);
// INT line level (E-Ink 4 GPIO1, Plus GPIO5; active low while a report is pending).
bool kiban_touch_int_active(void);
// Contacts begun since the start, counted on the INT line without I2C (E-Ink 4 Plus: the controller pulses INT at
// every report while a finger is down, under 12 ms apart [measured: 668 of 668 gaps]; activity after KIBAN_TOUCH_CONTACT_GAP_MS of silence is a new contact). For
// the stretch in which the touch controller may not be read (kiban_panel_bus_quiet()): the difference across it is
// the number of contacts that began in it, and kiban_touch_read() afterwards still gives the last one's place with
// fingers 0 [measured] research/005. Always 0 on the E-Ink 4.
#define KIBAN_TOUCH_CONTACT_GAP_MS 60
uint32_t kiban_touch_contacts(void);
esp_err_t kiban_touch_sleep(void);   // 0xA5 = 0x03; wake needs kiban_touch_reset()
esp_err_t kiban_touch_reset(void);   // reset pulse via TCA9555 P1.1, then 120 ms settle

#ifdef __cplusplus
}
#endif
