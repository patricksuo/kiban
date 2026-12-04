// E-Ink 4 Plus panel power: TPS65185 through the TCA9555 (design/004 §4). See plus_power.h for the write rules.
// Register addresses and bit meanings: TI SLVSAQ8G §8.6 (DS). Sequence: design/004 §4.2/§4.3.
#include "plus_power.h"

#include <string.h>

#include "driver/gpio.h"
#include "esp_private/gpio.h"
#include "esp_rom_gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "soc/gpio_sig_map.h"

#include "plus_pins.h"

// TCA9555 registers (pairs: port 0, port 1).
#define TCA_IN0  0x00
#define TCA_OUT0 0x02
#define TCA_CFG0 0x06

// TPS65185 registers (DS Table 2).
#define TPS_TMST_VALUE 0x00
#define TPS_ENABLE     0x01
#define TPS_VCOM1      0x03
#define TPS_VCOM2      0x04
#define TPS_INT1       0x07
#define TPS_INT2       0x08
#define TPS_UPSEQ0     0x09
#define TPS_UPSEQ1     0x0A
#define TPS_TMST1      0x0D
#define TPS_PG         0x0F
#define TPS_REVID      0x10
#define TPS_PG_ALL     0xFA   // VB, VDDH, VN, VPOS, VEE, VNEG power good (DS Table 18)

#define XFER_MS            50
#define WAKEUP_WAIT_US     4000     // DS Figure 3: I2C 1.8 ms after WAKEUP; vendor waits 4 ms
#define PG_FALL_BOUND_US   50000
#define PG_REG_OFF_BOUND_US 400000  // DWNSEQ defaults sum to ~81 ms plus the 100 ms VN discharge (DS §8.3.1)
#define TMST_BOUND_US      20000
#define DOWN_LOCK_MS       2000
#define SLEEP_BOUND_US     1000000

static i2c_master_dev_handle_t s_tca, s_tps;
static i2c_master_bus_handle_t s_bus;
static uint8_t s_out0_shadow;     // last output port 0 value read or written
static bool s_out0_valid;
static SemaphoreHandle_t s_lock;  // serialises up/down (the guard timer may power down from its own task)
static esp_timer_handle_t s_guard;
static int s_inject_step;         // one-shot injected I2C failure, power-up path only
static int s_cur_step;

static esp_err_t tca_rd(uint8_t reg, uint8_t *v, size_t n)
{
    return i2c_master_transmit_receive(s_tca, &reg, 1, v, n, XFER_MS);
}

static esp_err_t tca_wr1(uint8_t reg, uint8_t v)
{
    uint8_t b[2] = {reg, v};
    return i2c_master_transmit(s_tca, b, 2, XFER_MS);
}

esp_err_t plus_tca_snapshot(plus_tca_snap_t *s)
{
    uint8_t in[2], out[2], cfg[2];
    memset(s, 0, sizeof *s);
    esp_err_t err = tca_rd(TCA_IN0, in, 2);
    if (err == ESP_OK) err = tca_rd(TCA_OUT0, out, 2);
    if (err == ESP_OK) err = tca_rd(TCA_CFG0, cfg, 2);
    if (err != ESP_OK) return err;
    s->ok = true;
    s->in0 = in[0]; s->in1 = in[1]; s->out0 = out[0]; s->out1 = out[1]; s->cfg0 = cfg[0]; s->cfg1 = cfg[1];
    return ESP_OK;
}

esp_err_t plus_tca_ctrl(uint8_t mask, uint8_t value)
{
    mask &= PLUS_TCA_CTRL_MASK;
    uint8_t cur;
    esp_err_t rerr = tca_rd(TCA_OUT0, &cur, 1);
    if (rerr == ESP_OK) {
        s_out0_shadow = cur;
        s_out0_valid = true;
    } else if (!s_out0_valid) {
        return rerr;   // no known value for P03..P07: do not guess them
    }
    uint8_t v = (uint8_t)((s_out0_shadow & ~mask) | (value & mask));
    esp_err_t err = tca_wr1(TCA_OUT0, v);
    if (err == ESP_OK) s_out0_shadow = v;
    return err != ESP_OK ? err : rerr;
}

esp_err_t plus_tca_pg(bool *pg)
{
    uint8_t v;
    esp_err_t err = tca_rd(TCA_IN0, &v, 1);
    if (err == ESP_OK) *pg = (v & PLUS_TCA_PWR_GOOD) != 0;
    return err;
}

esp_err_t plus_tca_motor(bool on)
{
    // Same read-modify-write of output port 0 as plus_tca_ctrl, restricted to P03.
    uint8_t cur;
    esp_err_t err = tca_rd(TCA_OUT0, &cur, 1);
    if (err != ESP_OK) return err;
    uint8_t v = (uint8_t)(on ? (cur | PLUS_TCA_MOTOR) : (cur & ~PLUS_TCA_MOTOR));
    err = tca_wr1(TCA_OUT0, v);
    if (err == ESP_OK) { s_out0_shadow = v; s_out0_valid = true; }
    return err;
}

esp_err_t plus_tca_in1(uint8_t *v)
{
    return tca_rd(TCA_IN0 + 1, v, 1);
}

esp_err_t plus_tps_rd(uint8_t reg, uint8_t *v)
{
    return i2c_master_transmit_receive(s_tps, &reg, 1, v, 1, XFER_MS);
}

esp_err_t plus_tps_wr(uint8_t reg, uint8_t v)
{
    bool ok = false;
    switch (reg) {
    case TPS_ENABLE: ok = v == 0x3F; break;          // rails + V3P3 + VCOM buffer, ACTIVE/STANDBY bits 0
    case TPS_VCOM1: ok = true; break;                // VCOM[7:0]
    case TPS_VCOM2: ok = (v & 0xFE) == 0; break;     // VCOM[8] only; never ACQ/PROG/HiZ/AVG
    case TPS_UPSEQ0: case TPS_UPSEQ1: ok = true; break;
    case TPS_TMST1: ok = v == 0x80; break;           // READ_THERM only
    default: break;
    }
    if (!ok) return ESP_ERR_NOT_ALLOWED;
    uint8_t b[2] = {reg, v};
    return i2c_master_transmit(s_tps, b, 2, XFER_MS);
}

// Power-up path wrappers: an armed injection makes every transfer of that step fail once the step is reached.
static esp_err_t inj(void)
{
    if (s_inject_step && s_inject_step == s_cur_step) {
        s_inject_step = 0;
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}
static esp_err_t up_tps_rd(uint8_t reg, uint8_t *v) { esp_err_t e = inj(); return e ? e : plus_tps_rd(reg, v); }
static esp_err_t up_tps_wr(uint8_t reg, uint8_t v) { esp_err_t e = inj(); return e ? e : plus_tps_wr(reg, v); }
static esp_err_t up_tca_ctrl(uint8_t m, uint8_t v) { esp_err_t e = inj(); return e ? e : plus_tca_ctrl(m, v); }
static esp_err_t up_tca_pg(bool *pg) { esp_err_t e = inj(); return e ? e : plus_tca_pg(pg); }

// Bus control pins to plain GPIO output at a level. XSTL may be routed to the LCD DE signal by the bus driver.
static void pin_gpio(int pin, int level)
{
    gpio_set_level(pin, level);
    esp_rom_gpio_connect_out_signal(pin, SIG_GPIO_OUT_IDX, false, false);
}

esp_err_t plus_pwr_force_off(uint8_t *out0)
{
    esp_err_t e1 = plus_tca_ctrl(PLUS_TCA_PWRUP | PLUS_TCA_VCOM_CTRL, 0);
    esp_err_t e2 = plus_tca_ctrl(PLUS_TCA_WAKEUP, 0);
    uint8_t v = 0xFF;
    esp_err_t e3 = tca_rd(TCA_OUT0, &v, 1);
    if (out0) *out0 = v;
    return e1 ? e1 : e2 ? e2 : e3;
}

static void shutdown_handler(void)
{
    gpio_set_level(PLUS_PIN_XOE, 0);
    plus_pwr_force_off(NULL);
}

static void guard_cb(void *arg)
{
    (void)arg;
    gpio_set_level(PLUS_PIN_XOE, 0);   // immediate, no I2C
    plus_pwr_down_report_t r;
    plus_pwr_down(&r);
    ESP_LOGW("plus_power", "rail guard fired: power-down %s, pg_fell %d, out0 0x%02x", esp_err_to_name(r.err), r.pg_fell, r.out0);
}

esp_err_t plus_pwr_init(i2c_master_bus_handle_t bus)
{
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .scl_speed_hz = 100000};
    dc.device_address = PLUS_I2C_TCA;
    s_bus = bus;
    esp_err_t err = i2c_master_bus_add_device(bus, &dc, &s_tca);
    if (err != ESP_OK) return err;
    dc.device_address = PLUS_I2C_TPS;
    err = i2c_master_bus_add_device(bus, &dc, &s_tps);
    if (err != ESP_OK) return err;
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;
    const esp_timer_create_args_t ta = {.callback = guard_cb, .name = "plus_guard"};
    err = esp_timer_create(&ta, &s_guard);
    if (err != ESP_OK) return err;
    return esp_register_shutdown_handler(shutdown_handler);
}

esp_err_t plus_pwr_standby(uint8_t *revid)
{
    esp_err_t err = plus_tca_ctrl(PLUS_TCA_CTRL_MASK, PLUS_TCA_WAKEUP);
    if (err != ESP_OK) return err;
    esp_rom_delay_us(WAKEUP_WAIT_US);
    return plus_tps_rd(TPS_REVID, revid);
}

esp_err_t plus_tps_read_temp(int8_t *deg_c, uint8_t *int2, uint32_t *conv_us)
{
    esp_err_t err = plus_tps_wr(TPS_TMST1, 0x80);
    if (err != ESP_OK) return err;
    int64_t t0 = esp_timer_get_time();
    uint8_t t1 = 0;
    for (;;) {
        err = plus_tps_rd(TPS_TMST1, &t1);
        if (err != ESP_OK) return err;
        if ((t1 & 0xA0) == 0x20) break;                     // READ_THERM self-cleared, CONV_END set
        if (esp_timer_get_time() - t0 > TMST_BOUND_US) return ESP_ERR_TIMEOUT;
    }
    *conv_us = (uint32_t)(esp_timer_get_time() - t0);
    uint8_t v;
    err = plus_tps_rd(TPS_TMST_VALUE, &v);
    if (err != ESP_OK) return err;
    *deg_c = (int8_t)v;
    return plus_tps_rd(TPS_INT2, int2);
}

esp_err_t plus_pwr_down(plus_pwr_down_report_t *r)
{
    memset(r, 0, sizeof *r);
    r->out0 = 0xFF;
    bool locked = s_lock && xSemaphoreTake(s_lock, pdMS_TO_TICKS(DOWN_LOCK_MS)) == pdTRUE;
    if (s_guard) esp_timer_stop(s_guard);

    // Source drivers off before the high voltages (vendor: XOE low >= 12 us before VPOS/VNEG off).
    pin_gpio(PLUS_PIN_XOE, 0);
    pin_gpio(PLUS_PIN_MODE, 0);
    pin_gpio(PLUS_PIN_SPV, 0);
    esp_rom_delay_us(12);
    pin_gpio(PLUS_PIN_XSTL, 0);

    // Already off (all three control lines low, e.g. after the rail guard): the TPS sleeps, P07 floats high
    // and cannot be read as power good; nothing to wait for.
    uint8_t cur = 0xFF;
    if (tca_rd(TCA_OUT0, &cur, 1) == ESP_OK && !(cur & PLUS_TCA_CTRL_MASK)) {
        r->already_off = true;
        r->out0 = cur;
        if (locked) xSemaphoreGive(s_lock);
        return ESP_OK;
    }

    esp_err_t err = plus_tca_ctrl(PLUS_TCA_PWRUP | PLUS_TCA_VCOM_CTRL, 0);
    if (err != ESP_OK) r->err = err;
    int64_t t0 = esp_timer_get_time();
    if (err == ESP_OK) {
        // WAKEUP is still high here, so P07 is driven by the TPS and its fall is meaningful.
        for (;;) {
            bool pg = true;
            esp_err_t e = plus_tca_pg(&pg);
            if (e == ESP_OK && !pg) {
                r->pg_fell = true;
                r->pg_pin_fall_us = (uint32_t)(esp_timer_get_time() - t0);
                break;
            }
            if (e != ESP_OK && !r->err) r->err = e;
            if (esp_timer_get_time() - t0 > PG_FALL_BOUND_US) break;
        }
        bool first = true;
        for (;;) {
            uint8_t pg = 0xFF;
            esp_err_t e = plus_tps_rd(TPS_PG, &pg);
            if (e == ESP_OK && first) { r->pg_reg_first = pg; first = false; }
            if (e == ESP_OK && (pg & TPS_PG_ALL) == 0) {
                r->rails_reg_off = true;
                r->pg_reg_off_us = (uint32_t)(esp_timer_get_time() - t0);
                break;
            }
            if (esp_timer_get_time() - t0 > PG_REG_OFF_BOUND_US) break;
            vTaskDelay(1);
        }
        if (plus_tps_rd(TPS_INT1, &r->int1) != ESP_OK) r->int1 = 0xEE;
        if (plus_tps_rd(TPS_INT2, &r->int2) != ESP_OK) r->int2 = 0xEE;
    }
    // WAKEUP low always: from ACTIVE it also shuts the rails down (DS §8.4.4.6).
    err = plus_tca_ctrl(PLUS_TCA_WAKEUP, 0);
    if (err != ESP_OK) {
        if (!r->err) r->err = err;
        plus_pwr_force_off(NULL);   // one more attempt at all three lines
    }
    if (tca_rd(TCA_OUT0, &r->out0, 1) != ESP_OK && !r->err) r->err = ESP_FAIL;
    // Read back that the TPS went to SLEEP (it stops answering on I2C, DS §8.4.1), bounded.
    if (!(r->out0 & PLUS_TCA_CTRL_MASK)) {
        int64_t ts = esp_timer_get_time();
        for (;;) {
            if (i2c_master_probe(s_bus, PLUS_I2C_TPS, 20) != ESP_OK) {
                r->tps_asleep = true;
                r->sleep_us = (uint32_t)(esp_timer_get_time() - ts);
                break;
            }
            if (esp_timer_get_time() - ts > SLEEP_BOUND_US) break;
            vTaskDelay(1);
        }
    }
    if (r->out0 & PLUS_TCA_CTRL_MASK) { if (!r->err) r->err = ESP_ERR_INVALID_STATE; }
    if (!r->pg_fell && !r->err) r->err = ESP_ERR_TIMEOUT;
    if (locked) xSemaphoreGive(s_lock);
    return r->err;
}

esp_err_t plus_pwr_up(const plus_pwr_up_cfg_t *cfg, plus_pwr_up_report_t *r)
{
    memset(r, 0, sizeof *r);
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(DOWN_LOCK_MS)) != pdTRUE) return ESP_ERR_TIMEOUT;
    s_inject_step = cfg->inject_fail_step;
    esp_err_t err = ESP_OK;
    int64_t t_up = 0;

    // 1. XOE low, MODE low, SPV high (vendor idle level while powered), XSTL low. Data pins stay as they are.
    s_cur_step = 1;
    pin_gpio(PLUS_PIN_XOE, 0);
    pin_gpio(PLUS_PIN_MODE, 0);
    pin_gpio(PLUS_PIN_XSTL, 0);
    pin_gpio(PLUS_PIN_SPV, 1);

    // 2. WAKEUP high, PWRUP low -> STANDBY; wait 4 ms.
    s_cur_step = 2;
    err = up_tca_ctrl(PLUS_TCA_CTRL_MASK, PLUS_TCA_WAKEUP);
    if (err != ESP_OK) goto fail;
    esp_rom_delay_us(WAKEUP_WAIT_US);

    // 3. REVID.
    s_cur_step = 3;
    err = up_tps_rd(TPS_REVID, &r->revid);
    if (err != ESP_OK) goto fail;

    // 4. UPSEQ0/1 (the datasheet reset values, DS §8.6.10/11), read back.
    s_cur_step = 4;
    err = up_tps_wr(TPS_UPSEQ0, 0xE4);
    if (err == ESP_OK) err = up_tps_wr(TPS_UPSEQ1, 0x55);
    if (err == ESP_OK) err = up_tps_rd(TPS_UPSEQ0, &r->upseq0);
    if (err == ESP_OK) err = up_tps_rd(TPS_UPSEQ1, &r->upseq1);
    if (err != ESP_OK) goto fail;
    if (r->upseq0 != 0xE4 || r->upseq1 != 0x55) { err = ESP_ERR_INVALID_RESPONSE; goto fail; }

    // 5. PWRUP and VCOM_CTRL high (rising edge starts the sequence, DS §8.4.4.3). Guard armed first.
    s_cur_step = 5;
    esp_timer_start_once(s_guard, (uint64_t)cfg->guard_ms * 1000);
    t_up = esp_timer_get_time();
    err = up_tca_ctrl(PLUS_TCA_PWRUP | PLUS_TCA_VCOM_CTRL, PLUS_TCA_PWRUP | PLUS_TCA_VCOM_CTRL);
    if (err != ESP_OK) goto fail;

    // 6. Poll PWR_GOOD on P07, bounded. The bound is checked after each read, so a 0 bound means one read.
    s_cur_step = 6;
    for (;;) {
        bool pg = false;
        err = up_tca_pg(&pg);
        if (err != ESP_OK) goto fail;
        if (pg) { r->pg_pin_us = (uint32_t)(esp_timer_get_time() - t_up); break; }
        if (esp_timer_get_time() - t_up >= (int64_t)cfg->pg_deadline_us) { err = ESP_ERR_TIMEOUT; goto fail; }
    }

    // 7. ENABLE = 0x3F, then VCOM2 (bit 8 only) and VCOM1 (vendor order).
    s_cur_step = 7;
    {
        unsigned code = cfg->vcom_mv / 10u;
        err = up_tps_wr(TPS_ENABLE, 0x3F);
        if (err == ESP_OK) err = up_tps_wr(TPS_VCOM2, (uint8_t)((code >> 8) & 1u));
        if (err == ESP_OK) err = up_tps_wr(TPS_VCOM1, (uint8_t)(code & 0xFF));
        if (err != ESP_OK) goto fail;
    }

    // 8. PG register: all six power-good bits, bounded.
    s_cur_step = 8;
    {
        int64_t t8 = esp_timer_get_time();
        for (;;) {
            err = up_tps_rd(TPS_PG, &r->pg_reg);
            if (err != ESP_OK) goto fail;
            if ((r->pg_reg & TPS_PG_ALL) == TPS_PG_ALL) { r->pg_reg_us = (uint32_t)(esp_timer_get_time() - t_up); break; }
            if (esp_timer_get_time() - t8 >= (int64_t)cfg->pgreg_deadline_us) { err = ESP_ERR_TIMEOUT; goto fail; }
        }
    }
    plus_tps_rd(TPS_ENABLE, &r->enable);
    s_cur_step = 0;
    s_inject_step = 0;
    xSemaphoreGive(s_lock);
    return ESP_OK;

fail:
    r->failed_step = s_cur_step;
    r->err = err;
    s_cur_step = 0;
    s_inject_step = 0;
    xSemaphoreGive(s_lock);
    plus_pwr_down(&r->down);
    r->down_ran = true;
    return err;
}

void plus_pins_init_safe(void)
{
    static const int pins[] = {PLUS_PIN_XOE, PLUS_PIN_MODE, PLUS_PIN_SPV, PLUS_PIN_CKV, PLUS_PIN_XSTL, PLUS_PIN_XLE,
                               PLUS_PIN_XCL, PLUS_PIN_BORDER, PLUS_PIN_D0, PLUS_PIN_D0 + 1, PLUS_PIN_D0 + 2,
                               PLUS_PIN_D0 + 3, PLUS_PIN_D0 + 4, PLUS_PIN_D0 + 5, PLUS_PIN_D0 + 6, PLUS_PIN_D0 + 7};
    for (size_t i = 0; i < sizeof pins / sizeof pins[0]; i++) {
        gpio_set_level(pins[i], 0);
        gpio_config_t c = {.pin_bit_mask = 1ULL << pins[i], .mode = GPIO_MODE_OUTPUT};
        gpio_config(&c);
        gpio_set_level(pins[i], 0);
        esp_rom_gpio_connect_out_signal(pins[i], SIG_GPIO_OUT_IDX, false, false);
    }
}
