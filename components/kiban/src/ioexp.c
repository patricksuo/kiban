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
#include "ioexp_port.h"
#include "kiban/board.h"
#include "sdkconfig.h"

static const char *TAG = "kiban.ioexp";
static const int XFER_TIMEOUT_MS = 50;
#define LOCK_WAIT_MS 200   // bounded: a power-down path must not hang behind a stuck transfer

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static SemaphoreHandle_t s_lock;
static uint8_t s_shadow[2][2];   // [output, config][port]: last value read or written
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
    uint8_t buf[2];
    ESP_RETURN_ON_ERROR(i2c_master_transmit_receive(s_dev, &reg, 1, buf, 2, XFER_TIMEOUT_MS), TAG, "read 0x%02x", reg);
    *out = (uint16_t)buf[0] | ((uint16_t)buf[1] << 8);
    return ESP_OK;
}

esp_err_t kiban_ioexp_write16(uint8_t reg, uint16_t value)
{
    ESP_RETURN_ON_FALSE(s_dev, ESP_ERR_INVALID_STATE, TAG, "not initialised");
    ESP_RETURN_ON_FALSE(WRITE16_ALLOWED, ESP_ERR_NOT_SUPPORTED, TAG, "16-bit writes refused on this board");
    const uint8_t buf[3] = {reg, (uint8_t)value, (uint8_t)(value >> 8)};
    return i2c_master_transmit(s_dev, buf, sizeof buf, XFER_TIMEOUT_MS);
}

esp_err_t kiban_ioexp_set(uint8_t pin, bool high)
{
    ESP_RETURN_ON_FALSE(pin < 16, ESP_ERR_INVALID_ARG, TAG, "pin %u", pin);
    ESP_RETURN_ON_FALSE(s_lock, ESP_ERR_INVALID_STATE, TAG, "not initialised");
#if !WRITE16_ALLOWED
    ESP_RETURN_ON_FALSE(pin < 8, ESP_ERR_NOT_SUPPORTED, TAG, "port 1 is not written on this board");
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
    esp_err_t err = i2c_master_transmit_receive(s_dev, &reg, 1, buf, n, XFER_TIMEOUT_MS);
    xSemaphoreGive(s_lock);
    return err;
}

// which: 0 = output register (0x02 + port), 1 = configuration register (0x06 + port).
static esp_err_t port_rmw(int which, uint8_t port, uint8_t mask, uint8_t value)
{
    if (!s_dev || !s_lock) return ESP_ERR_INVALID_STATE;
    if (port > 1) return ESP_ERR_INVALID_ARG;
    const uint8_t reg = (uint8_t)((which ? KIBAN_IOEXP_REG_CONFIG : KIBAN_IOEXP_REG_OUTPUT) + port);
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_WAIT_MS)) != pdTRUE) return ESP_ERR_TIMEOUT;
    uint8_t cur;
    esp_err_t rerr = i2c_master_transmit_receive(s_dev, &reg, 1, &cur, 1, XFER_TIMEOUT_MS);
    if (rerr == ESP_OK) {
        s_shadow[which][port] = cur;
        s_shadow_ok[which][port] = true;
    } else if (!s_shadow_ok[which][port]) {
        xSemaphoreGive(s_lock);
        return rerr;   // no known value for the other bits: do not guess them
    }
    const uint8_t v = (uint8_t)((s_shadow[which][port] & ~mask) | (value & mask));
    const uint8_t b[2] = {reg, v};
    esp_err_t err = i2c_master_transmit(s_dev, b, 2, XFER_TIMEOUT_MS);
    if (err == ESP_OK) s_shadow[which][port] = v;
    xSemaphoreGive(s_lock);
    return err != ESP_OK ? err : rerr;
}

esp_err_t kiban_ioexp_port_update(uint8_t port, uint8_t mask, uint8_t value)
{
    return port_rmw(0, port, mask, value);
}

esp_err_t kiban_ioexp_port_config(uint8_t port, uint8_t mask, uint8_t value)
{
    return port_rmw(1, port, mask, value);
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
