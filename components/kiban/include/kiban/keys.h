// Debounced key events for every input key, same names on both boards. Polling only: on the E-Ink 4 TCA9555
// P1.2 toggles on its own and pulses the expander INT (GPIO2), so GPIO2 is unusable as an interrupt or wake
// source [measured] research/003 P7 (on the Plus not yet known, design/005 §7). Call kiban_keys_poll() every
// 10-20 ms from one task.
// Pins: E-Ink 4 in the list below; Plus POWER TCA P17, AI = top key GPIO61, VOL+ P10, VOL- P11, cover keys from
// the FT6336U at y = 1600 (research/005).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "kiban/touch.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KIBAN_KEY_POWER = 0,   // GPIO3, external pull-up, active low
    KIBAN_KEY_AI,          // GPIO0 (BOOT strap): internal pull-up, active low, never driven
    KIBAN_KEY_VOL_UP,      // TCA9555 P1.0, active low
    KIBAN_KEY_VOL_DOWN,    // TCA9555 P0.7, active low
    KIBAN_KEY_COVER_LEFT,  // touch (80,900); Plus (100,1600)
    KIBAN_KEY_COVER_MIDDLE,// touch (400,900); Plus (200,1600)
    KIBAN_KEY_COVER_RIGHT, // touch (240,900); Plus (300,1600)
    KIBAN_KEY_COUNT
} kiban_key_t;

typedef enum { KIBAN_KEY_PRESS, KIBAN_KEY_LONG, KIBAN_KEY_RELEASE } kiban_key_action_t;

typedef struct {
    kiban_key_t key;
    kiban_key_action_t action;
    bool after_long;      // RELEASE that follows a LONG
    int64_t t_us;
} kiban_key_event_t;

typedef struct {
    uint32_t debounce_ms;  // default 20
    uint32_t long_ms;      // default 600
    bool cover_keys;       // read the touch controller for the cover keys (default true)
} kiban_keys_cfg_t;

#define KIBAN_KEYS_CFG_DEFAULT() { .debounce_ms = 20, .long_ms = 600, .cover_keys = true }

// Requires kiban_board_init(). Configures GPIO0/GPIO3 inputs (GPIO0 internal pull-up) and the touch driver.
esp_err_t kiban_keys_init(const kiban_keys_cfg_t *cfg);
// Sample all keys once; writes up to max events, returns how many.
size_t kiban_keys_poll(int64_t now_us, kiban_key_event_t *ev, size_t max);
// Current debounced state of one key.
bool kiban_keys_down(kiban_key_t key);

// The touch report the last kiban_keys_poll() read for the cover keys (cfg.cover_keys): true if that read
// succeeded. Lets a product handle on-screen touch from the same transfer instead of reading the controller again.
bool kiban_keys_last_touch(kiban_touch_point_t *p);

#ifdef __cplusplus
}
#endif
