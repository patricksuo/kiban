// Internal: E-Ink 4 Plus 8-bit parallel bus (design/004 §1). ESP-IDF only (ESP32-S31, IDF 6.1.1 LL/private APIs).
//
// One scan = one LCD_CAM RGB-mode frame of `lines` lines, read by AXI-GDMA straight from a PSRAM phase buffer:
//   XCL = PCLK, XLE = HSYNC, XSTL = DE, D0..D7 = data (IOMUX), CKV = RMT channel 0 in loop-count mode,
//   SPV = GPIO pulsed low at scan start. MODE and XOE are never touched here (they stay low unless the caller,
//   with the rails up, raises them).
// Three DMA chains exist: phase buffer 0, phase buffer 1, and a no-drive chain whose descriptors all point at one
// small zeroed internal block (design/004 §2.1).
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    uint32_t xcl_hz;          // 20 MHz ([source] VD/panel/epd_board_adapter.c:453-459)
    uint16_t line_bytes;      // 304 = 1216 px / 4
    uint16_t lines;           // 684
    uint8_t xle_clocks;       // HSYNC width: 9
    uint8_t front_porch;      // clocks between XLE and data: 4
    uint16_t tail_clocks;     // clocks after data: 21 (line = 338 clocks = 16.9 us; >= 10 required)
    uint16_t ckv_extra_lines; // CKV pulses beyond `lines`: 5 (vendor: lines + 5) covers the 2 blank lines and the
                              // ~2 lines by which the LCD starts after CKV
    bool route_pads;          // false: everything runs, but no peripheral signal reaches a pad (pads stay low)
} plus_bus_cfg_t;

typedef struct {
    uint32_t xcl_hz_actual;
    uint32_t ckv_tick_hz, ckv_period_ticks, ckv_high_ticks;
    uint32_t line_ns;         // from the configured clocks
    uint32_t start_us;        // time spent in plus_bus_start() (SPV/CKV/LCD start sequence)
    size_t dma_nodes_per_chain;
    size_t ext_align, int_align;
    size_t internal_bytes;    // internal RAM taken by the bus (descriptors, zero block, ISR state)
} plus_bus_info_t;

typedef struct {
    uint32_t frames;          // VSYNC_END interrupts
    uint32_t underruns;       // LCD underrun interrupts
    uint32_t refused;         // starts refused because a frame was still running
    int64_t last_start_us;    // esp_timer time of the last SPV low edge
    int64_t last_end_us;      // esp_timer time of the last VSYNC_END
} plus_bus_stats_t;

enum { PLUS_BUS_ZERO = 2 };   // chain index of the no-drive frame (0 and 1 are the phase buffers)

// `buf[0]`, `buf[1]`: PSRAM phase buffers of lines * line_bytes, aligned to the DMA external alignment
// (plus_bus_ext_align()). Pins must already be plain GPIO outputs, low (plus_pins_init_safe()).
esp_err_t plus_bus_init(const plus_bus_cfg_t *cfg, uint8_t *const buf[2]);
size_t plus_bus_ext_align(void);     // valid after init; also usable before as a conservative 64
const plus_bus_info_t *plus_bus_info(void);

// Start one scan of chain 0, 1 or PLUS_BUS_ZERO. ISR- and task-safe (IRAM). Returns false if a scan is still
// running (counted in `refused`). `on_end` is called from the LCD ISR at VSYNC_END.
bool plus_bus_start(int chain);
bool plus_bus_busy(void);
int64_t plus_bus_last_start_us(void);   // esp_timer time of the last SPV low edge (IRAM, ISR-safe)
void plus_bus_set_end_cb(void (*on_end)(void *arg), void *arg);
void plus_bus_get_stats(plus_bus_stats_t *s);
void plus_bus_reset_stats(void);

// Stops the LCD, DMA and RMT, frees everything, and returns every bus pin to plain GPIO output low.
void plus_bus_deinit(void);
