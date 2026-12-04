# 004 · Parallel e-paper driver for the E-Ink 4 Plus

Status: draft, 2026-12-04. S0 (host) done: tables, phase generator and host tests in the repo; nothing run on
the device, no bus, power or panel API code. Builds on research/005
(board facts) and research/006 (waveform sources and the decision to use the vendor tables).

## 0. Scope

- kiban's own driver for the E0470A14-AF glass on the E-Ink 4 Plus (ESP32-S31): bus timing, TPS65185 power,
  refresh pipeline, gray level map, and a panel API that the E-Ink 4 (SSD1677) also implements.
- **Only the vendor's waveform tables (data) are taken**: GC16 48 phases, GL16 48, DU 20
  (`my_waveform_{gc,gl,du}.h`), committed with both notices (vendor MIT, MindReset Apache-2.0; research/006
  "Decision" section). **No vendor or EPDiy code is copied, translated or depended on; the driver is written from scratch.**
  The vendor's display directory is EPDiy-derived (LGPL-3.0, research/006 §1). It and EPDiy were read only to learn
  facts (timings, sequences, register use), cited below as `[source]`. Structure and identifiers are our own.
- Not in scope: board selection mechanics beyond the panel (separate doc), bunko UI redesign, our own waveforms
  (research/006 option B), the factory LUT (option C).

Citation shorthands: `VD/` = `main/boards/common/display/epdiy/` in CloudZao/Metalio-E-INK4-Plus @ `2742932`;
`VB/` = `main/boards/metalio-e-ink4-plus/` (same commit); `IDF/` = ESP-IDF v6.1.1 `components/`. Arithmetic marked
`[inference]` on a number means arithmetic from cited constants, not a measurement.

## 1. Driving the 8-bit bus from the S31

### 1.1 Signals and pins

| Signal | GPIO | Role | Vendor source of the signal `[source]` |
|---|---|---|---|
| D0–D7 | 8–15 | 4 pixels per byte, 2-bit drive code each | LCD_CAM data via IOMUX (`VD/output_lcd/lcd_driver.c:665-676`); GPIO8–15 are the S31's LCD_DATA0–7 pads (`IDF/esp_hal_lcd/esp32s31/lcd_periph.c:89-96`) |
| XCL | 16 | source shift clock | LCD PCLK through the GPIO matrix (`lcd_driver.c:707-709`); the PCLK IOMUX pad is GPIO40 (`lcd_periph.c:116`), used for CKV on this board |
| XLE | 17 | source latch, once per line | LCD HSYNC (`lcd_driver.c:704-706`) |
| XSTL | 4 | source start pulse | LCD DE (`lcd_driver.c:710-712`) |
| CKV | 40 | gate clock, once per line | RMT channel in loop mode with a loop count (`lcd_driver.c:340-455`) |
| SPV | 35 | gate start pulse, once per frame | plain GPIO, toggled by software at frame start (`lcd_driver.c:1328-1335`) |
| XOE | 18 | source output enable | GPIO |
| MODE | 19 | gate driver mode | GPIO, high while scanning (`VD/panel/epd_board.c:61-72`, `VD/output_lcd/render_lcd.c:199`) |
| BORDER | 37 | border bias | GPIO held low (`VD/panel/epd_board_adapter.c:873`) |

Pins as in `VB/config.h:23-38` `[source]`; none of them is measured by us yet.

Drive code per pixel `[source]`: `01` = toward black, `10` = toward white, `00` = no drive. The tables use the
layout `[phase][to][from/4]`, 2 bits per `from`, `from` 0 in bits 7..6; level 0 = black, 15 = white. Seen in the
"start at white" table (`VD/output_common/lut.c:20-27`) and confirmed against the tables' content (§3.4).

Pixel order inside a bus byte: the vendor puts the first of the 4 pixels in bits 7..6 on the S31
(`VD/output_common/lut.c:153-163`) `[source]`; on the glass `[to-verify]` in S5. kiban keeps this in one constant,
`PHASE_BUS_PX0_MSB` (`components/kiban/src/panel/phase_gen.h`, default 1 = bits 7..6; 0 = bits 1..0). kiban's
native 4 bpp `glass`/`target` buffers hold the earlier pixel in the high nibble (our choice).

### 1.2 Peripheral choice

What the S31 and IDF 6.1.1 offer `[source]`: LCD_CAM with i80 and RGB modes (`IDF/soc/esp32s31/include/soc/soc_caps.h:38-43`),
PARLIO TX up to 16 bits with clock output and clock gating (`soc_caps.h:389-396`), RMT with TX loop count and
auto-stop (`soc_caps.h:300-303`), PSRAM reachable by DMA (`soc_caps.h:93`). ETM exists, but the S31 ETM source list
has no LCD or RMT events or tasks (`IDF/soc/esp32s31/include/soc/soc_etm_source.h`), so LCD and RMT cannot start
each other in hardware.

The vendor driver uses LCD_CAM in **RGB mode** at the HAL/LL level, not through `esp_lcd`: HSYNC = XLE, DE = XSTL,
PCLK = XCL, one bus clock per byte (`lcd_driver.c:937-950`), AXI-GDMA (`lcd_driver.c:60`), two internal bounce buffers
of 8 lines refilled from the DMA EOF interrupt (`lcd_driver.c:116,302-334,818-834`), CKV from RMT started inside a
critical section right before `lcd_ll_start` (`lcd_driver.c:1323-1349`). Free-Ink's `esp32s31` branch of EPDiy is
described as a fork of the vendor driver (research/006 §2, `FREEINK.md:4-9`); its peripheral code was not opened for this
doc `[to-verify]`.

**Choice: LCD_CAM RGB mode through the HAL/LL layer (plan A), PARLIO as plan B.**

- RGB mode makes XCL/XLE/XSTL in hardware with the same per-line shape the vendor found working on this glass.
- The public `esp_lcd` RGB driver (`no_fb` + `on_bounce_empty` + `refresh_on_demand`, `IDF/esp_lcd/rgb/include/esp_lcd_panel_rgb.h:134-167`)
  can express the line shape but starts the LCD inside its own call, so the SPV/CKV start cannot be put in the
  same critical section `[inference]`. Using LL means depending on non-public IDF headers; kiban pins IDF 6.1.1 for
  the Plus and the panel code is re-checked on every IDF bump.
- Plan B, PARLIO 16-bit: D0–D7 on lanes 0–7 and XLE, XSTL, CKV, SPV on lanes 8–11 as data bits, `clk_out` = XCL.
  Every control edge is then sample-exact with the data and the RMT sync disappears, at 2 bytes per clock
  (≈ 462 KB per phase `[inference]`). Chosen if the spike shows CKV/LCD start jitter `[to-verify]`.

### 1.3 Line and frame timing

Vendor values `[source]` (`VD/panel/epd_board_adapter.c:453-459`, `VD/displays.c:78-85`): XCL 20 MHz, XLE 9 clocks,
front porch 4 clocks, 1216 px / 4 = 304 data clocks, ≥ 10 clocks after data ("E0470A14-AF section 6.3.1"), CKV high
covering the data, CKV low ≥ 1 µs (`lcd_driver.c:365`), CKV on a 10 MHz RMT tick (`lcd_driver.c:1136-1150`). The
20 MHz needs PLL160M / 8 with the LCD's own clock divider set by hand; the HAL leaves `lcd_clkm_div_num` at its
reset value 4 (vendor comment and fix, `lcd_driver.c:1090-1094`).

| Quantity | Value | Basis |
|---|---|---|
| Line | 169 RMT ticks = 338 XCL clocks = 16.9 µs | `[inference]` from the constants above |
| Scan of 684 lines | ≈ 11.56 ms (+ ≈ 30 µs SPV start) | `[inference]` |
| 85 Hz phase period | 11.76 ms | vendor target `EPD_PHASE_HZ` (`VD/output_lcd/render_lcd.c:99`) |
| Idle per phase at 85 Hz | ≈ 0.2 ms | `[inference]` |

So **85 Hz is the bus ceiling at 20 MHz, not a figure with margin**. MindReset's 11,090 µs (90 Hz, another
panel on a 16-bit bus, research/006 §3.1) is not reachable here without a faster XCL. The panel's maximum XCL is
not in any document we have `[to-verify]`.

**Cadence is part of the waveform.** Each row's TFT holds its drive until the row is scanned again `[inference]`,
so the drive time of a phase is the phase period, not the scan time. A late phase lengthens the previous drive and
shifts the gray. Rules:

1. The phase period `T` is fixed per build (default 85 Hz, never faster); phases start on a timer grid.
2. If phase k+1 is not ready at its slot, the slot scans a **no-drive frame** (all `00`) instead, so no pixel is
   ever driven longer than `T`; the phase moves to the next slot. Stats count these.
3. Every refresh ends with one no-drive frame. (The vendor GC16 ends in 3 idle phases anyway, §3.4.)
4. `T` is confirmed by software timestamps of the SPV edge (no scope assumed) in spike S3.

## 2. Memory plan

### 2.1 Buffers

Native orientation: 684 lines of 1216 px (portrait 684 × 1216: one portrait column = one scan line; direction
`[to-verify]` in S5).

| Buffer | Where | Bytes | Purpose |
|---|---|---|---|
| `glass` | PSRAM | 415,872 | 4 bpp waveform level of each pixel as last driven; valid flag per refresh |
| `target` | PSRAM | 415,872 | 4 bpp waveform level wanted (after rotation and level map) |
| phase A, phase B | PSRAM | 2 × 207,936 | one phase of drive codes each (684 × 304 B), ping-pong: DMA scans one while the CPU fills the other |
| pair LUT | internal | 65,536 | per-phase `(from byte, to byte)` → 4 drive bits for 2 px (§3.2) |
| zero block | internal | 4,032 | source for no-drive frames (descriptors repeat it) |
| DMA descriptors | internal | ≈ 2,560 | 52 × 4,032-B chunks per phase buffer, ×2, + zero frame (16 B each, AXI alignment) |
| bounce buffers (fallback) | internal DMA | 2 × 2,432 | only if PSRAM DMA underruns (8 lines × 304 B each, the vendor's shape) |
| worker task stack | internal | 4,096 | second-core generator (§3.3) |

Totals `[inference]`: PSRAM ≈ 1.25 MB (the product's own portrait 4 bpp frame adds 416 KB). Internal ≈ 76 KB plain
(≈ 81 KB with the bounce fallback), of which ≈ 7 KB must be DMA-capable.

One previous-state buffer is enough: transitions need `from` and `to` per pixel, and `glass` is updated from
`target` only after a refresh completes without abort. `glass` starts **invalid** after `kiban_panel_init()` (what
the glass shows at boot is unknown), so the first submit always runs the recovery sequence of §4.4.

### 2.2 Budget against bunko

- S31 under our probe: internal free 443 KB, largest block 368 KB, DMA-capable 411 KB `[measured]` research/005.
  The driver takes ≈ 17 % of it.
- bunko on the E-Ink 4 (S3): Wi-Fi + TLS ≈ 50 KB of internal RAM (bunko research/024), audio stream −18 KB at open
  and ≈ 21 KB left at its lowest (bunko research/026), hot code and tables placed in internal RAM (bunko design/008).
  The same figures on the S31 are unknown `[to-verify]`; with ≈ 360 KB left after the driver the margin is large
  `[inference]`.
- Rule kept from the E-Ink 4: allocate the driver's internal blocks at panel init, early in boot, and keep them
  until deinit, so they do not split the largest block later.
- The vendor's own layout for comparison: 64 KB LUT in internal RAM (`VD/render.c:355-369`), two feeder threads
  (`VD/output_common/render_context.h:14`) with line queues of ≥ 128 entries each in internal RAM
  (`VD/render.c:406,425`, `VD/output_common/line_queue.c:32`). Ours drops the line queues by generating whole
  phases into PSRAM.

## 3. Refresh pipeline

### 3.1 Submit

1. The product passes a portrait 4 bpp frame, a region and a mode (§5).
2. kiban rotates the region into native order and maps levels into `target`: the 16-entry level map (§6) for CLEAN
   and GRAY, a threshold to 0/15 for FAST. Any part of the region where `glass` is invalid turns the submit into
   the recovery sequence (§4.4) followed by the requested image.
3. kiban computes, per mode, the waveform and the region's native line range and byte columns. Lines and columns
   outside get `00` in both phase buffers (cleared once per submit).
4. Power up (§4), run the phases (§3.3), one no-drive frame, power down, then copy `target` → `glass` for the
   region. On abort, `glass` is marked invalid for the region instead (§4.4).

### 3.2 From (from, to) to drive codes

Per phase `p` the table gives a 16 × 16 → 2-bit map. Before each phase the coordinator expands it into the pair
LUT: index = `glass byte << 8 | target byte` (2 px each), entry = 4 bits for those 2 px. One output byte (4 px) =
two LUT reads. The rebuild is 65,536 entries per phase, ≈ 0.3–0.5 ms on the S31 `[inference]`, done while the DMA
scans the previous phase.

Implementation: `components/kiban/src/panel/phase_gen.{h,c}` (`phase_lut_build`, `phase_line`), tables in
`plus_waveforms.{h,c}` (generated by `tools/plus_waveforms.py` from the vendor headers; `check` mode compares the
committed bytes with the vendor files). `phase_line` writes every byte of the line: columns outside the region's
byte range are `00`. A phase index past the table's end builds an all-`00` LUT. Not yet in the component's
`CMakeLists.txt` (host build only, `tests/host/`).

Modes:

| Mode | Table | Use | Region | Notes |
|---|---|---|---|---|
| CLEAN | GC16, 48 phases | full flashing clear, any image | yes | every unchanged pixel is driven too (33–37 pushes, it flashes) |
| GRAY | GL16, 48 phases | gray content, white background stays still | yes | unchanged white gets no drive; unchanged gray pixels get 34–38 pushes (net 0), so gray areas still flash |
| FAST | DU, 20 phases | mono page turns and UI | yes | targets must be 0 or 15 (DU drives no gray target); `from` may be gray |

Timing `[inference]`: CLEAN and GRAY 49 × 11.76 ≈ 576 ms of phases, FAST 21 × 11.76 ≈ 247 ms, each plus power-up
and power-down (measured in S2). Partial regions do not shorten a phase: every phase still scans all 684 lines
(skipping lines by fast gate clocking is a later optimisation `[inference]`).

### 3.3 CPU cost and cores

Per full-screen phase: 831,744 px, ≈ 832 KB read (`glass` + `target`) and 208 KB written in PSRAM. At 85 Hz that is
≈ 90 MB/s of PSRAM traffic plus ≈ 17.7 MB/s of DMA reads `[inference]`. The budget is ≈ 11 ms per phase:
≈ 14 ns per pixel, about 4 cycles on one core at 300 MHz (research/005: 300 MHz eFuse rating) `[inference]`.
The pair-LUT loop is estimated at 3–4 cycles per pixel `[inference]`, so **one core probably does not fit and
two cores are needed for full-screen phases at 85 Hz**. The vendor reaches the same conclusion in practice: two
feeder tasks, one per core (`VD/output_lcd/render_lcd.c:155-161`).

- The task calling submit generates half of the lines; a kiban worker task pinned to the other core generates the
  other half. This is a new task in kiban (open question Q1).
- The coordinator paces phases on an `esp_timer`/ISR grid, checks readiness at each slot and inserts no-drive
  frames when late (§1.3).
- The LP core does not help: it is slow and has no fast path to PSRAM `[inference]`.
- Region updates scale the work with the region's area; FAST page turns with a full-screen region are the worst case.
- Things that stall the CPU or PSRAM during a refresh (flash writes disable the cache; SD bursts) cause late phases,
  which are safe but slower. The vendor blocks SD log writes during a refresh (`main/ui/common/drawing/adapter/epdiy/epd_refresh.cc:296-304`).
  Products should not write flash during a submit.
- Cache coherence: in plan A the CPU writes each 208 KB phase buffer through the data cache and the DMA reads PSRAM,
  so every phase needs a cache write-back (`esp_cache_msync`) before its slot. The vendor syncs even its internal
  bounce buffers on the S31 (`VD/output_lcd/lcd_driver.c:329-333`). The cost per phase is not known `[to-verify]`
  and is measured in S3; if it is large, the generator writes through a non-cacheable mapping or the bounce
  fallback is used.

The phase generator is a pure C function, also built for the host: a host test compares it with a per-pixel
reference implementation for all three tables (§7 S0), and S3 measures it on the device with rails off. Host
timing (`tests/host/bench_phase_gen.c` on an Apple M2, clang -O3; a host measurement, not the S31): LUT build
≈ 40 µs, one full-screen phase (684 × 304 B) ≈ 0.15 ms. It only shows the loop shape, not the S31 budget.

### 3.4 Facts about the vendor tables

Computed over all 256 (from, to) pairs of the committed tables by `tests/host/test_wf_balance.c`, which asserts
every number below (code set and orientation also in `test_phase_gen.c`); `[source]`-derived:

- `my_waveform_gc.h` declares `[48][16][4]` but initialises 47 phases; phase 48 is all zero by C rules. Across all
  pairs the last drive is in phase 45 (GC16), 46 (GL16), 18 (DU): the tables end with 3, 2 and 2 idle phases.
  MindReset's copy of the same tables says the trailing empty phases are hold phases and must not be optimised
  away (`components/e0470_epaper_waveform/waveforms/gc16.h:2-3` @ `6a247cc`) `[source]`.
- No table uses code `11`. Black→white only ever pushes white, white→black only black.
- Drive balance, counting +1 per `01` and −1 per `10`, net(a→b) per transition. "Within k of a potential" = an
  integer P(level) exists with |net(a→b) − (P(b) − P(a))| ≤ k for every allowed pair (difference constraints,
  smallest k by Bellman–Ford). Closed sequences are exhaustive over all 16 start levels (brute force up to 4
  transitions, max-plus matrix powers beyond); "drift" = the largest |mean net per transition| over repeated
  closed sequences (maximum cycle mean, Karp).
  - GL16: within 1 of a potential. Same level: 0. Worst closed sequence of L transitions: ±⌊L/2⌋, drift 0.5;
    e.g. white→4→white nets −1 per round trip, so a GRAY toggle repeated n times leaves n phases of imbalance.
  - GC16: within 1 of a potential (the same-level ±1 alone needs k = 1). **Same level: −1** (one more white
    push) for levels 0–14 and +1 for 15, so repeated CLEAN refreshes of a static image add 1 phase of imbalance
    per refresh (Q9). Worst closed sequence of L transitions: ±L, drift 1.
  - DU (targets 0 and 15 only): every closed sequence nets 0.
  - Mixed modes (a pixel may take any mode per refresh, DU only to 0 or 15): never worse than the worst mode in
    the mix. GL16 + DU: ±⌊L/2⌋, drift 0.5; any mix with GC16: ±L, drift 1. Within a potential: k = 1 for
    GL16 + DU, k = 2 for any mix with GC16.
  - Two-step loops from a mono page, net per gray level g = 1..14: white –GRAY→ g –FAST→ white: 0 except −1 at
    g = 4 and +1 at g = 14; black –GRAY→ g –FAST→ black: +1 for every g; white –CLEAN→ g –FAST→ white: −1
    (−2 at g = 4, 0 at g = 14).
- DU: white↔black 18 pushes; from gray level 1..14 it pushes 2–11 times toward black or 17–7 times toward white
  (fewer the closer the level); any gray target gets no drive at all, so the glass would stay where it was.

## 4. Power and safety (TPS65185)

### 4.1 Control paths

TPS65185 at I²C 0x68 (bus SDA 0 / SCL 1, research/005). Its control pins are on the TCA9555, also on I²C:
P00 VCOM_CTRL, P01 PWRUP, P02 WAKEUP (outputs), P07 PWR_GOOD (input) (`VB/config.h:39-42` `[source]`). The TPS
nINT line is not usable: the vendor notes P17 is now the power key (`VB/config.h:43`). XOE, MODE, SPV are direct
GPIOs. **Turning the high voltage off therefore needs I²C**; only XOE can be dropped without it.

### 4.2 Power-up (per refresh)

Precondition: the camera/screen rail (TCA P05, high = on) is on. The stock firmware leaves it on (research/005);
the vendor names it a camera **and screen** rail (`VB/config.h:47`). What it feeds (panel logic, TPS65185 input or
only the camera) is `[to-verify]`. kiban owns P05: the panel driver turns it on at init if it is off and waits the
vendor's rail settle time; it is not used as an off-path until its role is known.

The TPS65185 datasheet is not in hand, so every TPS timing below is `[to-verify]`. **First light uses the vendor
order exactly** `[source]` (`VD/panel/epd_board_adapter.c:864-990`; line numbers below are in this file):

1. XOE low, MODE low, SPV high, bus pins driven (`:870-882`).
2. WAKEUP high, PWRUP low → standby (`:884-889`). Wait ≥ 1.8 ms; the vendor waits 4 ms (`VB/config.h:19`). We use 4 ms.
3. Read REVID (0x10); failure → abort power-up (`:890-900`).
4. Write UPSEQ0 = 0xE4, UPSEQ1 = 0x55 (`:904-905`); read back.
5. PWRUP high and VCOM_CTRL high (`:916`).
6. Poll PWR_GOOD (TCA P07) up to 200 ms (`:919-934`).
7. Write ENABLE 0x01 = 0x3F (`:951`), then VCOM: VCOM1 0x03 = low 8 bits of mV/10, VCOM2 0x04 = bit 8 only
   (`:956-960`). VCOM2's upper bits start a VCOM measurement (the vendor's kickback code writes 0xA0,
   `VD/tps65185/tps65185.c:109`) and, per our reading of the TPS65185 register map, include a program-to-EEPROM bit
   `[to-verify]`: **kiban never sets VCOM2 bits 7..1**.
8. Poll the PG register (0x0F) for `& 0xFA == 0xFA` with a bound (`:972-981`).
9. XSTL high, then XOE high (`:968-989`). MODE goes high at scan start.

Our additions, tried as S2 variants only after the vendor order works: reading the thermistor in standby between
steps 4 and 5 (TMST1 0x0D = 0x80, poll bit 5, read TMST_VALUE 0x00, `tps65185.c:81-95`, bounded at 10 ms; the vendor
reads it only in its kickback code), and writing VCOM before step 5 so the rails come up at the final VCOM (Q12).

### 4.3 Power-down (after every refresh, and on any failure)

Vendor order `[source]` `:1021-1042`: XOE, MODE, SPV low → ≥ 12 µs ("E0470A14-AF 6.1: XOE LOW must precede VPOS/VNEG OFF
by ≥ 12 µs", `:1032`) → XSTL low and back to GPIO → PWRUP and VCOM_CTRL low → 1 tick → WAKEUP low. Ours adds: poll
PWR_GOOD low with a bound (the vendor does this only at deinit, 50 ticks, `:812-821`), read INT1/INT2 for fault bits
into stats, and leave every bus pin low.

### 4.4 Failure handling (fail safe)

- **Every wait is bounded and every failure returns `esp_err_t`.** No retries, `abort()` or `esp_restart()` inside
  kiban (the vendor retries power-up 3 times then restarts, `:1001-1013`); the product decides.
- Any failure from step 5 on runs the full power-down. Power-down always runs every step even if one fails, and
  takes the shared I²C lock with a bounded wait; other I²C users hold it ≤ 50 ms per transfer (002 §3).
- **Two-level off.** A rail guard timer is armed at PWRUP: if the refresh has not powered down within its expected
  time + 1 s, the timer drops XOE (GPIO, immediate) and schedules the I²C power-down.
- **During a refresh** the coordinator reads PWR_GOOD once per phase slot. PWR_GOOD low or an I²C error → abort:
  XOE low at once, power-down, `glass` invalid for the region.
- **Abort and DC.** The tables are balanced only per completed transition (§3.4), so an abort leaves the glass in
  an unknown, partly driven state. The next submit touching an invalid region is forced to a recovery refresh:
  equal numbers of white and black push frames (balanced by construction), then GC16 from white. The vendor
  recovers the same way, clear then GC16 (`epd_refresh.cc:370-388`). Recovery frame counts are set in S8. A caller
  cannot cancel a running waveform.
- **Reset while the rails are up** (panic, watchdog, brownout). The TCA9555 keeps its outputs across an ESP reset
  `[to-verify on the Plus]`, so PWRUP can stay high. `kiban_board_init()` first drives P01 and P00 low, then P02,
  before anything else, and kiban registers a shutdown handler that does the same on `esp_restart()`. The state of
  XOE while the ESP is in reset (floating or pulled) is `[to-verify]`.
- Underrun: if the PSRAM-direct DMA ever underruns, the line goes out wrong for one phase. Detection is the LCD FIFO
  underrun status if the S31 exposes one `[to-verify]`. Otherwise the internal bounce path (§2.1) is used, where a
  late refill writes `00`, never stale data.

### 4.5 Temperature

The vendor returns a constant 25 °C (`VD/panel/epd_board_adapter.c:1044-1046`) though it has a thermistor read.
All public tables are one range, 0–50 °C (research/006 §1). kiban reads TMST at every power-up and reports it in
the stats. If the value is implausible (no thermistor fitted), it falls back to the BQ27220 temperature (read on
the Plus: 32 °C during the probe, research/005), flagged as a proxy. Outside 0–50 °C the refresh still runs and the
stats carry a flag (Q7).

## 5. API

### 5.1 `kiban/panel.h` (new, both boards)

```c
typedef enum { KIBAN_PANEL_CLEAN, KIBAN_PANEL_GRAY, KIBAN_PANEL_FAST } kiban_panel_mode_t;
typedef struct { int16_t x, y, w, h; } kiban_rect_t;          // portrait pixels

typedef struct {
    uint16_t width, height;      // portrait: Plus 684 x 1216, E-Ink 4 480 x 800
    uint16_t ppi;                // Plus ~297, E-Ink 4 ~235 [inference]: from 4.7"/3.97" diagonals
    uint8_t  fb_bpp;             // the board's native submit format: Plus 4; the E-Ink 4 keeps its own (§5.2)
    uint8_t  levels;             // distinct gray levels the panel shows (Plus: from calibration; E-Ink 4: 4)
    uint8_t  modes;              // bit per kiban_panel_mode_t
    uint8_t  region_modes;       // modes that honour a region (others refresh the whole screen)
    uint8_t  align_x, align_y;   // region alignment in portrait pixels
    uint16_t typ_ms[3];          // typical duration per mode, measured on the device
} kiban_panel_caps_t;

esp_err_t kiban_panel_init(const kiban_panel_config_t *cfg);   // VCOM, phase rate, worker core
const kiban_panel_caps_t *kiban_panel_caps(void);
esp_err_t kiban_panel_set_level_map(const uint8_t map[16]);     // CLEAN/GRAY, §6; kiban keeps a default
esp_err_t kiban_panel_set_mono_threshold(uint8_t level);        // FAST and 1-bit paths: ink >= level is black
esp_err_t kiban_panel_submit(const uint8_t *fb, size_t stride, kiban_rect_t region,
                             kiban_panel_mode_t mode, uint32_t timeout_ms);   // blocking
kiban_panel_stats_t kiban_panel_last_stats(void);  // phases, late slots, power-up ms, temperature, faults
esp_err_t kiban_panel_deinit(void);
```

- Frame format: portrait, row-major, 2 px per byte, first pixel in the high nibble, value = ink 0 (paper) .. 15
  (full ink) (Q2). kiban owns rotation, the level map and the drive format.
- `submit` blocks until the glass is done and the rails are off (Q4). One owner task, as for `epd.h`.
- `levels` is honest: if calibration finds fewer than 16 distinguishable levels, it says so, and the level map
  folds 16 inputs onto them.

### 5.2 The E-Ink 4 keeps its path

Decided (user, 2026-12-04): the E-Ink 4 does **not** move to 4 bpp frames. Its `epd.h` path (1 bpp fast partial,
1 bpp full, 2 bpp four-gray overlay) and bunko's 2 bpp framebuffer on it stay as they are. Each board takes frames
in its own native format; `kiban_panel_caps()` reports it, and the Plus is the 4 bpp board. Whether the E-Ink 4
also gets a thin `panel.h` wrapper around `epd.h` (same calls, native 1/2 bpp frames, no conversion) is decided
with the board-selection doc, not here.

### 5.3 What changes for bunko (brief)

On the Plus `bk_gfx` draws 4 bpp at the size from `kiban_panel_caps()`; on the E-Ink 4 it stays 2 bpp. `bk_gfx`
therefore supports both depths, chosen per board at build time. Layout for two screen sizes and the depth split in
`bk_gfx` are in the separate bunko doc.

## 6. Level map and gray calibration

The map is 16 entries: product ink level → waveform target level. It only chooses among the glass states the
tables can reach. Expect fewer than 16 evenly spaced results: FreeInk measured level 3 ≈ 22 %, 5 ≈ 40 %, 7 ≈ 62 %,
10 ≈ 86 % (research/006 §6, `[community]`).

Procedure (one unit, room temperature):

1. Show a calibration card: 16 patches of waveform levels 0..15 with corner fiducials and paper/black references,
   **once per path**: CLEAN from white, GRAY from white, GRAY from mid gray (shows `from`-dependence).
2. The user photographs it: phone, no flash, exposure and focus locked, even diffuse light, square on, 3 shots.
3. A host script (`tools/`) finds the fiducials, takes the mean of each patch's centre, converts to L*, normalises
   between the level-0 and level-15 patches, and reports spread across shots.
4. Build the map: input level i targets an L* evenly spaced in (paper, black); choose the waveform level nearest to
   it, enforce monotonic. Report the number of distinct outputs → `caps.levels`.
5. The user looks at a ramp drawn through the new map and confirms or rejects. The numbers support the decision;
   the eye decides.
6. The default map ships in kiban (from our unit). `kiban_panel_set_level_map()` takes a per-unit map; storing it
   is product policy (kiban does not use NVS).

If GRAY from gray differs from GRAY from white by more than one level step, images go through CLEAN (product policy;
the stats show it).

## 7. Spike plan and acceptance

The spike runs from `ota_1` under the stock bootloader like `examples/probe_s31`; the stock app in `ota_0` remains
the way back (research/005). Each stage needs the previous one passed. Hands-on stages: the device buzzes, the
screen (once it works) or the console says what to look at, and nothing proceeds until the user presses
volume +. No timed steps.

| Stage | What | User does | Pass |
|---|---|---|---|
| S0 host | table import with notices; generator vs reference on host; balance check of §3.4 | — | **passed**: tables byte-identical to the vendor files (and to MindReset's); generator bit-exact against a per-pixel reference for all 116 phases (+ the past-the-end no-drive phase) of the three tables, all 65,536 LUT indices, random lines and region edge cases, for both `PHASE_BUS_PX0_MSB` values; every §3.4 number asserted by `test_wf_balance`. `cmake -S tests/host -B build/host && cmake --build build/host && ctest --test-dir build/host` |
| S1 TPS wake | WAKEUP only: REVID, TMST read, UPSEQ read back, WAKEUP low; TCA output register at boot after an ESP reset | — | REVID answers; TMST plausible or "not fitted" decided; reset behaviour of the TCA known |
| S2 rails, XOE low | full power-up/down without scanning; measure power-up and PWR_GOOD fall time; injected failures (PG deadline 0, I²C error at step 8) | — | PG within bound; INT1/INT2 clean; every injected failure ends with PWRUP, VCOM_CTRL, WAKEUP low (read back) |
| S3 bus, rails off | full phase engine into the bus with rails off: SPV period by timestamps, late-slot count, generator time per core, PSRAM DMA underruns, 1,000 phases | — | period jitter < 1 %; zero late slots full screen at the chosen `T`; zero underruns (else bounce path) |
| S4 first light | the init recovery sequence (balanced white/black pushes, then GC16 to white), then CLEAN to black and back to white | watches: flashing, then black, then white | uniform white and black, no stripes; rails down after each |
| S5 geometry | corner marker + 4-px column stripes | says which corner the marker is in, whether stripes are clean | rotation and in-byte pixel order fixed |
| S6 modes | GRAY ramp, FAST page flips, region update | watches flips and the region | durations within 10 % of §3.2 + power; no change outside the region |
| S7 calibration | §6 card | takes the photos, confirms the ramp | map built, `levels` known |
| S8 abort | software abort at phase 20 of CLEAN, then recovery | watches the recovery result | rails down within bound; after recovery no visible ghost |
| S9 soak | 200 mixed refreshes; static image 1 h then CLEAN; 200 GRAY toggles of one region between white and level 4 (GL16 drift, §3.4) then CLEAN | final look for retention | no late slots beyond stats limit; no visible retention |

## 8. Open questions (each with the recommended default)

| # | Question | Default |
|---|---|---|
| Q1 | kiban creates one worker task on the second core + LCD/DMA interrupts: a second exception to 002 §2 "no hidden tasks" (TinyUSB is the first) | Yes, created at panel init, core and priority in `kiban_panel_config_t` |
| Q2 | 4 bpp scale | Ink scale, 0 = paper, 15 = full ink (bunko's scale; the opposite of `epd.h`'s 2 bpp) |
| Q3 | Who rotates portrait → native | kiban, per submit, region only |
| Q4 | Blocking or asynchronous submit | Blocking (as today); asynchronous only if a product shows a need |
| Q5 | Rails off after every refresh, or kept on for a short window | Off after every refresh; revisit with S2's power-up time |
| Q6 | Phase rate | 85 Hz if S3 passes, otherwise the highest rate that does; never faster than 85 Hz |
| Q7 | Temperature outside 0–50 °C | Refresh anyway, flag in stats; no refusal |
| Q8 | FAST with gray content | Level map thresholds to 0/15; gray `from` allowed |
| Q9 | GC16's −1 net on unchanged pixels (§3.4) and its missing 48th phase | Keep the vendor table as is; watch retention in S9; any change is our own table (research/006 option B) |
| Q10 | Peripheral | LCD_CAM RGB via LL; PARLIO only if S3 shows start jitter |
| Q11 | Region on CLEAN | Allowed (flashes only the region) |
| Q12 | Our deviations from the vendor power-up order (thermistor read in standby, VCOM written before the rails) | Vendor order for first light; deviations only after S2 shows they behave |
| Q13 | The E-Ink 4 also takes 4 bpp submits | **Decided: no** (user, 2026-12-04). Each board keeps its native format; the E-Ink 4 path is unchanged (§5.2) |
| Q14 | No retries and no restart inside kiban on power-up failure (the vendor retries 3 times, then restarts) | kiban returns the error; the product chooses retry or message |
