// E-Ink 4 Plus sleep and power-off (design/005 §3, §4.5): light sleep, VBUS polling, motor off, power-off through
// the P13 pulse train (being verified on the device). No deep sleep.
#include "kiban/power.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ioexp_port.h"
#include "kiban/charger.h"
#include "kiban/ioexp.h"
#include "pins.h"

static const char *TAG = "kiban.power";

esp_err_t kiban_power_quiesce(void) { return ESP_OK; }   // amp and touch sleep are not ours yet (§3)

esp_err_t kiban_power_prepare(void)
{
    return kiban_ioexp_port_update(0, KIBAN_IOEXP_P0_MOTOR, 0);
}

esp_sleep_wakeup_cause_t kiban_power_light_sleep(const kiban_wake_cfg_t *w)
{
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    if (w->timer_ms) esp_sleep_enable_timer_wakeup((uint64_t)w->timer_ms * 1000);
    if (w->power_key) {
        // Reading the inputs clears a pending expander interrupt, so INT starts high.
        uint8_t in[2];
        kiban_ioexp_read_regs(KIBAN_IOEXP_REG_INPUT, in, 2);
        gpio_wakeup_enable(KIBAN_PIN_IOEXP_INT, GPIO_INTR_LOW_LEVEL);
        esp_sleep_enable_gpio_wakeup();
    }
    esp_err_t err = esp_light_sleep_start();
    if (w->power_key) gpio_wakeup_disable(KIBAN_PIN_IOEXP_INT);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "light sleep rejected: %s", esp_err_to_name(err));
        return ESP_SLEEP_WAKEUP_UNDEFINED;
    }
    const uint32_t m = esp_sleep_get_wakeup_causes();   // bit n = esp_sleep_wakeup_cause_t n
    for (int i = 0; i < 32; i++)
        if (m & (1u << i)) return (esp_sleep_wakeup_cause_t)i;
    return ESP_SLEEP_WAKEUP_UNDEFINED;
}

// The vendor's power-off [source] VB/config.h:91-93, VD/panel/epd_board_adapter.c:650-661: TCA P13 idles LOW and
// takes 15 pulses of 100 ms high / 100 ms low; the power switch cuts the battery. Bounded like the E-Ink 4's:
// pulses until power goes or max_ms passes, then P13 back low. Only bit P13 of port 1 is written (masked
// read-modify-write: P12 and P14 keep the levels read back). design/005 §4.5.
esp_err_t kiban_power_off(uint32_t max_ms)
{
    kiban_power_prepare();
    ESP_RETURN_ON_ERROR(kiban_ioexp_port_update(1, KIBAN_IOEXP_P1_PWR_PULSE, 0), TAG, "P13 low");
    ESP_RETURN_ON_ERROR(kiban_ioexp_port_config(1, KIBAN_IOEXP_P1_PWR_PULSE, 0), TAG, "P13 output");
    ESP_LOGW(TAG, "power off: pulsing P13 for up to %lu ms", (unsigned long)max_ms);
    for (uint32_t t = 0; t < max_ms; t += 200) {
        kiban_ioexp_port_update(1, KIBAN_IOEXP_P1_PWR_PULSE, KIBAN_IOEXP_P1_PWR_PULSE);
        vTaskDelay(pdMS_TO_TICKS(100));
        kiban_ioexp_port_update(1, KIBAN_IOEXP_P1_PWR_PULSE, 0);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    ESP_LOGW(TAG, "power off: still running after %lu ms (external power present?)", (unsigned long)max_ms);
    return ESP_ERR_TIMEOUT;
}

esp_err_t kiban_power_usb_poll(bool *vbus)
{
    bool in;
    ESP_RETURN_ON_ERROR(kiban_charger_vbus_present(&in), TAG, "vbus");
    if (vbus) *vbus = in;
    return ESP_OK;
}
