// TCA9555 driver. Register sequence follows the vendor firmware (MIT,
// CloudZao/Metalio-E-INK4 main/boards/common/bus/IOExpander.hpp) and FreeInk SDK
// (MIT, libs/hardware/BoardConfig/include/MetalioEInk4Board.h).
// The only owner of the expander's device handle and lock (design/005 §2.2); see ioexp_port.h.
#include "kiban/ioexp.h"

#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "i2c_dev.h"
#include "ioexp_port.h"
#include "kiban/board.h"
#include "sdkconfig.h"

static const char *TAG = "kiban.ioexp";
static const int XFER_TIMEOUT_MS = 50;
#define LOCK_WAIT_MS 200   // bounded: a power-down path must not hang behind a stuck transfer

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static SemaphoreHandle_t s_lock;
static uint8_t s_shadow[2][2];   // [output, config][port]: loaded once (kiban_ioexp_shadow_load), then as written
static bool s_shadow_ok[2][2];

// Port 1 of the Plus holds shared lines (P12 shared reset, P13 power-off pulses, P14 shared rail) that kiban must
// not write in this round (design/005 §4.2), so the 16-bit writers refuse output, polarity and config there.
#if CONFIG_KIBAN_BOARD_EINK4
#define WRITE16_ALLOWED 1
#else
#define WRITE16_ALLOWED 0
#endif

esp_err_t kiban_ioexp_read16(uint8_t reg, uint16_t *out)
{
    ESP_RETURN_ON_FALSE(s_dev && out, ESP_ERR_INVALID_STATE, TAG, "not initialised");
    kiban_i2c_quiet_wait();   // public: the products' reads (the panel uses kiban_ioexp_read_regs)
    uint8_t buf[2];
    ESP_RETURN_ON_ERROR(kiban_i2c_xfer(s_dev, &reg, 1, buf, 2, XFER_TIMEOUT_MS), TAG, "read 0x%02x", reg);
    *out = (uint16_t)buf[0] | ((uint16_t)buf[1] << 8);
    return ESP_OK;
}

esp_err_t kiban_ioexp_write16(uint8_t reg, uint16_t value)
{
    ESP_RETURN_ON_FALSE(s_dev, ESP_ERR_INVALID_STATE, TAG, "not initialised");
    ESP_RETURN_ON_FALSE(WRITE16_ALLOWED, ESP_ERR_NOT_SUPPORTED, TAG, "16-bit writes refused on this board");
    kiban_i2c_quiet_wait();
    const uint8_t buf[3] = {reg, (uint8_t)value, (uint8_t)(value >> 8)};
    return kiban_i2c_xfer(s_dev, buf, sizeof buf, NULL, 0, XFER_TIMEOUT_MS);
}

esp_err_t kiban_ioexp_set(uint8_t pin, bool high)
{
    ESP_RETURN_ON_FALSE(pin < 16, ESP_ERR_INVALID_ARG, TAG, "pin %u", pin);
    ESP_RETURN_ON_FALSE(s_lock, ESP_ERR_INVALID_STATE, TAG, "not initialised");
#if !WRITE16_ALLOWED
    ESP_RETURN_ON_FALSE(pin < 8, ESP_ERR_NOT_SUPPORTED, TAG, "port 1 is not written on this board");
    kiban_i2c_quiet_wait();   // before the expander's lock, which the panel takes in its window
    return kiban_ioexp_port_update(0, (uint8_t)(1u << pin), high ? (uint8_t)(1u << pin) : 0);
#else
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint16_t v;
    esp_err_t err = kiban_ioexp_read16(KIBAN_IOEXP_REG_OUTPUT, &v);
    if (err == ESP_OK) {
        v = high ? (v | (1u << pin)) : (v & ~(1u << pin));
        err = kiban_ioexp_write16(KIBAN_IOEXP_REG_OUTPUT, v);
    }
    xSemaphoreGive(s_lock);
    return err;
#endif
}

esp_err_t kiban_ioexp_get_input(uint8_t pin, bool *high)
{
    ESP_RETURN_ON_FALSE(pin < 16 && high, ESP_ERR_INVALID_ARG, TAG, "pin %u", pin);
    uint16_t v;
    ESP_RETURN_ON_ERROR(kiban_ioexp_read16(KIBAN_IOEXP_REG_INPUT, &v), TAG, "input");
    *high = (v >> pin) & 1u;
    return ESP_OK;
}

esp_err_t kiban_ioexp_read_regs(uint8_t reg, uint8_t *buf, size_t n)
{
    if (!s_dev || !s_lock) return ESP_ERR_INVALID_STATE;
    if (!buf || n < 1 || n > 2) return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_WAIT_MS)) != pdTRUE) return ESP_ERR_TIMEOUT;
    esp_err_t err = kiban_i2c_xfer(s_dev, &reg, 1, buf, n, XFER_TIMEOUT_MS);
    xSemaphoreGive(s_lock);
    return err;
}

// Writes of the output and configuration registers come from a shadow that is loaded once by
// kiban_ioexp_shadow_load() (two reads that agree) and is never re-read for a read-modify-write: our own outputs are
// known, so a corrupted read can no longer be written back (design/005 §8: P05 was cleared that way).
//
// Guards on the E-Ink 4 Plus (refused with an error log, nothing written), output register:
//  - P05 (camera / screen rail), P12 (shared reset), P14 (shared rail): never driven from high to low;
//  - P13 (power-off pulse line): driven high only by kiban_power_off (IOEXP_OWNER_POWEROFF);
//  - P00..P02 (TPS65185 VCOM_CTRL, PWRUP, WAKEUP): changed only by the panel power (IOEXP_OWNER_PANEL).
// Configuration register: none of P00..P05, P12..P14 is ever turned from an output into an input.
#if CONFIG_KIBAN_BOARD_EINK4PLUS
#define P0_CTRL     0x07u   // P00..P02
#define P0_NO_FALL  0x20u   // P05
#define P1_NO_FALL  0x14u   // P12, P14
#define P1_PULSE    0x08u   // P13
#define P0_OUTPUTS  0x3Fu   // P00..P05
#define P1_OUTPUTS  0x1Cu   // P12..P14

static bool guard_ok(int which, uint8_t port, uint8_t from, uint8_t to, kiban_ioexp_owner_t owner)
{
    const uint8_t fell = (uint8_t)(from & ~to), rose = (uint8_t)(~from & to), changed = (uint8_t)(from ^ to);
    if (which == 1) {   // config: 1 = input
        const uint8_t outs = port ? P1_OUTPUTS : P0_OUTPUTS;
        if (rose & outs & ~from) {
            ESP_LOGE(TAG, "refused: config port %u 0x%02x -> 0x%02x would make an output an input", port, from, to);
            return false;
        }
        return true;
    }
    if (port == 0) {
        if (fell & P0_NO_FALL) { ESP_LOGE(TAG, "refused: P05 high -> low (0x%02x -> 0x%02x)", from, to); return false; }
        if ((changed & P0_CTRL) && owner != IOEXP_OWNER_PANEL) {
            ESP_LOGE(TAG, "refused: P00..P02 changed by a non-panel caller (0x%02x -> 0x%02x)", from, to);
            return false;
        }
    } else {
        if (fell & P1_NO_FALL) { ESP_LOGE(TAG, "refused: P12/P14 high -> low (0x%02x -> 0x%02x)", from, to); return false; }
        if ((rose & P1_PULSE) && owner != IOEXP_OWNER_POWEROFF) {
            ESP_LOGE(TAG, "refused: P13 high by a caller other than the power-off (0x%02x -> 0x%02x)", from, to);
            return false;
        }
    }
    return true;
}
#else
static bool guard_ok(int which, uint8_t port, uint8_t from, uint8_t to, kiban_ioexp_owner_t owner)
{
    (void)which; (void)port; (void)from; (void)to; (void)owner;
    return true;
}
#endif

esp_err_t kiban_ioexp_shadow_load(uint16_t *out, uint16_t *conf)
{
    if (!s_dev || !s_lock) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_WAIT_MS)) != pdTRUE) return ESP_ERR_TIMEOUT;
    esp_err_t err = ESP_ERR_INVALID_RESPONSE;
    uint16_t o[2] = {0}, c[2] = {0};
    for (int attempt = 0; attempt < 5; attempt++) {   // two consecutive pairs of reads must agree
        bool ok = true;
        for (int k = 0; k < 2 && ok; k++) {
            uint8_t r = KIBAN_IOEXP_REG_OUTPUT, b[2];
            ok = kiban_i2c_xfer(s_dev, &r, 1, b, 2, XFER_TIMEOUT_MS) == ESP_OK;
            o[k] = (uint16_t)(b[0] | (b[1] << 8));
            r = KIBAN_IOEXP_REG_CONFIG;
            ok = ok && kiban_i2c_xfer(s_dev, &r, 1, b, 2, XFER_TIMEOUT_MS) == ESP_OK;
            c[k] = (uint16_t)(b[0] | (b[1] << 8));
        }
        if (ok && o[0] == o[1] && c[0] == c[1]) { err = ESP_OK; break; }
        ESP_LOGW(TAG, "shadow load attempt %d: reads disagree or failed (out 0x%04x/0x%04x conf 0x%04x/0x%04x)",
                 attempt + 1, o[0], o[1], c[0], c[1]);
    }
    if (err == ESP_OK) {
        s_shadow[0][0] = (uint8_t)o[0]; s_shadow[0][1] = (uint8_t)(o[0] >> 8);
        s_shadow[1][0] = (uint8_t)c[0]; s_shadow[1][1] = (uint8_t)(c[0] >> 8);
        s_shadow_ok[0][0] = s_shadow_ok[0][1] = s_shadow_ok[1][0] = s_shadow_ok[1][1] = true;
        if (out) *out = o[0];
        if (conf) *conf = c[0];
    }
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t kiban_ioexp_shadow_check(uint16_t *real_out, uint16_t *shadow_out)
{
    if (!s_dev || !s_lock || !s_shadow_ok[0][0] || !s_shadow_ok[0][1]) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_WAIT_MS)) != pdTRUE) return ESP_ERR_TIMEOUT;
    uint8_t r = KIBAN_IOEXP_REG_OUTPUT, b[2];
    esp_err_t err = kiban_i2c_xfer(s_dev, &r, 1, b, 2, XFER_TIMEOUT_MS);   // compared only, never written back
    const uint16_t sh = (uint16_t)(s_shadow[0][0] | (s_shadow[0][1] << 8));
    xSemaphoreGive(s_lock);
    if (err != ESP_OK) return err;
    const uint16_t real = (uint16_t)(b[0] | (b[1] << 8));
    if (real_out) *real_out = real;
    if (shadow_out) *shadow_out = sh;
    return real == sh ? ESP_OK : ESP_ERR_INVALID_STATE;
}

// which: 0 = output register (0x02 + port), 1 = configuration register (0x06 + port).
static esp_err_t port_rmw(int which, uint8_t port, uint8_t mask, uint8_t value, kiban_ioexp_owner_t owner)
{
    if (!s_dev || !s_lock) return ESP_ERR_INVALID_STATE;
    if (port > 1) return ESP_ERR_INVALID_ARG;
    const uint8_t reg = (uint8_t)((which ? KIBAN_IOEXP_REG_CONFIG : KIBAN_IOEXP_REG_OUTPUT) + port);
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_WAIT_MS)) != pdTRUE) return ESP_ERR_TIMEOUT;
    if (!s_shadow_ok[which][port]) {
        xSemaphoreGive(s_lock);
        ESP_LOGE(TAG, "refused: no verified shadow of register 0x%02x (kiban_ioexp_shadow_load)", reg);
        return ESP_ERR_INVALID_STATE;   // never guess the other bits
    }
    const uint8_t from = s_shadow[which][port];
    const uint8_t v = (uint8_t)((from & ~mask) | (value & mask));
    if (!guard_ok(which, port, from, v, owner)) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_NOT_ALLOWED;
    }
    esp_err_t err = ESP_OK;
    if (v != from) {
        const uint8_t b[2] = {reg, v};
        err = kiban_i2c_xfer(s_dev, b, 2, NULL, 0, XFER_TIMEOUT_MS);
        // On a failed write the chip may or may not hold v: keep the shadow (the caller sees the error and retries;
        // a later successful write sends the full byte again).
        if (err == ESP_OK) s_shadow[which][port] = v;
    }
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t kiban_ioexp_port_update_as(kiban_ioexp_owner_t owner, uint8_t port, uint8_t mask, uint8_t value)
{
    return port_rmw(0, port, mask, value, owner);
}

esp_err_t kiban_ioexp_port_update(uint8_t port, uint8_t mask, uint8_t value)
{
    return port_rmw(0, port, mask, value, IOEXP_OWNER_ANY);
}

esp_err_t kiban_ioexp_port_config(uint8_t port, uint8_t mask, uint8_t value)
{
    return port_rmw(1, port, mask, value, IOEXP_OWNER_ANY);
}

esp_err_t kiban_ioexp_init(i2c_master_bus_handle_t bus, uint32_t wait_ms)
{
    ESP_RETURN_ON_FALSE(bus, ESP_ERR_INVALID_ARG, TAG, "bus");
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
        ESP_RETURN_ON_FALSE(s_lock, ESP_ERR_NO_MEM, TAG, "mutex");
    }
    s_bus = bus;
    if (!s_dev) {
        const i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = KIBAN_IOEXP_ADDR,
            .scl_speed_hz = kiban_board_i2c_hz(),
        };
        ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev), TAG, "add device");
        kiban_i2c_know(s_dev, KIBAN_IOEXP_ADDR);
    }
    const int64_t deadline = esp_timer_get_time() + (int64_t)wait_ms * 1000;
    int attempt = 0;
    for (;;) {
        attempt++;
        uint16_t cfg;
        if (kiban_ioexp_read16(KIBAN_IOEXP_REG_CONFIG, &cfg) == ESP_OK) {
            ESP_LOGI(TAG, "TCA9555 answered on attempt %d (config=0x%04x)", attempt, cfg);
            return ESP_OK;
        }
        if (esp_timer_get_time() >= deadline) {
            ESP_LOGE(TAG, "TCA9555 did not answer after %d attempts / %lu ms", attempt, (unsigned long)wait_ms);
            return ESP_ERR_TIMEOUT;
        }
        i2c_master_bus_reset(s_bus);  // clock out a stuck slave (9 pulses + STOP)
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
