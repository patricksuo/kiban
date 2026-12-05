// kiban probe for the Metalio E-Ink 4 Plus (ESP32-S31): the board from a serial console, through kiban's public API
// where kiban has one (board, keys, touch, haptic, power) and raw I2C reads elsewhere.
// Writes: kiban_board_init() only (design/005 §4.1: panel bus pins safe, GPIO36 high, TCA9555 port 0 P00..P03 low
// and P05 on if off), and the motor bit (TCA P03) through kiban_haptic_pulse(). Port 1: only P13, by the `poweroff` command (kiban_power_off). No charger
// writes, no power-off pulses, no NVS; the panel is driven only by the `panel` command (kiban/panel.h). Raw reads use one-shot device handles; the expander is
// read through kiban (its only owner).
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
#include "esp_attr.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kiban/board.h"
#include "kiban/haptic.h"
#include "kiban/ioexp.h"
#include "kiban/keys.h"
#include "kiban/power.h"
#include "kiban/touch.h"
#include "panel_test.h"

#define PIN_IOEXP_INT  2
#define PIN_TOUCH_INT  5
#define PIN_BOOT_KEY   61

#define ADDR_GAUGE   0x55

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

// One-shot device handle per transfer: the probe is slow-path only. Reads only.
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

// Power-cut evidence (design/005 §4.5): RTC memory keeps this across resets but not across a power cut. A boot that
// finds no magic followed a power cut (or the first flash); it records the expander state seen before init, which
// is the TCA9555 power-on default (output 0xffff, config 0xffff) only if the expander lost power too.
#define BOOTREC_MAGIC 0x504C5553u
static RTC_NOINIT_ATTR struct {
    uint32_t magic, boots;
    int first_reason;
    uint16_t first_out, first_conf;
} s_bootrec;

static void bootrec_update(void)
{
    const kiban_board_boot_info_t b = kiban_board_boot_info();
    if (s_bootrec.magic != BOOTREC_MAGIC) {
        s_bootrec.magic = BOOTREC_MAGIC;
        s_bootrec.boots = 0;
        s_bootrec.first_reason = b.reset_reason;
        s_bootrec.first_out = b.ioexp_output;
        s_bootrec.first_conf = b.ioexp_config;
    }
    s_bootrec.boots++;
}

static void bootrec_print(void)
{
    printf("boots since the last power cut: %lu; that first boot: reset reason %d, expander before init output 0x%04x"
           " config 0x%04x%s\n", (unsigned long)s_bootrec.boots, s_bootrec.first_reason, s_bootrec.first_out,
           s_bootrec.first_conf,
           s_bootrec.first_out == 0xffff && s_bootrec.first_conf == 0xffff ? " (expander power-on default: it lost power)"
                                                                           : "");
}

static int cmd_board(int argc, char **argv)
{
    (void)argc; (void)argv;
    const kiban_board_boot_info_t b = kiban_board_boot_info();
    bool usb = false, vbus = false;
    const esp_err_t ue = kiban_board_usb_on_esp(&usb), ve = kiban_power_usb_poll(&vbus);
    printf("board %s, i2c %lu Hz, battery %.0f mAh, charger policy %s\n", kiban_board_name(),
           (unsigned long)kiban_board_i2c_hz(), (double)kiban_board_battery_mah(),
           kiban_board_charger_ok() ? "applied" : "not applied (read only)");
    printf("expander before init: output 0x%04x config 0x%04x (%s), reset reason %d\n", b.ioexp_output, b.ioexp_config,
           b.ioexp_valid ? "valid" : "not read", b.reset_reason);
    printf("usb on esp: %s (%s), vbus: %s (%s)\n", usb ? "yes" : "no", esp_err_to_name(ue), vbus ? "yes" : "no",
           esp_err_to_name(ve));
    bootrec_print();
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
        uint16_t v;
        esp_err_t err = kiban_ioexp_read16((uint8_t)(i * 2), &v);
        if (err != ESP_OK) { printf("%s: %s\n", names[i], esp_err_to_name(err)); continue; }
        print_bits(names[i], v);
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

// lines <seconds>: prints every change of the TCA9555 inputs, BOOT (GPIO61) and the two interrupt lines.
static int cmd_lines(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 10;
    if (secs < 1 || secs > 120) secs = 10;
    uint32_t last = 0xffffffff;
    int64_t end = esp_timer_get_time() + (int64_t)secs * 1000000;
    printf("watching for %d s: press keys now\n", secs);
    while (esp_timer_get_time() < end) {
        uint16_t in = 0xeeee;
        kiban_ioexp_read16(KIBAN_IOEXP_REG_INPUT, &in);
        uint32_t now = (uint32_t)in | (uint32_t)gpio_get_level(PIN_BOOT_KEY) << 16 |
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

// keys <seconds>: kiban_keys_poll() events (all seven keys, cover keys through touch).
static int cmd_keys(int argc, char **argv)
{
    static const char *KEY[] = {"POWER", "AI(top)", "VOL+", "VOL-", "COVER_LEFT", "COVER_MIDDLE", "COVER_RIGHT"};
    static const char *ACT[] = {"press", "long", "release"};
    int secs = argc > 1 ? atoi(argv[1]) : 10;
    if (secs < 1 || secs > 120) secs = 10;
    static bool init;
    if (!init) {
        esp_err_t err = kiban_keys_init(NULL);
        if (err != ESP_OK) { printf("keys init: %s\n", esp_err_to_name(err)); return 1; }
        init = true;
    }
    printf("key events for %d s\n", secs);
    const int64_t end = esp_timer_get_time() + (int64_t)secs * 1000000;
    while (esp_timer_get_time() < end) {
        kiban_key_event_t ev[8];
        const size_t n = kiban_keys_poll(esp_timer_get_time(), ev, 8);
        for (size_t i = 0; i < n; i++)
            printf("%7lld ms  %-12s %s%s\n", (long long)(ev[i].t_us / 1000), KEY[ev[i].key], ACT[ev[i].action],
                   ev[i].after_long ? " (after long)" : "");
        vTaskDelay(pdMS_TO_TICKS(15));
    }
    return 0;
}

// touch <seconds>: FT6336U identity, then points (kiban_touch_read) while the screen or a cover key is touched.
static int cmd_touch(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 10;
    if (secs < 1 || secs > 120) secs = 10;
    esp_err_t err = kiban_touch_init();
    if (err != ESP_OK) { printf("touch init: %s\n", esp_err_to_name(err)); return 1; }
    uint8_t id[6];
    if (rd(0x38, 0xA1, id, 6) == ESP_OK)
        printf("lib ver %02x%02x, chip id 0x%02x, fw ver 0x%02x, vendor 0x%02x\n", id[0], id[1], id[2], id[5], id[3]);
    else
        printf("touch did not answer (it may sleep until touched)\n");
    int64_t end = esp_timer_get_time() + (int64_t)secs * 1000000;
    int lx = -1, ly = -1, ln = -1;
    printf("touch for %d s\n", secs);
    while (esp_timer_get_time() < end) {
        kiban_touch_point_t p;
        if (kiban_touch_read(&p) == ESP_OK) {
            const int n = p.fingers, x = p.x, y = p.y;
            if (n != ln || (n && (x != lx || y != ly))) {
                if (n) printf("%7lld ms  n=%d  x=%d y=%d  event=%d  cover=%d\n", (long long)(esp_timer_get_time() / 1000),
                              n, x, y, (int)p.event, (int)kiban_touch_cover_key(p.x, p.y));
                else printf("%7lld ms  released\n", (long long)(esp_timer_get_time() / 1000));
                lx = x; ly = y; ln = n;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return 0;
}

static void buzz(int ms)
{
    esp_err_t err = kiban_haptic_pulse((uint32_t)ms);
    if (err != ESP_OK) ESP_LOGW(TAG, "motor: %s", esp_err_to_name(err));
}

static bool boot_pressed(void) { return gpio_get_level(PIN_BOOT_KEY) == 0; }

// First point of the next touch; waits without a time limit, returns after release.
static void wait_touch(int *x, int *y)
{
    kiban_touch_point_t p;
    for (;;) {
        if (kiban_touch_read(&p) == ESP_OK && p.fingers) break;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    *x = p.x;
    *y = p.y;
    for (;;) {
        if (kiban_touch_read(&p) == ESP_OK && !p.fingers) break;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

// guide: steps in order, each waits for the user with no time limit; one short buzz = recorded.
static int cmd_guide(int argc, char **argv)
{
    (void)argc; (void)argv;
    static const char *touch_steps[] = {"screen top-left corner", "screen bottom-right corner", "bezel key left",
                                        "bezel key middle", "bezel key right"};
    esp_err_t err = kiban_touch_init();
    if (err != ESP_OK) { printf("touch init: %s\n", esp_err_to_name(err)); return 1; }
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

static int cmd_buzz(int argc, char **argv)
{
    int ms = argc > 1 ? atoi(argv[1]) : 50;
    buzz(ms);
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

    esp_err_t err = kiban_board_init(NULL);
    if (err != ESP_OK) ESP_LOGE(TAG, "board init: %s", esp_err_to_name(err));
    s_bus = kiban_board_i2c();
    bootrec_update();
    bootrec_print();
    if (err == ESP_OK) kiban_haptic_pulse(300);   // felt at every boot: shows a power-on by the POWER key
    gpio_config_t in = {.pin_bit_mask = 1ULL << PIN_TOUCH_INT, .mode = GPIO_MODE_INPUT};
    gpio_config(&in);

    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = "plus> ";
    rc.task_stack_size = 8192;
    esp_console_dev_usb_serial_jtag_config_t hw = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&hw, &rc, &repl));
    esp_console_register_help_command();
    const esp_console_cmd_t cmds[] = {
        {.command = "info", .help = "chip, memory, app, partition", .func = cmd_info},
        {.command = "board", .help = "kiban board: name, boot info, USB routing, VBUS", .func = cmd_board},
        {.command = "scan", .help = "I2C scan", .func = cmd_scan},
        {.command = "tca", .help = "TCA9555 registers (read only)", .func = cmd_tca},
        {.command = "rd", .help = "rd <addr> <reg> [count]: read I2C registers", .func = cmd_rd},
        {.command = "gauge", .help = "BQ27220 standard commands", .func = cmd_gauge},
        {.command = "lines", .help = "lines [s]: print expander input / interrupt line changes", .func = cmd_lines},
        {.command = "keys", .help = "keys [s]: kiban key events", .func = cmd_keys},
        {.command = "touch", .help = "touch [s]: FT6336U id and points", .func = cmd_touch},
        {.command = "buzz", .help = "buzz [ms]: motor pulse", .func = cmd_buzz},
        {.command = "guide", .help = "top key, then five touches, in order, no time limit; buzz = recorded", .func = cmd_guide},
        {.command = "panel", .help = "panel [auto]: kiban/panel.h on the glass, one step per volume + (auto: no waits)", .func = panel_test_cmd},
        {.command = "poweroff", .help = "poweroff: mark the screen, then power off at volume + (design/005 §4.5)", .func = poweroff_cmd},
        {.command = "reboot", .help = "software reset", .func = cmd_reboot},
    };
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++) ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
