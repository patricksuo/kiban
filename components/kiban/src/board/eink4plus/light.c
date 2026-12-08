// E-Ink 4 Plus front light (kiban/light.h, design/007): LEDC low-speed timer 0 at 20 kHz, 10-bit, LEDC_AUTO_CLK,
// channel 0 on the cool pin and channel 1 on the warm pin, not inverted — the vendor's setup [source]
// frontlight.cc:20-25, 257-277, frontlight.h:45. Our code; the facts only are the vendor's.
#include "kiban/light.h"

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "light_duty.h"
#include "pins.h"
#include "plus_light.h"

static const char *TAG = "kiban.light";

#define LIGHT_MODE LEDC_LOW_SPEED_MODE
#define LIGHT_TIMER LEDC_TIMER_0
#define LIGHT_CH_COOL LEDC_CHANNEL_0
#define LIGHT_CH_WARM LEDC_CHANNEL_1
#define LIGHT_FREQ_HZ 20000

static SemaphoreHandle_t s_lock;    // made by plus_light_init(): kiban_light_set() needs board init first
static bool s_ledc;                 // LEDC timer and channels configured
static bool s_running;              // PWM on (timer running, outputs enabled)
static uint8_t s_bright, s_warm = 50;
static uint8_t s_saved;             // the brightness plus_light_suspend() turned off (0: none)

bool kiban_light_present(void) { return true; }

static void pins_low(void)
{
    gpio_set_level(KIBAN_PIN_LIGHT_COOL, 0);
    gpio_set_level(KIBAN_PIN_LIGHT_WARM, 0);
}

void plus_light_force_low(void)
{
    if (s_ledc) {   // the pins belong to LEDC: stop both at idle level 0, the timer paused
        ledc_stop(LIGHT_MODE, LIGHT_CH_COOL, 0);
        ledc_stop(LIGHT_MODE, LIGHT_CH_WARM, 0);
        ledc_timer_pause(LIGHT_MODE, LIGHT_TIMER);
        s_running = false;
    } else {
        pins_low();
    }
}

static void shutdown_handler(void) { plus_light_force_low(); }

esp_err_t plus_light_init(void)
{
    // Level before direction, as the rest of board init: both pins low outputs (after a reset they float).
    pins_low();
    const gpio_config_t io = {.pin_bit_mask = (1ULL << KIBAN_PIN_LIGHT_COOL) | (1ULL << KIBAN_PIN_LIGHT_WARM),
                              .mode = GPIO_MODE_OUTPUT};
    ESP_RETURN_ON_ERROR(gpio_config(&io), TAG, "pins");
    pins_low();
    if (!s_lock) {
        static StaticSemaphore_t buf;
        s_lock = xSemaphoreCreateMutexStatic(&buf);
        ESP_RETURN_ON_ERROR(esp_register_shutdown_handler(shutdown_handler), TAG, "restart handler");
    }
    return ESP_OK;
}

static esp_err_t ledc_setup(void)
{
    const ledc_timer_config_t t = {.speed_mode = LIGHT_MODE, .duty_resolution = KIBAN_LIGHT_DUTY_BITS,
                                   .timer_num = LIGHT_TIMER, .freq_hz = LIGHT_FREQ_HZ, .clk_cfg = LEDC_AUTO_CLK};
    ESP_RETURN_ON_ERROR(ledc_timer_config(&t), TAG, "timer");
    ledc_channel_config_t ch = {.gpio_num = KIBAN_PIN_LIGHT_COOL, .speed_mode = LIGHT_MODE, .channel = LIGHT_CH_COOL,
                                .intr_type = LEDC_INTR_DISABLE, .timer_sel = LIGHT_TIMER, .duty = 0};
    ESP_RETURN_ON_ERROR(ledc_channel_config(&ch), TAG, "cool channel");
    ch.gpio_num = KIBAN_PIN_LIGHT_WARM;
    ch.channel = LIGHT_CH_WARM;
    ESP_RETURN_ON_ERROR(ledc_channel_config(&ch), TAG, "warm channel");
    s_ledc = true;
    s_running = true;
    return ESP_OK;
}

// under the lock
static esp_err_t apply(uint8_t b, uint8_t w)
{
    if (b == 0) {
        plus_light_force_low();
        return ESP_OK;
    }
    if (!s_ledc) ESP_RETURN_ON_ERROR(ledc_setup(), TAG, "ledc");
    if (!s_running) {
        ESP_RETURN_ON_ERROR(ledc_timer_resume(LIGHT_MODE, LIGHT_TIMER), TAG, "resume");
        s_running = true;
    }
    uint32_t cool, warm;
    kiban_light_duties(b, w, &cool, &warm);
    ESP_RETURN_ON_ERROR(ledc_set_duty(LIGHT_MODE, LIGHT_CH_COOL, cool), TAG, "cool duty");
    ESP_RETURN_ON_ERROR(ledc_update_duty(LIGHT_MODE, LIGHT_CH_COOL), TAG, "cool update");
    ESP_RETURN_ON_ERROR(ledc_set_duty(LIGHT_MODE, LIGHT_CH_WARM, warm), TAG, "warm duty");
    ESP_RETURN_ON_ERROR(ledc_update_duty(LIGHT_MODE, LIGHT_CH_WARM), TAG, "warm update");
    return ESP_OK;
}

esp_err_t kiban_light_set(uint8_t brightness, uint8_t warmth)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    const uint8_t b = brightness > 100 ? 100 : brightness, w = warmth > 100 ? 100 : warmth;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const esp_err_t err = apply(b, w);
    if (err == ESP_OK) {
        s_bright = b;
        s_warm = w;
    } else {
        plus_light_force_low();   // a half-applied setting: off rather than unknown
        s_bright = 0;
    }
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t kiban_light_get(uint8_t *brightness, uint8_t *warmth)
{
    if (brightness) *brightness = s_bright;
    if (warmth) *warmth = s_warm;
    return ESP_OK;
}

esp_err_t kiban_light_off(void) { return kiban_light_set(0, s_warm); }

void plus_light_suspend(void)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_saved = s_bright;
    plus_light_force_low();
    xSemaphoreGive(s_lock);
}

void plus_light_resume(void)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_saved && s_bright == s_saved && apply(s_saved, s_warm) != ESP_OK) {
        plus_light_force_low();
        s_bright = 0;
    }
    s_saved = 0;
    xSemaphoreGive(s_lock);
}
