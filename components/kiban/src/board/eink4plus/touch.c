// FT6336U on the E-Ink 4 Plus. Report registers from 0x01: gesture, TD_STATUS (points in bits 3..0), P1_XH (event in
// bits 7..6), P1_XL, P1_YH, P1_YL: the same layout the CST816S driver reads, and what the Plus probe read on the
// device [measured] research/005. Reset (TCA P12) is shared with the modem and camera and is not touched.
#include "kiban/touch.h"

#include <stdatomic.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "i2c_dev.h"
#include "kiban/panel.h"
#include "kiban/board.h"
#include "pins.h"

static const char *TAG = "kiban.touch";
static i2c_master_dev_handle_t s_dev;

#define REG_GESTURE 0x01
#define XFER_TIMEOUT_MS 20
#define COVER_Y   1600
#define COVER_TOL 30      // vendor TOUCH_VK_TOL [source] VB/config.h

// INT falls at every report while a finger is down [measured] research/005: under 12 ms apart (668 of 668 gaps in
// contacts), 45 ms and more between two contacts, the line never seen low by a 15 ms poll. An edge after
// KIBAN_TOUCH_CONTACT_GAP_MS without one begins a contact.
static _Atomic uint32_t s_contacts;
static int64_t s_edge_at;       // ISR only

static void IRAM_ATTR int_isr(void *arg)
{
    (void)arg;
    const int64_t now = esp_timer_get_time();
    const int64_t gap = now - s_edge_at;
    if (!s_edge_at || gap > KIBAN_TOUCH_CONTACT_GAP_MS * 1000LL) atomic_fetch_add(&s_contacts, 1);
    s_edge_at = now;
}

uint32_t kiban_touch_contacts(void) { return atomic_load(&s_contacts); }

esp_err_t kiban_touch_init(void)
{
    i2c_master_bus_handle_t bus = kiban_board_i2c();
    ESP_RETURN_ON_FALSE(bus, ESP_ERR_INVALID_STATE, TAG, "board not initialised");
    if (!s_dev) {
        const i2c_device_config_t cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = KIBAN_TOUCH_ADDR,
            .scl_speed_hz = kiban_board_i2c_hz(),
        };
        ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &cfg, &s_dev), TAG, "add device");
        kiban_i2c_know(s_dev, KIBAN_TOUCH_ADDR);   // its failures logged with its address
    }
    const gpio_config_t intr = {.pin_bit_mask = 1ULL << KIBAN_PIN_TOUCH_INT, .mode = GPIO_MODE_INPUT,
                                .pull_up_en = GPIO_PULLUP_ENABLE, .intr_type = GPIO_INTR_NEGEDGE};
    ESP_RETURN_ON_ERROR(gpio_config(&intr), TAG, "int gpio");
    const esp_err_t ie = gpio_install_isr_service(0);   // INVALID_STATE: the product installed it already
    ESP_RETURN_ON_FALSE(ie == ESP_OK || ie == ESP_ERR_INVALID_STATE, ie, TAG, "isr service");
    gpio_isr_handler_remove(KIBAN_PIN_TOUCH_INT);
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(KIBAN_PIN_TOUCH_INT, int_isr, NULL), TAG, "int isr");
    return ESP_OK;
}

esp_err_t kiban_touch_read(kiban_touch_point_t *out)
{
    ESP_RETURN_ON_FALSE(s_dev && out, ESP_ERR_INVALID_STATE, TAG, "not initialised");
    // Not in the panel's quiet window (design/005 §8), and no wait for its end either: the key poll reads touch every
    // 15 ms and would stall for the whole refresh. A window that opens right after this check still gets this one
    // transfer.
    if (kiban_panel_bus_quiet()) return ESP_ERR_NOT_FINISHED;
    const uint8_t reg = REG_GESTURE;
    uint8_t b[6];
    esp_err_t err = kiban_i2c_xfer(s_dev, &reg, 1, b, sizeof b, XFER_TIMEOUT_MS);
    if (err != ESP_OK) return err;
    out->gesture = b[0];
    out->fingers = b[1] & 0x0F;
    out->event = (kiban_touch_event_t)(b[2] >> 6);
    out->x = (uint16_t)(((b[2] & 0x0F) << 8) | b[3]);
    out->y = (uint16_t)(((b[4] & 0x0F) << 8) | b[5]);
    return ESP_OK;
}

bool kiban_touch_int_active(void) { return gpio_get_level(KIBAN_PIN_TOUCH_INT) == 0; }

esp_err_t kiban_touch_sleep(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t kiban_touch_reset(void) { return ESP_ERR_NOT_SUPPORTED; }

kiban_cover_key_t kiban_touch_cover_key(uint16_t x, uint16_t y)
{
    if (y < COVER_Y - COVER_TOL || y > COVER_Y + COVER_TOL) return KIBAN_COVER_NONE;
    if (x >= 100 - COVER_TOL && x <= 100 + COVER_TOL) return KIBAN_COVER_LEFT;
    if (x >= 200 - COVER_TOL && x <= 200 + COVER_TOL) return KIBAN_COVER_MIDDLE;
    if (x >= 300 - COVER_TOL && x <= 300 + COVER_TOL) return KIBAN_COVER_RIGHT;
    return KIBAN_COVER_NONE;
}
