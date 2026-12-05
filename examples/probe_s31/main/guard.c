// Key escapes and boot evidence for probe_s31 (design/005 §4.5). A background task watches the keys with raw reads
// (it never calls kiban_keys_*, which the console commands own):
//   - Once a second: kiban_power_usb_poll() (USB D+ pull-up off while there is no VBUS).
//   - TOP short press: alive ping. 1 buzz = no VBUS, 2 buzzes = VBUS (kiban_power_usb_poll).
//   - VOL- + TOP held 3 s: 2 long buzzes, boot partition = ota_0 (stock), restart. Needs no USB.
//   - POWER held 3 s, only after POWER was seen released since boot (the power-on press is not a shutdown):
//     3 short buzzes, then kiban_power_off(5000). With external power it returns: 1 long buzz.
// While a console command drives the panel or powers off (guard_busy), the task does nothing at all: no I2C on the
// panel's bus during a refresh, and no second power-off.
// Boot evidence: an RTC_NOINIT ring of the last 8 boots (reset reason, expander output / config before init, whether
// RTC memory still held the magic, i.e. survived since the previous boot). RTC memory is lost on a power cut; note
// that the stock app (ota_0) uses the same RTC area, so a stock boot in between erases the ring.
#include "guard.h"

#include <stdatomic.h>
#include <stdio.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/wdt_hal.h"
#include "kiban/board.h"
#include "kiban/haptic.h"
#include "kiban/ioexp.h"
#include "kiban/power.h"

#define TOP_GPIO 61
#define BIT_VOL_DOWN (1u << 9)    // P11
#define BIT_POWER (1u << 15)      // P17
#define HOLD_MS 3000
#define TAP_MAX_MS 1000
#define RING 8
#define MAGIC 0x504C5553u

static const char *TAG = "guard";

typedef struct {
    int16_t reason;
    uint16_t out, conf;
    uint8_t valid, magic_held;
} boot_t;

static RTC_NOINIT_ATTR struct {
    uint32_t magic;
    uint32_t boots;           // boots recorded since the ring was created
    uint32_t poweroffs;       // kiban_power_off() calls since the ring was created
    boot_t b[RING];
} s_rec;

void guard_record_boot(void)
{
    const kiban_board_boot_info_t bi = kiban_board_boot_info();
    const bool held = s_rec.magic == MAGIC;
    if (!held) {
        s_rec.magic = MAGIC;
        s_rec.boots = 0;
        s_rec.poweroffs = 0;
    }
    s_rec.b[s_rec.boots % RING] = (boot_t){.reason = (int16_t)bi.reset_reason, .out = bi.ioexp_output,
                                          .conf = bi.ioexp_config, .valid = bi.ioexp_valid, .magic_held = held};
    s_rec.boots++;
}

void guard_print(void)
{
    printf("boot ring: %lu boots, %lu power-off calls recorded since the ring was created (newest first)\n",
           (unsigned long)s_rec.boots, (unsigned long)s_rec.poweroffs);
    for (uint32_t k = 0; k < RING && k < s_rec.boots; k++) {
        const boot_t *b = &s_rec.b[(s_rec.boots - 1 - k) % RING];
        const bool por = b->valid && b->out == 0xffff && b->conf == 0xffff;
        printf("  boot -%lu: reset reason %d, expander before init %s0x%04x / 0x%04x%s, RTC memory %s\n",
               (unsigned long)k, b->reason, b->valid ? "" : "(not read) ", b->out, b->conf,
               por ? " = power-on default (the expander lost power)" : "",
               b->magic_held ? "kept from the previous boot" : "lost (power cut, or first boot of this image)");
    }
}

void guard_note_poweroff(void) { s_rec.poweroffs++; }

static atomic_int s_busy;
void guard_busy(bool on) { atomic_fetch_add(&s_busy, on ? 1 : -1); }

// Whole-chip reset by the RTC watchdog, digital and RTC domains, like esptool's --after watchdog-reset: the stock app
// misbehaved (garbled screen, no touch) after a software restart (esp_restart) from this app, and came up fine after
// a USB or watchdog reset. Does not return.
static void full_reset(void)
{
    wdt_hal_context_t w;
    wdt_hal_init(&w, WDT_RWDT, 0, false);
    const uint32_t ticks = 20000;   // RTC slow clock ticks: well under a second on any slow clock source
    wdt_hal_write_protect_disable(&w);
    wdt_hal_config_stage(&w, WDT_STAGE0, ticks, WDT_STAGE_ACTION_RESET_RTC);
    wdt_hal_enable(&w);
    wdt_hal_write_protect_enable(&w);
    for (;;) {}
}

static void buzz(int n, int ms)
{
    for (int i = 0; i < n; i++) {
        kiban_haptic_pulse((uint32_t)ms);
        vTaskDelay(pdMS_TO_TICKS(150));
    }
}

static void guard_task(void *arg)
{
    (void)arg;
    bool power_armed = false;         // POWER seen released since boot
    int64_t power_down_at = 0, combo_at = 0, top_at = 0, last_usb_poll = 0;
    bool top_was = false, combo_fired = false, top_spoiled = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(50));
        if (atomic_load(&s_busy)) { power_down_at = combo_at = 0; top_was = false; continue; }
        // Once a second: VBUS -> USB D+ pull-up (a cable plugged in after a battery boot must be seen by the host).
        if (esp_timer_get_time() - last_usb_poll >= 1000000) {
            last_usb_poll = esp_timer_get_time();
            kiban_power_usb_poll(NULL);
        }
        uint16_t in;
        if (kiban_ioexp_read16(KIBAN_IOEXP_REG_INPUT, &in) != ESP_OK) { vTaskDelay(pdMS_TO_TICKS(950)); continue; }
        const int64_t now = esp_timer_get_time();
        const bool power = !(in & BIT_POWER), vold = !(in & BIT_VOL_DOWN), top = gpio_get_level(TOP_GPIO) == 0;

        // POWER held 3 s -> power-off.
        if (!power) { power_armed = true; power_down_at = 0; }
        else if (power_armed) {
            if (!power_down_at) power_down_at = now;
            else if (now - power_down_at >= HOLD_MS * 1000LL) {
                ESP_LOGW(TAG, "POWER held: power off");
                buzz(3, 60);
                guard_busy(true);
                guard_note_poweroff();
                kiban_power_off(5000);
                guard_busy(false);
                buzz(1, 400);            // still powered (USB), or refused
                power_armed = false;     // wait for a release before the next one
                power_down_at = 0;
            }
        }

        // VOL- + TOP held 3 s -> stock.
        if (vold && top) {
            top_spoiled = true;
            if (!combo_at) combo_at = now;
            else if (!combo_fired && now - combo_at >= HOLD_MS * 1000LL) {
                combo_fired = true;
                const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
                esp_err_t err = p ? esp_ota_set_boot_partition(p) : ESP_ERR_NOT_FOUND;
                if (err != ESP_OK) {
                    ESP_LOGE(TAG, "VOL- + TOP held: boot partition ota_0 failed: %s", esp_err_to_name(err));
                    buzz(5, 60);     // failure: five short
                    continue;
                }
                ESP_LOGW(TAG, "VOL- + TOP held: boot partition ota_0; restart once TOP is released");
                buzz(2, 400);
                // GPIO61 is the BOOT strap: a reset while TOP is held would enter ROM download mode.
                while (gpio_get_level(TOP_GPIO) == 0) vTaskDelay(pdMS_TO_TICKS(20));
                vTaskDelay(pdMS_TO_TICKS(100));
                full_reset();
            }
        } else {
            combo_at = 0;
            combo_fired = false;
        }

        // TOP tap (pressed and released within 1 s, VOL- not involved) -> alive / VBUS ping.
        if (top && !top_was) { top_at = now; top_spoiled = vold; }
        if (!top && top_was && !top_spoiled && now - top_at < TAP_MAX_MS * 1000LL) {
            bool vbus = false;
            esp_err_t err = kiban_power_usb_poll(&vbus);
            ESP_LOGI(TAG, "TOP tap: vbus %s (%s)", vbus ? "yes" : "no", esp_err_to_name(err));
            buzz(err == ESP_OK && vbus ? 2 : 1, 80);
        }
        top_was = top;
    }
}

void guard_start(void)
{
    // The top key has no board pull-up [measured]; set it here too, in case board init stopped before its step.
    const gpio_config_t top = {.pin_bit_mask = 1ULL << TOP_GPIO, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    gpio_config(&top);
    xTaskCreate(guard_task, "guard", 4096, NULL, 5, NULL);
}
