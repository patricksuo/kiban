// kiban probe for the Metalio E-Ink 4 Plus (ESP32-S31): first look at the board from a serial console.
// Read-only on every chip except the motor bit (TCA9555 P03, guide command): no other TCA9555 writes, no charger writes, no panel power (TPS65185),
// no shared-rail or shared-reset changes, no power-off pulses, no NVS. The only bus writes are I2C register
// pointers for reads. Pins and addresses: vendor config.h (github.com/CloudZao/Metalio-E-INK4-Plus, MIT).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_console.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define PIN_SDA        0
#define PIN_SCL        1
#define PIN_IOEXP_INT  2
#define PIN_TOUCH_INT  5
#define PIN_BOOT_KEY   61

#define ADDR_TOUCH   0x38
#define ADDR_IMU     0x19
#define ADDR_IOEXP   0x20
#define ADDR_RTC     0x51
#define ADDR_GAUGE   0x55
#define ADDR_TPS     0x68
#define ADDR_CHARGER 0x6B

static const char *TAG = "probe_s31";
static i2c_master_bus_handle_t s_bus;

static const struct { uint8_t addr; const char *name; } KNOWN[] = {
    {0x18, "SC7A20H accel (alt)"}, {0x19, "SC7A20H accel"}, {0x20, "TCA9555 expander"}, {0x38, "FT6336U touch"},
    {0x3C, "GC2145 camera"}, {0x51, "PCF8563 RTC"}, {0x55, "BQ27220 gauge"}, {0x68, "TPS65185 panel PMIC"},
    {0x6B, "CX25601N charger"},
};

static const char *known_name(uint8_t a)
{
    for (size_t i = 0; i < sizeof KNOWN / sizeof KNOWN[0]; i++)
        if (KNOWN[i].addr == a) return KNOWN[i].name;
    return "unknown";
}

// One-shot device handle per transfer: the probe is slow-path only.
static esp_err_t rd(uint8_t addr, uint8_t reg, uint8_t *buf, size_t n)
{
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = 100000};
    i2c_master_dev_handle_t dev;
    esp_err_t err = i2c_master_bus_add_device(s_bus, &dc, &dev);
    if (err != ESP_OK) return err;
    err = i2c_master_transmit_receive(dev, &reg, 1, buf, n, 50);
    i2c_master_bus_rm_device(dev);
    return err;
}

static int cmd_info(int argc, char **argv)
{
    (void)argc; (void)argv;
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t flash = 0;
    esp_flash_get_size(NULL, &flash);
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *run = esp_ota_get_running_partition();
    printf("chip: model %d rev v%d.%d, %d cores, features 0x%08lx\n", (int)chip.model, chip.revision / 100,
           chip.revision % 100, chip.cores, (unsigned long)chip.features);
    printf("flash: %lu bytes\n", (unsigned long)flash);
    printf("psram: %u bytes (%s)\n", (unsigned)esp_psram_get_size(), esp_psram_is_initialized() ? "ok" : "not initialised");
    printf("internal free %u (largest %u), dma free %u, psram free %u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    printf("app: %s %s, idf %s\n", app->project_name, app->version, app->idf_ver);
    printf("running partition: %s @ 0x%lx\n", run ? run->label : "?", run ? (unsigned long)run->address : 0UL);
    printf("reset reason: %d\n", (int)esp_reset_reason());
    return 0;
}

static int cmd_scan(int argc, char **argv)
{
    (void)argc; (void)argv;
    int found = 0;
    for (uint8_t a = 0x08; a < 0x78; a++) {
        if (i2c_master_probe(s_bus, a, 20) == ESP_OK) {
            printf("  0x%02x  %s\n", a, known_name(a));
            found++;
        }
    }
    printf("%d device(s). TPS65185 answers only while its WAKEUP (TCA P02) is high.\n", found);
    return 0;
}

static void print_bits(const char *label, uint16_t v)
{
    printf("%-9s 0x%04x  P1:", label, v);
    for (int i = 15; i >= 8; i--) printf("%d", (v >> i) & 1);
    printf(" P0:");
    for (int i = 7; i >= 0; i--) printf("%d", (v >> i) & 1);
    printf("\n");
}

static int cmd_tca(int argc, char **argv)
{
    (void)argc; (void)argv;
    static const char *names[] = {"input", "output", "polarity", "config"};
    for (int i = 0; i < 4; i++) {
        uint8_t b[2];
        esp_err_t err = rd(ADDR_IOEXP, (uint8_t)(i * 2), b, 2);
        if (err != ESP_OK) { printf("%s: %s\n", names[i], esp_err_to_name(err)); continue; }
        print_bits(names[i], (uint16_t)(b[0] | b[1] << 8));
    }
    printf("config 1 = input. P00 VCOM_CTRL, P01 TPS PWRUP, P02 TPS WAKEUP, P03 motor, P04 amp, P05 cam/screen rail,\n"
           "P07 TPS PWR_GOOD, P10 vol+, P11 vol-, P12 touch/4G reset, P13 power-off pulse, P14 4G/BT/amp rail,\n"
           "P16 RTC INT, P17 power key.\n");
    return 0;
}

// rd <addr> <reg> [count]: hex dump of consecutive 8-bit registers.
static int cmd_rd(int argc, char **argv)
{
    if (argc < 3) { printf("usage: rd <addr> <reg> [count<=64]\n"); return 1; }
    uint8_t addr = (uint8_t)strtol(argv[1], NULL, 0), reg = (uint8_t)strtol(argv[2], NULL, 0);
    int n = argc > 3 ? atoi(argv[3]) : 1;
    if (n < 1 || n > 64) n = 1;
    uint8_t b[64];
    esp_err_t err = rd(addr, reg, b, (size_t)n);
    if (err != ESP_OK) { printf("0x%02x: %s\n", addr, esp_err_to_name(err)); return 1; }
    for (int i = 0; i < n; i++) printf("%s%02x:%02x", i % 8 ? " " : (i ? "\n" : ""), reg + i, b[i]);
    printf("\n");
    return 0;
}

static int cmd_gauge(int argc, char **argv)
{
    (void)argc; (void)argv;
    static const struct { uint8_t cmd; const char *name; bool sign; } R[] = {
        {0x06, "temperature 0.1K", false}, {0x08, "voltage mV", false}, {0x0A, "battery status", false},
        {0x0C, "current mA", true}, {0x10, "remaining mAh", false}, {0x12, "full charge mAh", false},
        {0x14, "average current mA", true}, {0x2C, "state of charge %", false}, {0x3C, "design capacity mAh", false},
    };
    for (size_t i = 0; i < sizeof R / sizeof R[0]; i++) {
        uint8_t b[2];
        esp_err_t err = rd(ADDR_GAUGE, R[i].cmd, b, 2);
        if (err != ESP_OK) { printf("%-20s %s\n", R[i].name, esp_err_to_name(err)); continue; }
        uint16_t v = (uint16_t)(b[0] | b[1] << 8);
        if (R[i].sign) printf("%-20s %d\n", R[i].name, (int16_t)v);
        else printf("%-20s %u (0x%04x)\n", R[i].name, v, v);
    }
    return 0;
}

// keys <seconds>: prints every change of the TCA9555 inputs, BOOT (GPIO61) and the two interrupt lines.
static int cmd_keys(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 10;
    if (secs < 1 || secs > 120) secs = 10;
    uint32_t last = 0xffffffff;
    int64_t end = esp_timer_get_time() + (int64_t)secs * 1000000;
    printf("watching for %d s: press keys now\n", secs);
    while (esp_timer_get_time() < end) {
        uint8_t b[2] = {0xff, 0xff};
        if (rd(ADDR_IOEXP, 0, b, 2) != ESP_OK) b[0] = b[1] = 0xee;
        uint32_t now = (uint32_t)(b[0] | b[1] << 8) | (uint32_t)gpio_get_level(PIN_BOOT_KEY) << 16 |
                       (uint32_t)gpio_get_level(PIN_IOEXP_INT) << 17 | (uint32_t)gpio_get_level(PIN_TOUCH_INT) << 18;
        if (now != last) {
            printf("%7lld ms  tca 0x%04lx  boot61=%lu ioexp_int=%lu touch_int=%lu\n",
                   (long long)(esp_timer_get_time() / 1000), (unsigned long)(now & 0xffff),
                   (unsigned long)((now >> 16) & 1), (unsigned long)((now >> 17) & 1), (unsigned long)((now >> 18) & 1));
            last = now;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return 0;
}

// touch <seconds>: FT6336U identity, then points while the screen (or a bezel key) is touched.
static int cmd_touch(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 10;
    if (secs < 1 || secs > 120) secs = 10;
    uint8_t id[6];
    if (rd(ADDR_TOUCH, 0xA1, id, 6) == ESP_OK)
        printf("lib ver %02x%02x, chip id 0x%02x, ctpm fw?, fw ver 0x%02x, vendor 0x%02x\n", id[0], id[1], id[2],
               id[5], id[3]);
    else
        printf("touch did not answer (it may sleep until touched)\n");
    uint8_t ex[4];
    if (rd(ADDR_TOUCH, 0xA6, ex, 3) == ESP_OK) printf("0xA6 fw 0x%02x, 0xA7 0x%02x, 0xA8 vendor 0x%02x\n", ex[0], ex[1], ex[2]);
    int64_t end = esp_timer_get_time() + (int64_t)secs * 1000000;
    int lx = -1, ly = -1, ln = -1;
    printf("touch for %d s\n", secs);
    while (esp_timer_get_time() < end) {
        uint8_t p[5];
        if (rd(ADDR_TOUCH, 0x02, p, 5) == ESP_OK) {
            int n = p[0] & 0x0f, x = (p[1] & 0x0f) << 8 | p[2], y = (p[3] & 0x0f) << 8 | p[4];
            if (n != ln || (n && (x != lx || y != ly))) {
                if (n) printf("%7lld ms  n=%d  x=%d y=%d  event=%d\n", (long long)(esp_timer_get_time() / 1000), n, x, y, p[1] >> 6);
                else printf("%7lld ms  released\n", (long long)(esp_timer_get_time() / 1000));
                lx = x; ly = y; ln = n;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return 0;
}

// Motor on TCA9555 P03 (high = on). The only expander write in the probe: P03 is already an output with the
// stock settings, and only its output-latch bit changes.
static void buzz(int ms)
{
    uint8_t b[2];
    if (rd(ADDR_IOEXP, 2, b, 2) != ESP_OK) return;
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = ADDR_IOEXP, .scl_speed_hz = 100000};
    i2c_master_dev_handle_t dev;
    if (i2c_master_bus_add_device(s_bus, &dc, &dev) != ESP_OK) return;
    uint8_t on[2] = {2, (uint8_t)(b[0] | 0x08)}, off[2] = {2, (uint8_t)(b[0] & ~0x08)};
    i2c_master_transmit(dev, on, 2, 50);
    vTaskDelay(pdMS_TO_TICKS(ms));
    i2c_master_transmit(dev, off, 2, 50);
    i2c_master_bus_rm_device(dev);
}

static bool boot_pressed(void) { return gpio_get_level(PIN_BOOT_KEY) == 0; }

// First point of the next touch; waits without a time limit, returns after release.
static void wait_touch(int *x, int *y)
{
    uint8_t p[5];
    for (;;) {
        if (rd(ADDR_TOUCH, 0x02, p, 5) == ESP_OK && (p[0] & 0x0f)) break;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    *x = (p[1] & 0x0f) << 8 | p[2];
    *y = (p[3] & 0x0f) << 8 | p[4];
    for (;;) {
        if (rd(ADDR_TOUCH, 0x02, p, 5) == ESP_OK && !(p[0] & 0x0f)) break;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

// guide: steps in order, each waits for the user with no time limit; one short buzz = recorded.
static int cmd_guide(int argc, char **argv)
{
    (void)argc; (void)argv;
    static const char *touch_steps[] = {"screen top-left corner", "screen bottom-right corner", "bezel key left",
                                        "bezel key middle", "bezel key right"};
    printf("step 1: top key\n");
    while (!boot_pressed()) vTaskDelay(pdMS_TO_TICKS(10));
    int64_t t = esp_timer_get_time();
    while (boot_pressed()) vTaskDelay(pdMS_TO_TICKS(10));
    printf("  top key: GPIO61 low while pressed (%lld ms)\n", (long long)((esp_timer_get_time() - t) / 1000));
    buzz(60);
    for (int i = 0; i < 5; i++) {
        printf("step %d: %s\n", i + 2, touch_steps[i]);
        int x, y;
        wait_touch(&x, &y);
        printf("  %s: x=%d y=%d\n", touch_steps[i], x, y);
        buzz(60);
    }
    printf("guide done\n");
    return 0;
}

static int cmd_reboot(int argc, char **argv)
{
    (void)argc; (void)argv;
    esp_restart();
    return 0;
}

void app_main(void)
{
    // If the stock bootloader has rollback enabled and this image is pending, confirm it.
    esp_ota_mark_app_valid_cancel_rollback();

    // Inputs only. BOOT (a strapping pin, pressed = low) has no board pull-up: without the internal one it
    // read 0 whether pressed or not (measured).
    gpio_config_t in = {.pin_bit_mask = 1ULL << PIN_IOEXP_INT | 1ULL << PIN_TOUCH_INT, .mode = GPIO_MODE_INPUT};
    gpio_config(&in);
    gpio_config_t boot = {.pin_bit_mask = 1ULL << PIN_BOOT_KEY, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    gpio_config(&boot);

    i2c_master_bus_config_t bc = {.i2c_port = 0, .sda_io_num = PIN_SDA, .scl_io_num = PIN_SCL,
                                  .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7};
    esp_err_t err = i2c_new_master_bus(&bc, &s_bus);
    if (err != ESP_OK) ESP_LOGE(TAG, "i2c bus: %s", esp_err_to_name(err));

    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = "plus> ";
    rc.task_stack_size = 8192;
    esp_console_dev_usb_serial_jtag_config_t hw = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&hw, &rc, &repl));
    esp_console_register_help_command();
    const esp_console_cmd_t cmds[] = {
        {.command = "info", .help = "chip, memory, app, partition", .func = cmd_info},
        {.command = "scan", .help = "I2C scan", .func = cmd_scan},
        {.command = "tca", .help = "TCA9555 registers (read only)", .func = cmd_tca},
        {.command = "rd", .help = "rd <addr> <reg> [count]: read I2C registers", .func = cmd_rd},
        {.command = "gauge", .help = "BQ27220 standard commands", .func = cmd_gauge},
        {.command = "keys", .help = "keys [s]: print key / interrupt line changes", .func = cmd_keys},
        {.command = "touch", .help = "touch [s]: FT6336U id and points", .func = cmd_touch},
        {.command = "guide", .help = "top key, then five touches, in order, no time limit; buzz = recorded", .func = cmd_guide},
        {.command = "reboot", .help = "software reset", .func = cmd_reboot},
    };
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++) ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
