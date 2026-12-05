// kiban panel spike for the E-Ink 4 Plus (ESP32-S31), design/004 §7 stages S1..S3, from a serial console.
// Never drives the glass: XOE stays low, MODE stays low, and the scan engine (S3) only runs with the TPS65185
// asleep (WAKEUP and PWRUP low, checked before every run).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_app_desc.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "riscv/csr.h"
#include "soc/soc.h"

#include "kiban/ioexp.h"
#include "plus_pins.h"
#include "plus_power.h"
#include "spike_s3.h"

#define PIN_SDA 0
#define PIN_SCL 1
#define ADDR_GAUGE 0x55
#define DEFAULT_VCOM_MV 1200   // vendor default EPD_VCOM_MV ([source] VB/config.h:20)

static i2c_master_bus_handle_t s_bus;
i2c_master_bus_handle_t spike_bus(void) { return s_bus; }
// kiban's ioexp.c (the expander's only owner, compiled into this spike) asks the board for the bus speed.
uint32_t kiban_board_i2c_hz(void) { return 100000; }

// What the board looked like before this app wrote anything (design/004 §4.4: does the TCA keep its outputs
// across an ESP reset?).
static struct {
    plus_tca_snap_t tca;
    esp_err_t tca_err;
    bool tps_ack;
    int reset_reason;
    esp_err_t off_err;
    uint8_t out0_after_off;
    plus_tca_snap_t tca_after_off;
} s_boot;

static void print_tca(const char *label, const plus_tca_snap_t *t)
{
    if (!t->ok) { printf("%s: no TCA data\n", label); return; }
    printf("%s: in 0x%02x%02x out 0x%02x%02x cfg 0x%02x%02x  (P0 out: VCOM_CTRL=%d PWRUP=%d WAKEUP=%d; P0 in: P07=%d)\n",
           label, t->in1, t->in0, t->out1, t->out0, t->cfg1, t->cfg0, t->out0 & 1, (t->out0 >> 1) & 1,
           (t->out0 >> 2) & 1, (t->in0 >> 7) & 1);
}

static int cmd_boot(int argc, char **argv)
{
    (void)argc; (void)argv;
    printf("reset reason %d\n", s_boot.reset_reason);
    if (s_boot.tca_err) printf("boot TCA read: %s\n", esp_err_to_name(s_boot.tca_err));
    print_tca("boot (before any write)", &s_boot.tca);
    printf("boot: TPS 0x68 %s before the off write\n", s_boot.tps_ack ? "ACKed (WAKEUP was high)" : "silent");
    printf("boot off write: %s, out0 read back 0x%02x\n", esp_err_to_name(s_boot.off_err), s_boot.out0_after_off);
    print_tca("after off", &s_boot.tca_after_off);
    return 0;
}

// i2ct: time of single TCA/TPS register reads (resolution of every timing below).
static int cmd_i2ct(int argc, char **argv)
{
    (void)argc; (void)argv;
    int64_t t0 = esp_timer_get_time();
    bool pg;
    for (int i = 0; i < 20; i++) plus_tca_pg(&pg);
    int64_t t1 = esp_timer_get_time();
    printf("TCA input read via driver handle (100 kHz): %lld us each (20 reads)\n", (long long)((t1 - t0) / 20));
    static const uint32_t hz[] = {100000, 400000};
    for (int k = 0; k < 2; k++) {
        i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = PLUS_I2C_TCA, .scl_speed_hz = hz[k]};
        i2c_master_dev_handle_t dev;
        if (i2c_master_bus_add_device(s_bus, &dc, &dev) != ESP_OK) continue;
        uint8_t reg = 0, v;
        t0 = esp_timer_get_time();
        for (int i = 0; i < 20; i++) i2c_master_transmit_receive(dev, &reg, 1, &v, 1, 50);
        t1 = esp_timer_get_time();
        i2c_master_bus_rm_device(dev);
        printf("temp handle %lu Hz: %lld us each\n", (unsigned long)hz[k], (long long)((t1 - t0) / 20));
    }
    return 0;
}

static int cmd_info(int argc, char **argv)
{
    (void)argc; (void)argv;
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *run = esp_ota_get_running_partition();
    printf("app %s %s idf %s, partition %s @ 0x%lx\n", app->project_name, app->version, app->idf_ver,
           run ? run->label : "?", run ? (unsigned long)run->address : 0UL);
    printf("internal free %u (largest %u, min ever %u), dma free %u, psram free %u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    return 0;
}

static int cmd_tca(int argc, char **argv)
{
    (void)argc; (void)argv;
    plus_tca_snap_t t;
    esp_err_t err = plus_tca_snapshot(&t);
    if (err) printf("TCA: %s\n", esp_err_to_name(err));
    print_tca("now", &t);
    return 0;
}

static int cmd_tps(int argc, char **argv)
{
    (void)argc; (void)argv;
    for (uint8_t r = 0; r <= 0x10; r++) {
        uint8_t v;
        // INT1/INT2 clear on read (DS §8.3.10); they are read too, the caller knows.
        esp_err_t err = plus_tps_rd(r, &v);
        if (err) { printf("0x%02x: %s\n", r, esp_err_to_name(err)); return 1; }
        printf("%02x:%02x%s", r, v, (r % 8 == 7) ? "\n" : " ");
    }
    printf("\n");
    return 0;
}

static int gauge_temp_dc(void)
{
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = ADDR_GAUGE, .scl_speed_hz = 100000};
    i2c_master_dev_handle_t dev;
    if (i2c_master_bus_add_device(s_bus, &dc, &dev) != ESP_OK) return -9999;
    uint8_t reg = 0x06, b[2];
    esp_err_t err = i2c_master_transmit_receive(dev, &reg, 1, b, 2, 50);
    i2c_master_bus_rm_device(dev);
    if (err) return -9999;
    return (int)(b[0] | b[1] << 8) - 2732;   // 0.1 K -> 0.1 C
}

static void print_down(const plus_pwr_down_report_t *d)
{
    if (d->already_off) { printf("  power-down: already off (TCA out0 0x%02x)\n", d->out0); return; }
    printf("  power-down: err=%s pg_fell=%d after %lu us, PG reg first 0x%02x, rails off (PG&0xFA==0)=%d after %lu us,"
           " INT1 0x%02x INT2 0x%02x, TCA out0 0x%02x (ctrl bits %s)\n",
           esp_err_to_name(d->err), d->pg_fell, (unsigned long)d->pg_pin_fall_us, d->pg_reg_first, d->rails_reg_off,
           (unsigned long)d->pg_reg_off_us, d->int1, d->int2, d->out0, (d->out0 & PLUS_TCA_CTRL_MASK) ? "NOT LOW" : "low");
    printf("  TPS asleep (no I2C answer) %d, %lu us after WAKEUP low\n", d->tps_asleep, (unsigned long)d->sleep_us);
}

// S1: WAKEUP only. REVID, register dump in standby (power-up defaults), thermistor, UPSEQ write + read back,
// P07 in standby, then the normal power-down path.
static int cmd_s1(int argc, char **argv)
{
    (void)argc; (void)argv;
    uint8_t revid = 0;
    esp_err_t err = plus_pwr_standby(&revid);
    printf("S1 standby: %s, REVID 0x%02x\n", esp_err_to_name(err), revid);
    if (err == ESP_OK) {
        printf("registers in STANDBY before any TPS write:\n");
        cmd_tps(0, NULL);
        bool pg = true;
        plus_tca_pg(&pg);
        printf("P07 (PWR_GOOD) in STANDBY: %d\n", pg);
        int8_t t = 0; uint8_t int2 = 0; uint32_t us = 0;
        esp_err_t te = plus_tps_read_temp(&t, &int2, &us);
        int g = gauge_temp_dc();
        printf("TMST: %s, %d C after %lu us, INT2 0x%02x (EOC=%d); gauge %d.%d C\n", esp_err_to_name(te), t,
               (unsigned long)us, int2, int2 & 1, g / 10, abs(g % 10));
        esp_err_t w0 = plus_tps_wr(0x09, 0xE4), w1 = plus_tps_wr(0x0A, 0x55);
        uint8_t u0 = 0, u1 = 0;
        plus_tps_rd(0x09, &u0);
        plus_tps_rd(0x0A, &u1);
        printf("UPSEQ0 write %s read 0x%02x, UPSEQ1 write %s read 0x%02x\n", esp_err_to_name(w0), u0,
               esp_err_to_name(w1), u1);
        // Writes of a non-whitelisted register and of VCOM2 bits 7..1 must be refused without a bus transfer.
        printf("guard: write DWNSEQ0 -> %s, VCOM2=0x40 (PROG) -> %s\n", esp_err_to_name(plus_tps_wr(0x0B, 0x1E)),
               esp_err_to_name(plus_tps_wr(0x04, 0x40)));
    }
    plus_pwr_down_report_t d;
    plus_pwr_down(&d);
    print_down(&d);
    return 0;
}

// wake_hold: WAKEUP high only (STANDBY, no rails can come up), left so, for the reset persistence test.
static int cmd_wake_hold(int argc, char **argv)
{
    (void)argc; (void)argv;
    uint8_t revid = 0;
    esp_err_t err = plus_pwr_standby(&revid);
    printf("WAKEUP high, PWRUP low: %s, REVID 0x%02x. Now reset the ESP and run 'boot'.\n", esp_err_to_name(err), revid);
    return 0;
}

static int cmd_off(int argc, char **argv)
{
    (void)argc; (void)argv;
    uint8_t out0;
    esp_err_t err = plus_pwr_force_off(&out0);
    printf("off: %s, out0 0x%02x\n", esp_err_to_name(err), out0);
    return 0;
}

static void print_up(const plus_pwr_up_report_t *r)
{
    printf("  power-up: %s (failed step %d), REVID 0x%02x UPSEQ 0x%02x/0x%02x, PWRUP->P07 %lu us, PWRUP->PG reg all %lu us,"
           " PG reg 0x%02x ENABLE 0x%02x\n",
           esp_err_to_name(r->err), r->failed_step, r->revid, r->upseq0, r->upseq1, (unsigned long)r->pg_pin_us,
           (unsigned long)r->pg_reg_us, r->pg_reg, r->enable);
    if (r->down_ran) print_down(&r->down);
}

// s2 [hold_ms] [inject_step] [pg_deadline_us]: rails up with XOE low (no scan), hold, rails down.
static int cmd_s2(int argc, char **argv)
{
    int hold = argc > 1 ? atoi(argv[1]) : 50;
    if (hold < 0 || hold > 500) hold = 50;
    plus_pwr_up_cfg_t c = {
        .vcom_mv = DEFAULT_VCOM_MV,
        .pg_deadline_us = 200000,
        .pgreg_deadline_us = 200000,
        .guard_ms = (uint32_t)hold + 1000,
        .inject_fail_step = argc > 2 ? atoi(argv[2]) : 0,
    };
    if (argc > 3) c.pg_deadline_us = (uint32_t)strtoul(argv[3], NULL, 0);
    if (argc > 4) c.guard_ms = (uint32_t)strtoul(argv[4], NULL, 0);   // test: a guard shorter than the hold fires
    printf("S2: hold %d ms, inject step %d, PG deadline %lu us, guard %lu ms, VCOM -%u mV\n", hold, c.inject_fail_step,
           (unsigned long)c.pg_deadline_us, (unsigned long)c.guard_ms, c.vcom_mv);
    plus_pwr_up_report_t r;
    esp_err_t err = plus_pwr_up(&c, &r);
    print_up(&r);
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(hold));
        uint8_t i1 = 0, i2 = 0, pg = 0;
        esp_err_t e1 = plus_tps_rd(0x07, &i1), e2 = plus_tps_rd(0x08, &i2), e3 = plus_tps_rd(0x0F, &pg);
        if (e1 || e2 || e3) printf("  during hold: TPS does not answer (%s): asleep\n", esp_err_to_name(e1 ? e1 : e2 ? e2 : e3));
        else printf("  during hold: INT1 0x%02x INT2 0x%02x PG 0x%02x\n", i1, i2, pg);
        plus_pwr_down_report_t d;
        plus_pwr_down(&d);
        print_down(&d);
    }
    plus_tca_snap_t t;
    plus_tca_snapshot(&t);
    print_tca("  final", &t);
    return 0;
}

// Core 0 PMA repair under the stock bootloader [measured, 2026-12-04]: the stock bootloader (IDF v6.1-dirty)
// leaves core 0's PMA entries locked, entry 7 = NAPOT over PSRAM instead of IDF 6.1.1's "TOR up to SOC_IROM_HIGH,
// RX" (esp_hw_support/port/esp32s31/cpu_region_protect.c). The app cannot rewrite locked entries, so on core 0
// no entry matches flash (0x40000000..0x44000000) and code and rodata in flash run uncached there (about 160x
// slower than on core 1). Entry 15 is unused and unlocked: it gets the flash window, RX, cacheable, not locked.
// Core 1 is configured by the app itself and is not touched.
static int s_pma_fix = -1;   // -1 not needed, 0 applied, 1 entry 15 busy
static void core0_flash_pma_fix(void)
{
    uint32_t cfg7, cfg15;
    __asm__ volatile("csrr %0, 0xBC7" : "=r"(cfg7));
    __asm__ volatile("csrr %0, 0xBCF" : "=r"(cfg15));
    if ((cfg7 & 0xC0000000u) == PMA_TOR) return;          // the app's own layout is in place
    if (cfg15 != 0) { s_pma_fix = 1; return; }
    PMA_ENTRY_SET_NAPOT(15, SOC_IROM_LOW, SOC_IROM_HIGH - SOC_IROM_LOW, PMA_NAPOT | PMA_EN | PMA_R | PMA_X);
    s_pma_fix = 0;
}

// core: per-core speed of a 10k-iteration register loop placed in flash and in IRAM, and PMA entries 7 and 15.
typedef struct {
    uint32_t flash_us, iram_us, cfg7, addr7, cfg15, addr15;
    int core;
    SemaphoreHandle_t done;
} core_probe_t;

static uint32_t __attribute__((noinline)) flash_loop_us(void)
{
    uint32_t n = 10000;
    int64_t t0 = esp_timer_get_time();
    __asm__ volatile("1: addi %0, %0, -1\n bnez %0, 1b" : "+r"(n));
    return (uint32_t)(esp_timer_get_time() - t0);
}

static IRAM_ATTR __attribute__((noinline)) uint32_t iram_loop_us(void)
{
    uint32_t n = 10000;
    int64_t t0 = esp_timer_get_time();
    __asm__ volatile("1: addi %0, %0, -1\n bnez %0, 1b" : "+r"(n));
    return (uint32_t)(esp_timer_get_time() - t0);
}

static void core_probe_run(core_probe_t *p)
{
    p->flash_us = flash_loop_us();
    p->iram_us = iram_loop_us();
    __asm__ volatile("csrr %0, 0xBC7" : "=r"(p->cfg7));
    __asm__ volatile("csrr %0, 0xBD7" : "=r"(p->addr7));
    __asm__ volatile("csrr %0, 0xBCF" : "=r"(p->cfg15));
    __asm__ volatile("csrr %0, 0xBDF" : "=r"(p->addr15));
    p->core = xPortGetCoreID();
}

static void core_probe_task(void *arg)
{
    core_probe_t *p = arg;
    core_probe_run(p);
    xSemaphoreGive(p->done);
    vTaskDelete(NULL);
}

static core_probe_t s_probe_boot;   // core 0 at the start of app_main, before the PMA repair

static void core_probe_print(const char *label, const core_probe_t *p)
{
    printf("%s, core %d: 10k-iteration loop in flash %lu us, in IRAM %lu us; PMA 7 cfg %08lx addr %08lx, 15 cfg %08lx addr %08lx\n",
           label, p->core, (unsigned long)p->flash_us, (unsigned long)p->iram_us, (unsigned long)p->cfg7,
           (unsigned long)p->addr7 << 2, (unsigned long)p->cfg15, (unsigned long)p->addr15 << 2);
}

static int cmd_core(int argc, char **argv)
{
    (void)argc; (void)argv;
    core_probe_print("app_main start (before repair)", &s_probe_boot);
    printf("core 0 PMA flash repair: %s\n",
           s_pma_fix < 0 ? "not needed" : s_pma_fix ? "entry 15 busy, not applied" : "applied (entry 15)");
    for (int core = 0; core < 2; core++) {
        core_probe_t p = {.done = xSemaphoreCreateBinary()};
        xTaskCreatePinnedToCore(core_probe_task, "probe", 3072, &p, 5, NULL, core);
        xSemaphoreTake(p.done, portMAX_DELAY);
        vSemaphoreDelete(p.done);
        core_probe_print("now", &p);
    }
    return 0;
}

static int cmd_reboot(int argc, char **argv)
{
    (void)argc; (void)argv;
    esp_restart();
    return 0;
}

// rawreset: system software reset without the shutdown handlers (as a panic or watchdog would leave things).
static int cmd_rawreset(int argc, char **argv)
{
    (void)argc; (void)argv;
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_rom_software_reset_system();
    return 0;
}

void app_main(void)
{
    // Panel pins first: XOE low before anything else can happen.
    plus_pins_init_safe();
    // USB-C port on USB-Serial/JTAG: GPIO36 (ANA_SW) high, as the vendor app sets it at boot (research/005).
    // Set the level before enabling the output so the switch never sees low. Belongs in kiban's board init later.
    gpio_set_level(GPIO_NUM_36, 1);
    gpio_set_direction(GPIO_NUM_36, GPIO_MODE_OUTPUT);
    // Then the core 0 speed probe (kept as evidence) and the PMA repair.
    core_probe_run(&s_probe_boot);
    core0_flash_pma_fix();
    esp_ota_mark_app_valid_cancel_rollback();
    s_boot.reset_reason = (int)esp_reset_reason();

    i2c_master_bus_config_t bc = {.i2c_port = 0, .sda_io_num = PIN_SDA, .scl_io_num = PIN_SCL,
                                  .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7};
    ESP_ERROR_CHECK(i2c_new_master_bus(&bc, &s_bus));
    ESP_ERROR_CHECK(kiban_ioexp_init(s_bus, 3000));   // read only (configuration register)
    ESP_ERROR_CHECK(plus_pwr_init(s_bus));

    // Snapshot before any write, then PWRUP and VCOM_CTRL low, then WAKEUP low (design/004 §4.4).
    s_boot.tca_err = plus_tca_snapshot(&s_boot.tca);
    s_boot.tps_ack = i2c_master_probe(s_bus, PLUS_I2C_TPS, 20) == ESP_OK;
    s_boot.off_err = plus_pwr_force_off(&s_boot.out0_after_off);
    plus_tca_snapshot(&s_boot.tca_after_off);

    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = "spike> ";
    rc.task_stack_size = 8192;
    esp_console_dev_usb_serial_jtag_config_t hw = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&hw, &rc, &repl));
    esp_console_register_help_command();
    const esp_console_cmd_t cmds[] = {
        {.command = "info", .help = "app, partition, memory", .func = cmd_info},
        {.command = "boot", .help = "TCA state found at boot (before any write) and after the off write", .func = cmd_boot},
        {.command = "tca", .help = "TCA9555 registers now", .func = cmd_tca},
        {.command = "tps", .help = "TPS65185 registers 0x00..0x10 (only while WAKEUP is high)", .func = cmd_tps},
        {.command = "s1", .help = "S1: WAKEUP only: REVID, registers, thermistor, UPSEQ, then power-down", .func = cmd_s1},
        {.command = "wake_hold", .help = "WAKEUP high only and leave it (reset persistence test)", .func = cmd_wake_hold},
        {.command = "off", .help = "PWRUP, VCOM_CTRL, then WAKEUP low", .func = cmd_off},
        {.command = "s2", .help = "s2 [hold_ms] [inject_step] [pg_deadline_us] [guard_ms]: rails up/down, XOE low", .func = cmd_s2},
        {.command = "s3", .help = "s3 [hz] [phases] [route]: phase engine into the bus, rails off", .func = spike_s3_cmd},
        {.command = "reboot", .help = "esp_restart()", .func = cmd_reboot},
        {.command = "core", .help = "per-core speed (flash vs IRAM code) and PMA entries 7/15", .func = cmd_core},
        {.command = "s3data", .help = "known patterns through both phase buffers, D0 edges counted (rails off)", .func = spike_s3data_cmd},
        {.command = "s4", .help = "s4 | s4 dry | s4 dry auto [abort_at] [pgfail_phase]: first light (s4 drives the glass)", .func = spike_s4_cmd},
        {.command = "s5", .help = "s5 | s5 dry | s5 dry auto [abort_at] [pgfail_phase]: geometry image (s5 drives the glass)", .func = spike_s5_cmd},
        {.command = "s6", .help = "s6 | s6 dry | s6 dry auto [abort_at] [pgfail_phase]: GRAY ramp, FAST flips, region (s6 drives the glass)", .func = spike_s6_cmd},
        {.command = "s7", .help = "s7 | s7 dry | s7 dry auto [abort_at] [pgfail_phase]: gray calibration cards, 3 paths (s7 drives the glass)", .func = spike_s7_cmd},
        {.command = "s7ramp", .help = "s7ramp m0 .. m15 [dry [auto ...]]: GL16 ramp through a level map, for the eye check", .func = spike_s7ramp_cmd},
        {.command = "s8", .help = "s8 | s8 dry | s8 dry auto [abort_at]: CLEAN aborted at phase 20, then recovery (s8 drives the glass)", .func = spike_s8_cmd},
        {.command = "s9", .help = "s9 | s9 dry | s9 dry auto [abort_at]: soak: 200 mixed (half under flash load), 200 GRAY toggles, 1 h static (s9 drives the glass)", .func = spike_s9_cmd},
        {.command = "keys", .help = "keys [secs] [buzz]: print changes of TCA port 1 (volume keys), optional motor pulses", .func = spike_keys_cmd},
        {.command = "bench", .help = "LUT build + half phase on each core (no bus)", .func = spike_bench_cmd},
        {.command = "rawreset", .help = "software reset without shutdown handlers", .func = cmd_rawreset},
        {.command = "i2ct", .help = "time of one TCA register read", .func = cmd_i2ct},
    };
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++) ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
