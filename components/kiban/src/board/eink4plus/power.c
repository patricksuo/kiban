// E-Ink 4 Plus sleep, first round (design/005 §3, §4.5): light sleep, VBUS polling, motor off. No deep sleep and no
// power-off until power-off is verified on the device; P13 (the power-off pulse line) is never touched here.
#include "kiban/power.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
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

esp_err_t kiban_power_off(uint32_t max_ms)
{
    (void)max_ms;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t kiban_power_usb_poll(bool *vbus)
{
    bool in;
    ESP_RETURN_ON_ERROR(kiban_charger_vbus_present(&in), TAG, "vbus");
    if (vbus) *vbus = in;
    return ESP_OK;
}
