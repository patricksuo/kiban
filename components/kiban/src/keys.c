// Key events: debounce and long press here, raw sampling per board (keys_hw.h, design/005 §2.1).
#include "kiban/keys.h"

#include "esp_check.h"
#include "kiban/touch.h"
#include "keys_hw.h"

static const char *TAG = "kiban.keys";

typedef struct {
    bool raw, stable, long_fired;
    int64_t raw_since, down_since;
} key_state_t;

static key_state_t s_k[KIBAN_KEY_COUNT];
static kiban_keys_cfg_t s_cfg;
static bool s_init;

esp_err_t kiban_keys_init(const kiban_keys_cfg_t *cfg)
{
    const kiban_keys_cfg_t d = KIBAN_KEYS_CFG_DEFAULT();
    s_cfg = cfg ? *cfg : d;
    if (!s_cfg.debounce_ms) s_cfg.debounce_ms = d.debounce_ms;
    if (!s_cfg.long_ms) s_cfg.long_ms = d.long_ms;
    ESP_RETURN_ON_ERROR(kiban_keys_hw_init(), TAG, "key pins");
    if (s_cfg.cover_keys) ESP_RETURN_ON_ERROR(kiban_touch_init(), TAG, "touch");
    for (int i = 0; i < KIBAN_KEY_COUNT; i++) s_k[i] = (key_state_t){0};
    s_init = true;
    return ESP_OK;
}

// The touch report read by the last poll (cover keys on): products reuse it instead of reading the controller a
// second time per poll (one transfer less on the shared I2C bus, design/005 §8).
static kiban_touch_point_t s_touch;
static bool s_touch_ok;

bool kiban_keys_last_touch(kiban_touch_point_t *p)
{
    if (p) *p = s_touch;
    return s_cfg.cover_keys && s_touch_ok;
}

static void sample(bool raw[KIBAN_KEY_COUNT])
{
    bool prev[KIBAN_KEY_COUNT];
    for (int i = 0; i < KIBAN_KEY_COUNT; i++) {
        raw[i] = false;
        prev[i] = s_k[i].raw;
    }
    kiban_keys_hw_sample(raw, prev);
    if (kiban_keys_hw_bus_quiet()) {   // no touch read: the cover keys and the last touch report stay as they were
        raw[KIBAN_KEY_COVER_LEFT] = prev[KIBAN_KEY_COVER_LEFT];
        raw[KIBAN_KEY_COVER_MIDDLE] = prev[KIBAN_KEY_COVER_MIDDLE];
        raw[KIBAN_KEY_COVER_RIGHT] = prev[KIBAN_KEY_COVER_RIGHT];
        return;
    }
    if (s_cfg.cover_keys) {
        kiban_touch_point_t p;
        const esp_err_t te = kiban_touch_read(&p);
        if (te == ESP_ERR_NOT_FINISHED) {   // the panel's window opened after the check above: as in it
            raw[KIBAN_KEY_COVER_LEFT] = prev[KIBAN_KEY_COVER_LEFT];
            raw[KIBAN_KEY_COVER_MIDDLE] = prev[KIBAN_KEY_COVER_MIDDLE];
            raw[KIBAN_KEY_COVER_RIGHT] = prev[KIBAN_KEY_COVER_RIGHT];
            return;
        }
        s_touch_ok = te == ESP_OK;
        s_touch = s_touch_ok ? p : (kiban_touch_point_t){0};
        if (s_touch_ok && p.fingers) {   // NACK while untouched = no key
            switch (kiban_touch_cover_key(p.x, p.y)) {
            case KIBAN_COVER_LEFT: raw[KIBAN_KEY_COVER_LEFT] = true; break;
            case KIBAN_COVER_MIDDLE: raw[KIBAN_KEY_COVER_MIDDLE] = true; break;
            case KIBAN_COVER_RIGHT: raw[KIBAN_KEY_COVER_RIGHT] = true; break;
            default: break;
            }
        }
    }
}

size_t kiban_keys_poll(int64_t now, kiban_key_event_t *ev, size_t max)
{
    if (!s_init) return 0;
    bool raw[KIBAN_KEY_COUNT];
    sample(raw);
    size_t n = 0;
    const int64_t deb = (int64_t)s_cfg.debounce_ms * 1000, lng = (int64_t)s_cfg.long_ms * 1000;
    for (int i = 0; i < KIBAN_KEY_COUNT; i++) {
        key_state_t *k = &s_k[i];
        if (raw[i] != k->raw) { k->raw = raw[i]; k->raw_since = now; }
        if (k->raw != k->stable && now - k->raw_since >= deb) {
            k->stable = k->raw;
            if (k->stable) {
                k->down_since = now;
                k->long_fired = false;
                if (n < max) ev[n++] = (kiban_key_event_t){.key = (kiban_key_t)i, .action = KIBAN_KEY_PRESS, .t_us = now};
            } else if (n < max) {
                ev[n++] = (kiban_key_event_t){.key = (kiban_key_t)i, .action = KIBAN_KEY_RELEASE,
                                              .after_long = k->long_fired, .t_us = now};
            }
        }
        if (k->stable && !k->long_fired && now - k->down_since >= lng) {
            k->long_fired = true;
            if (n < max) ev[n++] = (kiban_key_event_t){.key = (kiban_key_t)i, .action = KIBAN_KEY_LONG, .t_us = now};
        }
    }
    return n;
}

bool kiban_keys_down(kiban_key_t key) { return key < KIBAN_KEY_COUNT && s_k[key].stable; }
