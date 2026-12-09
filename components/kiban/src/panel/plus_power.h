// Internal: E-Ink 4 Plus panel power (TPS65185 through the TCA9555), design/004 §4.
// ESP-IDF only. Register semantics: TI TPS65185 datasheet SLVSAQ8G (Feb 2011, rev. Sep 2017), cited as DS.
//
// Write rules kept by this module:
//   - TCA9555: only output port 0 bits P00 VCOM_CTRL, P01 PWRUP, P02 WAKEUP change (and P03, the motor, through
//     plus_tca_motor for test prompts) (read-modify-write of
//     register 0x02, one data byte, so port 1 is never written). No configuration register writes.
//     All expander access goes through ioexp.c, the expander's only owner (ioexp_port.h, design/005 §2.2).
//   - TPS65185: writes are whitelisted (plus_tps_wr). VCOM2 (0x04) bits 7..1 are never set: bit 6 PROG commits
//     VCOM to nonvolatile memory, bit 7 ACQ starts a kick-back measurement, bit 5 HiZ floats VCOM (DS §8.6.5,
//     §8.3.7.2). No other register that the datasheet ties to nonvolatile memory exists (DS §8.6).
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"
#include "esp_err.h"

typedef struct {
    bool ok;
    uint8_t in0, in1, out0, out1, cfg0, cfg1;
} plus_tca_snap_t;

// Requires kiban_ioexp_init(). Adds the TPS65185 device handle (100 kHz) and the rail guard timer; registers a
// shutdown handler that forces the TPS control lines low on esp_restart(). Does not write anything.
esp_err_t plus_pwr_init(i2c_master_bus_handle_t bus);

esp_err_t plus_tca_snapshot(plus_tca_snap_t *s);
// Read-modify-write of TCA output port 0, restricted to PLUS_TCA_CTRL_MASK bits.
esp_err_t plus_tca_ctrl(uint8_t mask, uint8_t value);
// PWR_GOOD as seen on TCA P07. Meaningful only while WAKEUP is high (in SLEEP the pin floats high [measured]).
esp_err_t plus_tca_pg(bool *pg);
// Vibration motor on TCA P03 (high = on): the only other output bit this module writes (test prompts).
esp_err_t plus_tca_motor(bool on);
// TCA input port 1 (P10 volume +, P11 volume -, both low while pressed).
esp_err_t plus_tca_in1(uint8_t *v);
// Port 1 as the last plus_tca_pg() read it (the refresh reads both input ports once per slot), if that was at most
// max_age_ms ago. No I2C: for the keys while a refresh runs.
bool plus_tca_in1_seen(uint8_t *v, uint32_t max_age_ms);
// The TPS65185 sleeps: P00..P02 low on the TCA latch and P07 (PWR_GOOD, open drain) high, which it reads only while
// the TPS sleeps [measured] research/005. TCA reads only, no transfer to the TPS.
esp_err_t plus_tps_asleep(bool *asleep);

esp_err_t plus_tps_rd(uint8_t reg, uint8_t *v);
// Whitelisted writes only: ENABLE 0x01 = 0x3F, VCOM1 0x03, VCOM2 0x04 with bits 7..1 clear, UPSEQ0/1 0x09/0x0A,
// TMST1 0x0D = 0x80. Anything else returns ESP_ERR_NOT_ALLOWED without touching the bus.
esp_err_t plus_tps_wr(uint8_t reg, uint8_t v);

// PWRUP and VCOM_CTRL low, then WAKEUP low; every step is tried even if one fails. `out0` gets the output
// register read back (0xFF if the read failed). Returns the first error.
esp_err_t plus_pwr_force_off(uint8_t *out0);

// WAKEUP high with PWRUP low (STANDBY), wait 4 ms, read REVID (S1).
esp_err_t plus_pwr_standby(uint8_t *revid);

// Thermistor read in STANDBY (DS §8.3.11.3): TMST1 = 0x80, poll READ_THERM clear and CONV_END set (bounded),
// read TMST_VALUE (signed degrees C, DS Table 3). `int2` = INT2 read after the conversion (EOC bit 0).
esp_err_t plus_tps_read_temp(int8_t *deg_c, uint8_t *int2, uint32_t *conv_us);

typedef struct {
    uint16_t vcom_mv;          // magnitude; VCOM = -vcom_mv (DS: VCOM[8:0] x -10 mV)
    uint32_t pg_deadline_us;   // bound for TCA P07 high after PWRUP (vendor: 200 ms)
    uint32_t pgreg_deadline_us;// bound for PG register & 0xFA == 0xFA after the ENABLE/VCOM writes
    uint32_t guard_ms;         // rail guard: forced power-down if still up this long after PWRUP
    int inject_fail_step;      // 0 = none; 2..8 = the I2C transfer(s) of that vendor step fail (one shot)
} plus_pwr_up_cfg_t;

typedef struct {
    esp_err_t err;
    bool pg_fell;              // P07 read low while WAKEUP was still high
    bool rails_reg_off;        // PG register & 0xFA == 0 before WAKEUP went low
    bool already_off;          // P00..P02 were already low: nothing else was done
    uint32_t pg_pin_fall_us;   // PWRUP low -> P07 low
    uint32_t pg_reg_off_us;    // PWRUP low -> PG register & 0xFA == 0
    uint8_t pg_reg_first;      // PG register right after P07 fell
    uint8_t int1, int2;        // read once after the rails are down (reading clears them, DS §8.3.10)
    uint8_t out0;              // TCA output port 0 read back after WAKEUP low
    bool tps_asleep;           // the TPS reached SLEEP after WAKEUP low: P07 reads 1 with P00..P02 low (bounded, 1 s)
    uint32_t sleep_us;         // WAKEUP low -> P07 high
} plus_pwr_down_report_t;

typedef struct {
    int failed_step;           // 0 = success
    esp_err_t err;
    uint8_t revid, upseq0, upseq1, pg_reg, enable;
    uint32_t pg_pin_us;        // PWRUP high -> P07 high
    uint32_t pg_reg_us;        // PWRUP high -> PG register & 0xFA == 0xFA
    bool down_ran;             // a failure ran plus_pwr_down(); its report:
    plus_pwr_down_report_t down;
} plus_pwr_up_report_t;

// All panel bus pins as plain GPIO outputs, low (XOE low first). Call once at boot before anything else.
void plus_pins_init_safe(void);

// Vendor power-up order, design/004 §4.2 steps 1..8 (step 9, XSTL/XOE high, is never done here).
// Any failure runs plus_pwr_down() before returning.
esp_err_t plus_pwr_up(const plus_pwr_up_cfg_t *cfg, plus_pwr_up_report_t *r);

// design/004 §4.3: XOE, MODE, SPV low; 12 us; XSTL low; PWRUP and VCOM_CTRL low; poll P07 low and the PG
// register to 0 with bounds while WAKEUP is still high; INT1/INT2; WAKEUP low; read back. Every step runs.
esp_err_t plus_pwr_down(plus_pwr_down_report_t *r);
