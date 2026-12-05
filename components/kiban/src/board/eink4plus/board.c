// E-Ink 4 Plus (ESP32-S31) bring-up, design/005 §4.1. Writes only: the panel bus GPIOs (safe levels), GPIO36 (USB
// routing, high), and TCA9555 port 0 bits P00..P03 (panel power off, motor off) and P05 (camera / screen rail: on if
// off, never off). Port 1 (P12 shared reset, P13 power-off pulses, P14 shared rail), P04 and the charger are not
// written.
#include "kiban/board.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_cpu.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ioexp_port.h"
#include "kiban/ioexp.h"
#include "pins.h"
#include "plus_pins.h"
#include "plus_power.h"
#include "riscv/csr.h"

static const char *TAG = "kiban.board";
static i2c_master_bus_handle_t s_bus;
static uint32_t s_i2c_hz = KIBAN_BOARD_I2C_HZ_DEFAULT;
static kiban_board_boot_info_t s_boot;

i2c_master_bus_handle_t kiban_board_i2c(void) { return s_bus; }
uint32_t kiban_board_i2c_hz(void) { return s_i2c_hz; }
bool kiban_board_charger_ok(void) { return false; }   // read only on this board (design/005 §4.3)
kiban_board_boot_info_t kiban_board_boot_info(void) { return s_boot; }
const char *kiban_board_name(void) { return "eink4plus"; }
float kiban_board_battery_mah(void) { return KIBAN_BOARD_BATTERY_MAH; }

esp_err_t kiban_board_usb_on_esp(bool *on_esp)
{
    ESP_RETURN_ON_FALSE(on_esp, ESP_ERR_INVALID_ARG, TAG, "arg");
    *on_esp = gpio_get_level(KIBAN_PIN_USB_SW) != 0;   // GPIO36 is configured input+output, so it reads back
    return ESP_OK;
}

esp_err_t kiban_board_rail_set(kiban_rail_t rail, bool on)
{
    (void)rail;
    (void)on;
    return ESP_ERR_NOT_SUPPORTED;   // the Plus rails are shared (design/005 §4.2)
}

// Core 0 must run flash code cached. Under our bootloader PMA entry 7 is IDF's "TOR up to the end of flash, RX"; the
// stock bootloader leaves it a locked NAPOT window over PSRAM, which makes core 0 run flash code ~200x slower and
// miss the panel's phase period (research/005). Only reported: our bootloader is a prerequisite (design/005 §4.4).
static void check_core0_pma(void)
{
    if (esp_cpu_get_core_id() != 0) {
        ESP_LOGW(TAG, "core 0 PMA check skipped (board init runs on core %d)", esp_cpu_get_core_id());
        return;
    }
    uint32_t cfg7;
    __asm__ volatile("csrr %0, 0xBC7" : "=r"(cfg7));
    if ((cfg7 & 0xC0000000u) != PMA_TOR)
        ESP_LOGE(TAG, "core 0 PMA entry 7 = %08lx, not the IDF flash window: stock bootloader? core 0 runs flash "
                      "code uncached and the panel will miss its timing", (unsigned long)cfg7);
}

esp_err_t kiban_board_init(const kiban_board_cfg_t *cfg)
{
    const kiban_board_cfg_t def = KIBAN_BOARD_CFG_DEFAULT();
    if (!cfg) cfg = &def;

    // 1. Panel bus pins safe first: XOE low, then every bus pin a low output (a reset during a refresh can leave
    //    the TPS65185 powered, since the expander keeps its outputs across resets).
    plus_pins_init_safe();

    // 2. USB-C on USB-Serial/JTAG: GPIO36 high, level before direction.
    ESP_RETURN_ON_ERROR(gpio_set_level(KIBAN_PIN_USB_SW, 1), TAG, "usb sw level");
    ESP_RETURN_ON_ERROR(gpio_set_direction(KIBAN_PIN_USB_SW, GPIO_MODE_INPUT_OUTPUT), TAG, "usb sw dir");

    // 3. I2C master on SDA0 / SCL1 (board pull-ups, as the validated panel spike).
    if (!s_bus) {
        const i2c_master_bus_config_t bus_cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = KIBAN_PIN_I2C_SDA,
            .scl_io_num = KIBAN_PIN_I2C_SCL,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
        };
        s_i2c_hz = cfg->i2c_hz ? cfg->i2c_hz : KIBAN_BOARD_I2C_HZ_DEFAULT;
        ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &s_bus), TAG, "i2c bus");
    }

    // 4. Expander, then its state before any write (boot info).
    ESP_RETURN_ON_ERROR(kiban_ioexp_init(s_bus, cfg->expander_wait_ms), TAG, "expander");
    uint16_t latch, conf;
    ESP_RETURN_ON_ERROR(kiban_ioexp_read16(KIBAN_IOEXP_REG_OUTPUT, &latch), TAG, "latch");
    ESP_RETURN_ON_ERROR(kiban_ioexp_read16(KIBAN_IOEXP_REG_CONFIG, &conf), TAG, "config");
    ESP_LOGI(TAG, "expander before init: output=0x%04x config=0x%04x", latch, conf);
    s_boot = (kiban_board_boot_info_t){.reset_reason = (int)esp_reset_reason(), .ioexp_output = latch,
                                       .ioexp_config = conf, .ioexp_valid = true};

    // 5. Port 0 only, one byte at a time, output level before direction. Rails forced off (PWRUP and VCOM_CTRL
    //    low, then WAKEUP low; plus_pwr_init also registers the esp_restart() handler that does the same).
    ESP_RETURN_ON_ERROR(plus_pwr_init(s_bus), TAG, "panel power init");
    uint8_t out0 = 0xFF;
    esp_err_t err = plus_pwr_force_off(&out0);
    if (err != ESP_OK) ESP_LOGE(TAG, "panel rails off: %s (out0 0x%02x)", esp_err_to_name(err), out0);
    ESP_RETURN_ON_ERROR(kiban_ioexp_port_update(0, KIBAN_IOEXP_P0_MOTOR, 0), TAG, "motor off");
    const uint8_t out_lo = (uint8_t)latch, conf_lo = (uint8_t)conf;
    const bool cam_scr_on = !(conf_lo & KIBAN_IOEXP_P0_CAM_SCR) && (out_lo & KIBAN_IOEXP_P0_CAM_SCR);
    if (!cam_scr_on)
        ESP_RETURN_ON_ERROR(kiban_ioexp_port_update(0, KIBAN_IOEXP_P0_CAM_SCR, KIBAN_IOEXP_P0_CAM_SCR), TAG, "P05 level");
    // P00..P03 and P05 outputs (a cold boot leaves every expander pin an input); P04, P06, P07 keep their direction.
    const uint8_t dir_mask = PLUS_TCA_CTRL_MASK | KIBAN_IOEXP_P0_MOTOR | KIBAN_IOEXP_P0_CAM_SCR;
    if (conf_lo & dir_mask)
        ESP_RETURN_ON_ERROR(kiban_ioexp_port_config(0, dir_mask, 0), TAG, "port 0 directions");
    if (!cam_scr_on) {
        ESP_LOGW(TAG, "camera / screen rail (P05) was off: turned on, %d ms settle", KIBAN_RAIL_SETTLE_MS);
        vTaskDelay(pdMS_TO_TICKS(KIBAN_RAIL_SETTLE_MS));
    }

    // 6. Expander INT: open drain from the TCA9555, keep a pull-up.
    const gpio_config_t intr = {.pin_bit_mask = 1ULL << KIBAN_PIN_IOEXP_INT, .mode = GPIO_MODE_INPUT,
                                .pull_up_en = GPIO_PULLUP_ENABLE};
    ESP_RETURN_ON_ERROR(gpio_config(&intr), TAG, "ioexp int");

    // 7. Top key: no board pull-up [measured].
    const gpio_config_t top = {.pin_bit_mask = 1ULL << KIBAN_PIN_TOP_KEY, .mode = GPIO_MODE_INPUT,
                               .pull_up_en = GPIO_PULLUP_ENABLE};
    ESP_RETURN_ON_ERROR(gpio_config(&top), TAG, "top key");

    // 8. Core 0 runs flash code cached?
    check_core0_pma();

    // 9. Charger: read only on this board until the cell's rated charge voltage is known.
    ESP_LOGI(TAG, "charger left as found (read only on the Plus, design/005 §4.3)");

    ESP_LOGI(TAG, "board up (%s)", kiban_board_name());
    return ESP_OK;
}
