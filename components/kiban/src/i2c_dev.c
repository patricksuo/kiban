#include "i2c_dev.h"

#include <stdatomic.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "pins.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kiban/board.h"
#include "sdkconfig.h"

static const char *TAG = "kiban.i2c";
#define MAX_DEVS 8
#define CLEANSER_ADDR 0x20   // TCA9555, on both boards
#if CONFIG_KIBAN_BOARD_EINK4PLUS
#define LOCK_SLACK_MS (2 * KIBAN_I2C_XFER_TIMEOUT_MS + 50)
#else
#define LOCK_SLACK_MS 100
#endif
#define CLEANSER_REG 0x00    // input port 0

static struct { uint8_t addr; i2c_master_dev_handle_t h; } s_devs[MAX_DEVS];
static SemaphoreHandle_t s_lock;
static SemaphoreHandle_t s_bus_lock;   // one transfer at a time on the whole bus
static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t s_rx[KIBAN_I2C_RX_MAX]; // bounce buffer, internal RAM, used under s_bus_lock
static uint32_t s_failures, s_cleansed;
static kiban_i2c_stats_t s_st;         // written under s_bus_lock
static int64_t s_run_t0, s_run_log;    // the current failure run's start and its last log line (us)

static atomic_uint s_lock_timeouts;   // callers that gave up waiting for the bus lock (outside it: atomic)
static atomic_uint s_quiet_waits, s_quiet_wait_max_ms, s_quiet_overruns;

#if CONFIG_KIBAN_BOARD_EINK4PLUS
#include "kiban/panel.h"
#define QUIET_WAIT_MAX_MS 3500   // a refresh's window is ≤ ≈ 2.9 s (a recovery's three runs have gaps between them)

void kiban_i2c_quiet_wait(void)
{
    if (!kiban_panel_bus_quiet()) return;
    const int64_t t0 = esp_timer_get_time();
    while (kiban_panel_bus_quiet() && esp_timer_get_time() - t0 < (int64_t)QUIET_WAIT_MAX_MS * 1000)
        vTaskDelay(pdMS_TO_TICKS(2) ? pdMS_TO_TICKS(2) : 1);
    const uint32_t ms = (uint32_t)((esp_timer_get_time() - t0 + 999) / 1000);
    atomic_fetch_add_explicit(&s_quiet_waits, 1, memory_order_relaxed);
    uint32_t prev = atomic_load_explicit(&s_quiet_wait_max_ms, memory_order_relaxed);
    while (ms > prev && !atomic_compare_exchange_weak(&s_quiet_wait_max_ms, &prev, ms)) {}
    if (kiban_panel_bus_quiet()) {   // a window that does not end: the transfer goes on rather than wait for ever
        atomic_fetch_add_explicit(&s_quiet_overruns, 1, memory_order_relaxed);
        ESP_LOGW(TAG, "the panel's quiet window lasted over %d ms: transfer anyway", QUIET_WAIT_MAX_MS);
    }
}
#else
void kiban_i2c_quiet_wait(void) {}   // the E-Ink 4's panel is on SPI
#endif

static struct { uint8_t addr; i2c_master_dev_handle_t h; } s_known[4];   // handles made elsewhere, for the log

void kiban_i2c_know(i2c_master_dev_handle_t h, uint8_t addr)
{
    for (int i = 0; i < 4; i++)
        if (!s_known[i].h || s_known[i].h == h) { s_known[i].h = h; s_known[i].addr = addr; return; }
}

static uint8_t addr_of(i2c_master_dev_handle_t h)
{
    for (int i = 0; i < MAX_DEVS; i++)
        if (s_devs[i].h == h) return s_devs[i].addr;
    for (int i = 0; i < 4; i++)
        if (s_known[i].h == h) return s_known[i].addr;
    return 0xFF;   // a handle neither made by dev_for nor told with kiban_i2c_know
}

// One failed transfer (under s_bus_lock): counted, and logged with its error at the start of a run of failures and
// at most once a second while the run lasts (a key poll fails every 80 ms while the bus is down).
static void note_failure(i2c_master_dev_handle_t h, esp_err_t err, size_t wn, size_t rn)
{
    const int64_t now = esp_timer_get_time();
    const int sda = gpio_get_level(KIBAN_PIN_I2C_SDA), scl = gpio_get_level(KIBAN_PIN_I2C_SCL);
    s_st.failures++;
    if (err == ESP_ERR_TIMEOUT) s_st.timeouts++;
    s_st.last_err = err;
    s_st.last_addr = addr_of(h);
    s_st.last_sda = (uint8_t)sda;
    s_st.last_scl = (uint8_t)scl;
    if (s_st.run == 0) s_run_t0 = now;
    s_st.run++;
    s_st.run_ms = (uint32_t)((now - s_run_t0) / 1000);
    if (s_st.run == 1 || now - s_run_log >= 1000000) {
        s_run_log = now;
        ESP_LOGW(TAG, "xfer failed: %s (0x%x) addr 0x%02x w %u r %u, SDA %d SCL %d, run %u over %u ms, total %u",
                 esp_err_to_name(err), (unsigned)err, s_st.last_addr, (unsigned)wn, (unsigned)rn, sda, scl,
                 (unsigned)s_st.run, (unsigned)s_st.run_ms, (unsigned)s_st.failures);
    }
}

static void note_success(void)
{
    if (s_st.run == 0) return;
    const uint32_t ms = (uint32_t)((esp_timer_get_time() - s_run_t0) / 1000);
    if (s_st.run > s_st.longest_run) { s_st.longest_run = s_st.run; s_st.longest_run_ms = ms; }
    if (s_st.run > 1) ESP_LOGW(TAG, "xfer ok again after %u failures over %u ms", (unsigned)s_st.run, (unsigned)ms);
    s_st.run = 0;
    s_st.run_ms = 0;
}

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
    // The wait outlasts the longest hold: another caller's transfer (≤ its own time-out, 50 ms for kiban's) and, on
    // the Plus, its failure path (2 ms + two cleanser reads of KIBAN_I2C_XFER_TIMEOUT_MS each).
    if (xSemaphoreTake(s_bus_lock, pdMS_TO_TICKS(timeout_ms + LOCK_SLACK_MS)) != pdTRUE) {
        atomic_fetch_add_explicit(&s_lock_timeouts, 1, memory_order_relaxed);
        ESP_LOGW(TAG, "bus lock not free within %d ms", timeout_ms + LOCK_SLACK_MS);
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = rn ? i2c_master_transmit_receive(h, w, wn, s_rx, rn, timeout_ms)
                       : i2c_master_transmit(h, w, wn, timeout_ms);
    if (err == ESP_OK) {
        if (rn) memcpy(r, s_rx, rn);
        note_success();
    } else {
        s_failures++;
        note_failure(h, err, wn, rn);
#if CONFIG_KIBAN_BOARD_EINK4PLUS
        // Let a late completion interrupt land (in s_rx, not in a caller's stack), then clear the driver's stale
        // read state with one successful read.
        vTaskDelay(pdMS_TO_TICKS(2));
        if (cl && h != cl) {
            const uint8_t reg = CLEANSER_REG;
            // into s_rx (internal RAM, ours under the lock): with CONFIG_I2C_ISR_IRAM_SAFE the driver refuses a read
            // buffer on a caller's stack in PSRAM
            for (int i = 0; i < 2; i++)
                if (i2c_master_transmit_receive(cl, &reg, 1, s_rx, 1, KIBAN_I2C_XFER_TIMEOUT_MS) == ESP_OK) {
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

void kiban_board_i2c_stats(kiban_i2c_stats_t *out)
{
    if (!out) return;
    *out = s_st;   // a snapshot without the bus lock: counters for a console, not for decisions
    out->cleansed = s_cleansed;
    out->lock_timeouts = atomic_load_explicit(&s_lock_timeouts, memory_order_relaxed);
    out->quiet_waits = atomic_load_explicit(&s_quiet_waits, memory_order_relaxed);
    out->quiet_wait_max_ms = atomic_load_explicit(&s_quiet_wait_max_ms, memory_order_relaxed);
    out->quiet_overruns = atomic_load_explicit(&s_quiet_overruns, memory_order_relaxed);
}

void kiban_i2c_counts(uint32_t *failures, uint32_t *cleansed)
{
    if (failures) *failures = s_failures;
    if (cleansed) *cleansed = s_cleansed;
}

esp_err_t kiban_i2c_rd(uint8_t addr, uint8_t reg, uint8_t *buf, size_t n)
{
    kiban_i2c_quiet_wait();
    i2c_master_dev_handle_t h = dev_for(addr);
    ESP_RETURN_ON_FALSE(h, ESP_ERR_INVALID_STATE, TAG, "no device 0x%02x", addr);
    return kiban_i2c_xfer(h, &reg, 1, buf, n, KIBAN_I2C_XFER_TIMEOUT_MS);
}

esp_err_t kiban_i2c_wr(uint8_t addr, uint8_t reg, uint8_t val)
{
    kiban_i2c_quiet_wait();
    i2c_master_dev_handle_t h = dev_for(addr);
    ESP_RETURN_ON_FALSE(h, ESP_ERR_INVALID_STATE, TAG, "no device 0x%02x", addr);
    const uint8_t b[2] = {reg, val};
    return kiban_i2c_xfer(h, b, 2, NULL, 0, KIBAN_I2C_XFER_TIMEOUT_MS);
}

esp_err_t kiban_i2c_wr16(uint8_t addr, uint8_t reg, uint16_t val)
{
    kiban_i2c_quiet_wait();
    i2c_master_dev_handle_t h = dev_for(addr);
    ESP_RETURN_ON_FALSE(h, ESP_ERR_INVALID_STATE, TAG, "no device 0x%02x", addr);
    const uint8_t b[3] = {reg, (uint8_t)val, (uint8_t)(val >> 8)};
    return kiban_i2c_xfer(h, b, 3, NULL, 0, KIBAN_I2C_XFER_TIMEOUT_MS);
}

esp_err_t kiban_i2c_wr_buf(uint8_t addr, uint8_t reg, const uint8_t *data, size_t n)
{
    ESP_RETURN_ON_FALSE(n <= 15, ESP_ERR_INVALID_ARG, TAG, "too long");
    kiban_i2c_quiet_wait();
    i2c_master_dev_handle_t h = dev_for(addr);
    ESP_RETURN_ON_FALSE(h, ESP_ERR_INVALID_STATE, TAG, "no device 0x%02x", addr);
    uint8_t b[16];
    b[0] = reg;
    for (size_t i = 0; i < n; i++) b[1 + i] = data[i];
    return kiban_i2c_xfer(h, b, n + 1, NULL, 0, KIBAN_I2C_XFER_TIMEOUT_MS);
}
