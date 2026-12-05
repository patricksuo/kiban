#include "i2c_dev.h"

#include <string.h>

#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kiban/board.h"
#include "sdkconfig.h"

static const char *TAG = "kiban.i2c";
#define MAX_DEVS 8
#define CLEANSER_ADDR 0x20   // TCA9555, on both boards
#define CLEANSER_REG 0x00    // input port 0

static struct { uint8_t addr; i2c_master_dev_handle_t h; } s_devs[MAX_DEVS];
static SemaphoreHandle_t s_lock;
static SemaphoreHandle_t s_bus_lock;   // one transfer at a time on the whole bus
static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t s_rx[KIBAN_I2C_RX_MAX]; // bounce buffer, internal RAM, used under s_bus_lock
static uint32_t s_failures, s_cleansed;

static void lazy_mutex(SemaphoreHandle_t *p)
{
    if (*p) return;
    SemaphoreHandle_t m = xSemaphoreCreateMutex();
    portENTER_CRITICAL(&s_init_mux);
    if (!*p) { *p = m; m = NULL; }
    portEXIT_CRITICAL(&s_init_mux);
    if (m) vSemaphoreDelete(m);
}

static i2c_master_dev_handle_t dev_for(uint8_t addr);

esp_err_t kiban_i2c_xfer(i2c_master_dev_handle_t h, const uint8_t *w, size_t wn, uint8_t *r, size_t rn, int timeout_ms)
{
    if (!h || !w || !wn || rn > KIBAN_I2C_RX_MAX || (rn && !r)) return ESP_ERR_INVALID_ARG;
#if CONFIG_KIBAN_BOARD_EINK4PLUS
    i2c_master_dev_handle_t cl = dev_for(CLEANSER_ADDR);   // before the bus lock: dev_for takes its own lock
#endif
    lazy_mutex(&s_bus_lock);
    if (xSemaphoreTake(s_bus_lock, pdMS_TO_TICKS(timeout_ms + 100)) != pdTRUE) return ESP_ERR_TIMEOUT;
    esp_err_t err = rn ? i2c_master_transmit_receive(h, w, wn, s_rx, rn, timeout_ms)
                       : i2c_master_transmit(h, w, wn, timeout_ms);
    if (err == ESP_OK) {
        if (rn) memcpy(r, s_rx, rn);
    } else {
        s_failures++;
#if CONFIG_KIBAN_BOARD_EINK4PLUS
        // Let a late completion interrupt land (in s_rx, not in a caller's stack), then clear the driver's stale
        // read state with one successful read.
        vTaskDelay(pdMS_TO_TICKS(2));
        if (cl && h != cl) {
            const uint8_t reg = CLEANSER_REG;
            uint8_t v;
            for (int i = 0; i < 2; i++)
                if (i2c_master_transmit_receive(cl, &reg, 1, &v, 1, KIBAN_I2C_XFER_TIMEOUT_MS) == ESP_OK) {
                    s_cleansed++;
                    break;
                }
        }
#endif
    }
    xSemaphoreGive(s_bus_lock);
    return err;
}

static i2c_master_dev_handle_t dev_for(uint8_t addr)
{
    lazy_mutex(&s_lock);
    i2c_master_dev_handle_t found = NULL;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < MAX_DEVS && !found; i++)
        if (s_devs[i].h && s_devs[i].addr == addr) found = s_devs[i].h;
    i2c_master_bus_handle_t bus = kiban_board_i2c();
    for (int i = 0; i < MAX_DEVS && !found && bus; i++) {
        if (s_devs[i].h) continue;
        const i2c_device_config_t cfg = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr,
                                         .scl_speed_hz = kiban_board_i2c_hz()};
        if (i2c_master_bus_add_device(bus, &cfg, &s_devs[i].h) == ESP_OK) {
            s_devs[i].addr = addr;
            found = s_devs[i].h;
        }
        break;
    }
    xSemaphoreGive(s_lock);
    return found;
}

void kiban_i2c_counts(uint32_t *failures, uint32_t *cleansed)
{
    if (failures) *failures = s_failures;
    if (cleansed) *cleansed = s_cleansed;
}

esp_err_t kiban_i2c_rd(uint8_t addr, uint8_t reg, uint8_t *buf, size_t n)
{
    i2c_master_dev_handle_t h = dev_for(addr);
    ESP_RETURN_ON_FALSE(h, ESP_ERR_INVALID_STATE, TAG, "no device 0x%02x", addr);
    return kiban_i2c_xfer(h, &reg, 1, buf, n, KIBAN_I2C_XFER_TIMEOUT_MS);
}

esp_err_t kiban_i2c_wr(uint8_t addr, uint8_t reg, uint8_t val)
{
    i2c_master_dev_handle_t h = dev_for(addr);
    ESP_RETURN_ON_FALSE(h, ESP_ERR_INVALID_STATE, TAG, "no device 0x%02x", addr);
    const uint8_t b[2] = {reg, val};
    return kiban_i2c_xfer(h, b, 2, NULL, 0, KIBAN_I2C_XFER_TIMEOUT_MS);
}

esp_err_t kiban_i2c_wr16(uint8_t addr, uint8_t reg, uint16_t val)
{
    i2c_master_dev_handle_t h = dev_for(addr);
    ESP_RETURN_ON_FALSE(h, ESP_ERR_INVALID_STATE, TAG, "no device 0x%02x", addr);
    const uint8_t b[3] = {reg, (uint8_t)val, (uint8_t)(val >> 8)};
    return kiban_i2c_xfer(h, b, 3, NULL, 0, KIBAN_I2C_XFER_TIMEOUT_MS);
}

esp_err_t kiban_i2c_wr_buf(uint8_t addr, uint8_t reg, const uint8_t *data, size_t n)
{
    ESP_RETURN_ON_FALSE(n <= 15, ESP_ERR_INVALID_ARG, TAG, "too long");
    i2c_master_dev_handle_t h = dev_for(addr);
    ESP_RETURN_ON_FALSE(h, ESP_ERR_INVALID_STATE, TAG, "no device 0x%02x", addr);
    uint8_t b[16];
    b[0] = reg;
    for (size_t i = 0; i < n; i++) b[1 + i] = data[i];
    return kiban_i2c_xfer(h, b, n + 1, NULL, 0, KIBAN_I2C_XFER_TIMEOUT_MS);
}
