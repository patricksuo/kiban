// E-Ink 4 Plus sleep and power-off (design/005 §3, §4.5): light sleep, VBUS polling, motor off, power-off through
// the P13 pulse train (being verified on the device). No deep sleep.
#include "kiban/power.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/usb_serial_jtag_ll.h"
#include "plus_pins.h"
#include "plus_power.h"
#include "ioexp_port.h"
#include "kiban/audio.h"
#include "kiban/charger.h"
#include "kiban/ioexp.h"
#include "kiban/light.h"
#include "kiban/sdcard.h"
#include "pins.h"
#include "plus_light.h"

static const char *TAG = "kiban.power";

esp_err_t kiban_power_quiesce(void) { return kiban_audio_amp(false); }   // touch sleep is not ours yet (§3)

// Audio closed (amplifier off, I2S and UART released), front light off (both pins low, as the vendor before cutting its standby rails and before the power-off pulse
// [source] eink4_plus_power_hw.cc:173, :291; design/007), SD card unmounted (as on the E-Ink 4; the caller closes its
// own files first), motor off and the panel rails forced off (the caller may not own the panel: forcing is the abort
// path, design/004 §4.4). Returns the first error of the rails / motor steps (an unmount error is only logged);
// every step runs.
esp_err_t kiban_power_prepare(void)
{
    kiban_audio_close();
    kiban_light_off();
    plus_light_force_low();   // also when the light's lock is not there (board init did not finish)
    const esp_err_t sd = kiban_sd_unmount();
    if (sd != ESP_OK) ESP_LOGW(TAG, "prepare: SD unmount %s", esp_err_to_name(sd));
    gpio_set_level(PLUS_PIN_XOE, 0);
    uint8_t out0;
    esp_err_t err = plus_pwr_force_off(&out0);
    esp_err_t e2 = kiban_ioexp_port_update(0, KIBAN_IOEXP_P0_MOTOR, 0);
    return err != ESP_OK ? err : e2;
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
    // The front light's PWM gives no output in light sleep (LEDC's default sleep mode, design/007): off before it,
    // the last setting back after it.
    plus_light_suspend();
    esp_err_t err = esp_light_sleep_start();
    plus_light_resume();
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
    // Never cut the battery while the panel rails may be up: a failed forced rails-off stops here.
    ESP_RETURN_ON_ERROR(kiban_power_prepare(), TAG, "power off refused: panel rails / motor not confirmed off");
    ESP_RETURN_ON_ERROR(kiban_ioexp_port_update(1, KIBAN_IOEXP_P1_PWR_PULSE, 0), TAG, "P13 low");
    ESP_RETURN_ON_ERROR(kiban_ioexp_port_config(1, KIBAN_IOEXP_P1_PWR_PULSE, 0), TAG, "P13 output");
    vTaskDelay(pdMS_TO_TICKS(100));   // a clean low before the first rising edge
    ESP_LOGW(TAG, "power off: pulsing P13 for up to %lu ms", (unsigned long)max_ms);
    const int64_t end = esp_timer_get_time() + (int64_t)max_ms * 1000;   // bounded by time, not by loop count
    unsigned fails = 0;
    while (esp_timer_get_time() < end) {
        fails += kiban_ioexp_port_update_as(IOEXP_OWNER_POWEROFF, 1, KIBAN_IOEXP_P1_PWR_PULSE,
                                            KIBAN_IOEXP_P1_PWR_PULSE) != ESP_OK;
        vTaskDelay(pdMS_TO_TICKS(100));
        fails += kiban_ioexp_port_update(1, KIBAN_IOEXP_P1_PWR_PULSE, 0) != ESP_OK;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    // Still powered: P13 must end low (its idle level). Retry the low write a few times.
    for (int i = 0; i < 5 && kiban_ioexp_port_update(1, KIBAN_IOEXP_P1_PWR_PULSE, 0) != ESP_OK; i++)
        vTaskDelay(pdMS_TO_TICKS(20));
    ESP_LOGW(TAG, "power off: still running after %lu ms (external power present?), %u failed writes",
             (unsigned long)max_ms, fails);
    return ESP_ERR_TIMEOUT;
}

// As on the E-Ink 4 (research/003 "USB attach on battery"): awake on battery, the USB-Serial/JTAG D+ pull-up keeps a
// plugged-in Mac from seeing the cable at all (no CC attach, no VBUS), so it is forced off while VBUS is absent and
// given back when VBUS comes. Reproduced on the Plus 2026-12-05 (booted on battery, USB plugged later: no device);
// the VBUS bit (CX25601N 0x1F bit 7) was checked on the Plus the same day: 0x00 plugged, set unplugged. Only while
// GPIO36 routes the port to USB-Serial/JTAG (always, until a USB drive mode exists).
esp_err_t kiban_power_usb_poll(bool *vbus)
{
    static int s_forced = -1;   // D+ pull-up forced off: 1 yes, 0 no, -1 not set yet (USJ default: on)
    bool in;
    ESP_RETURN_ON_ERROR(kiban_charger_vbus_present(&in), TAG, "vbus");
    if (vbus) *vbus = in;
    if (s_forced != !in) {
        if (in) {
            // conf0.dp_pullup is used with the override off as well: back to its reset value (1) first, or the host
            // sees no device [measured on the E-Ink 4]
            const usb_serial_jtag_pull_override_vals_t dflt = {.dp_pu = true};
            usb_serial_jtag_ll_phy_enable_pull_override(&dflt);
            usb_serial_jtag_ll_phy_disable_pull_override();
        } else {
            const usb_serial_jtag_pull_override_vals_t off = {0};
            usb_serial_jtag_ll_phy_enable_pull_override(&off);
        }
        s_forced = !in;
        ESP_LOGI(TAG, "VBUS %s: USB D+ pull-up %s", in ? "in" : "out", in ? "on" : "forced off");
    }
    return ESP_OK;
}
