# 004 · Parallel e-paper driver for the E-Ink 4 Plus

Status: draft, 2026-12-05. S0 (host), S1–S3 (device, glass not driven), S4 (first light), S5 (geometry), S6
(modes, region), S7 (gray calibration: identity map, 16 levels), S8 (abort and recovery) and S9 (soak) passed: tables and phase
generator (`components/kiban/src/panel/`), TPS65185 power path (`plus_power`), bus (`plus_bus`) and phase engine with
regions (`plus_engine`), run from the spike app `examples/panel_spike_s31/`. `kiban/panel.h` (§5.1) is implemented
and checked on the glass (005 §8).
Builds on research/005 (board facts) and research/006 (waveform sources and the decision to use the vendor tables).
Datasheet citations `DS` = TI TPS65185 datasheet SLVSAQ8G (Feb 2011, revised Sep 2017).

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
| Idle per phase at 85 Hz | ≈ 0.2 ms (`[inference]`); 0.11 ms measured (SPV → VSYNC_END 11,654 µs, §1.3 list) | |

So **85 Hz is the bus ceiling at 20 MHz, not a figure with margin**. MindReset's 11,090 µs (90 Hz, another
panel on a 16-bit bus, research/006 §3.1) is not reachable here without a faster XCL. The panel's maximum XCL is
not in any document we have `[to-verify]`.

Measured in S3 (`plus_bus.c`, rails off) `[measured]`:

- XCL is 20.000 MHz through IDF 6.1.1's clock path (PLL160M, HP divider 4, LCD prescale 2). The LCD_CAM's own
  `lcd_clkm_div_num` (reset value 4) does not slow it on this path; the vendor's manual fix is not needed.
- One scan = an RGB-mode frame of 1 VSYNC line + 684 data lines + 1 front-porch line; XLE pulses only on data
  lines. SPV low → VSYNC_END: 11,654–11,655 µs. Start sequence in the slot ISR (DMA restart, SPV low, CKV
  burst, one line, SPV high, CKV high time, LCD start): 42–43 µs.
- Edges counted on the pads (PCNT through the pad input path), per scan: XLE 684, CKV 689, SPV 1. CKV runs
  684 + 5 periods (the vendor starts CKV with its first batch of lines + 5, `lcd_driver.c:1332`): the LCD starts ≈ 2 lines after CKV and its
  frame has 2 blank lines, so 686 periods would end before the last data line; 689 cover it, and the burst
  (11.64 ms) ends before the next slot. CKV: 10 MHz ticks, period 169, high 159 (low 1.0 µs). Which CKV
  period lines up with which data line, and whether the glass minds the extra ones, is checked at first light
  `[to-verify]` (S4/S5).
- The data reaches the pads `[measured]` (`s3data`): each phase buffer filled by the CPU with a known pattern,
  written back with `esp_cache_msync` and scanned once gave exactly the expected D0 edge count on the IOMUX pad
  (103,968 for `01 00` repeated, 51,984 for `01 00 00 00` and, after rewriting the same buffer, `00 00 00 01`);
  the no-drive chain gave 0.
- Slots come from a GPTimer alarm (1 MHz, auto-reload, ISR at priority 3): T = 11,765 µs (84.998 Hz). Over
  1,000 phases the SPV software timestamps (esp_timer, 1 µs) were 11,765 ± 2 µs, i.e. ≤ 0.017 % of T.
- Rule 2 works: a phase delayed by 5 ms (test hook) produced exactly one no-drive slot, the grid unchanged.
- A scan ends ≈ 0.11 ms before the next slot. If a scan were still running at a slot, the start is refused and
  that slot scans nothing, which lengthens the previous drive (unlike a no-drive frame); refused starts are
  counted and were 0 in every run.
- Plan B (PARLIO) is not needed for start jitter.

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
| DMA descriptors | internal | ≈ 2,450 | 51 nodes of up to 4,095 B per phase buffer, ×2, + zero frame (16 B each, AXI alignment) `[measured]` |
| bounce buffers (fallback) | internal DMA | 2 × 2,432 | only if PSRAM DMA underruns (8 lines × 304 B each, the vendor's shape) |
| worker task stack | internal | 4,096 | second-core generator (§3.3) |

Totals `[inference]`: PSRAM ≈ 1.25 MB (the product's own portrait 4 bpp frame adds 416 KB). Internal ≈ 76 KB plain
(≈ 81 KB with the bounce fallback), of which ≈ 7 KB must be DMA-capable.

Actuals in S3 `[measured]` (heap free before/after): bus 6.9 KB (3 chains of 51 descriptors of up to 4,095 B —
the GDMA reports 1-byte alignment for internal and external memory, so nodes are not cut to 4,032 —, a 4,095-B
zero block, ISR state); engine 69.7 KB, kept after the first run (LUT 64 KB, worker stack 4 KB, state). Total
≈ 77 KB. The largest free internal block fell from 360 KB to 287 KB when the LUT was taken. The bounce fallback
was not needed (no underruns). Phase buffers are 64-byte aligned anyway, for cache write-back.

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
two LUT reads. The rebuild writes the 65,536 entries 4 bytes at a time (each run of 16 entries is one constant
OR-ed with a 16-byte pattern): 0.26–0.29 ms on the S31 `[measured]`.

Implementation: `components/kiban/src/panel/phase_gen.{h,c}` (`phase_lut_build`, `phase_line`), tables in
`plus_waveforms.{h,c}` (generated by `tools/plus_waveforms.py` from the vendor headers; `check` mode compares the
committed bytes with the vendor files). `phase_line` writes every byte of the line: columns outside the region's
byte range are `00`; inside, it reads 32-bit words of `glass` and `target` and writes 2 bytes per step. A phase
index past the table's end builds an all-`00` LUT. Not yet in the component's `CMakeLists.txt`: the host tests
(`tests/host/`) and the spike app compile these files directly.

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
≈ 90 MB/s of PSRAM traffic plus ≈ 17.7 MB/s of DMA reads `[inference]`.

Measured in S3 (`plus_engine.c`, random levels in `glass` and `target`, 1,000 phases each of GC16, GL16 and DU)
`[measured]`; the CPU runs at 320 MHz (IDF 6.1.1 default for the S31):

| Part | Time per phase |
|---|---|
| LUT build (calling core) | mean 0.26 ms, max 0.29 ms |
| Lines 0–343 on core 0 | mean 10.58 ms, max 10.67 ms |
| Lines 344–683 on core 1 | mean 10.43 ms, max 10.52 ms |
| `esp_cache_msync` write-back of each part (≈ 104 KB) | 30–50 µs |
| Slot start → phase ready (critical path) | mean 10.88 ms, max 10.99 ms |

That is ≈ 25 ns per pixel per core (≈ 8 cycles), compiled with `-O2`. Against T = 11.765 ms the margin is ≈ 0.8 ms
(7 %); the per-slot PWR_GOOD read of §4.4 (0.45 ms of I²C at 100 kHz) is not in these runs. **Two cores
are required and suffice at 85 Hz; one core would need ≈ 21 ms**. The vendor also uses two feeder tasks, one per
core (`VD/output_lcd/render_lcd.c:155-161`). Where the time goes, per half phase on one core with the LUT hot:
reading the inputs from PSRAM alone 4.1 ms, writing the output 0.9 ms, the same loop on inputs in internal RAM
6.6 ms (scaled from 32 lines). Both cores running at once did not slow each other measurably.

- The caller generates lines 0–343 and a kiban worker task pinned to the other core lines 344–683 (open question
  Q1). The split is at a line whose byte offset is a cache-line multiple (344 × 304 = 64 × 1,634), so each part is
  written back on its own. In the spike the caller is a task pinned to core 0 at priority `configMAX_PRIORITIES - 3`,
  the worker `configMAX_PRIORITIES - 2` on core 1.
- Phase k + 1 is generated from the slot that starts phase k (its buffer, last scanned for phase k − 1, is free
  then) and must be ready by the next slot. The slot ISR starts phase k + 1 only if it is ready, else a no-drive
  frame (§1.3).
- The LP core does not help: it is slow and has no fast path to PSRAM `[inference]`.
- Region updates scale the work with the region's area; FAST page turns with a full-screen region are the worst case.
- Things that stall the CPU or PSRAM during a refresh (flash writes disable the cache; SD bursts) cause late phases,
  which are safe but slower. The vendor blocks SD log writes during a refresh (`main/ui/common/drawing/adapter/epdiy/epd_refresh.cc:296-304`).
  Products should not write flash during a submit. With a 0.8 ms margin, any other load on either core during a
  submit (Wi-Fi, audio) is expected to cause late phases `[inference]`; not measured yet.
- Cache coherence: the CPU writes each phase buffer through the data cache and the DMA reads PSRAM, so each part is
  written back with `esp_cache_msync` before the phase is marked ready (cost above). The slot timestamps showed no
  disturbance from it. The non-cacheable mapping and the bounce fallback are not needed.
- **Core 0 must run flash code cached.** Under the stock bootloader, core 0 ran code from flash
  uncached (≈ 220× slower; read-only data shares the address range `[inference]`) until the app repaired its PMA (research/005, Q15). The numbers above are with the
  repair.

The phase generator is a pure C function, also built for the host: a host test compares it with a per-pixel
reference implementation for all three tables (§7 S0). Host timing (`tests/host/bench_phase_gen.c` on an Apple
M2, clang -O3; not the S31): LUT build ≈ 3 µs, one full-screen phase (684 × 304 B) ≈ 0.12–0.18 ms.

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
only the camera) is `[to-verify]`. kiban owns P05: the Plus board init turns it on if it is off and waits the
vendor's rail settle time, and never turns it off (005 §4.2).

**The power-up uses the vendor order exactly** `[source]` (`VD/panel/epd_board_adapter.c:864-990`; line numbers below
are in this file), implemented in `plus_power.c` (`plus_pwr_up`, steps 1–8; step 9 belongs to the scan):

1. XOE low, MODE low, SPV high, XSTL low (`:870-882`).
2. WAKEUP high, PWRUP low → STANDBY (`:884-889`; DS §8.4.4.2). Wait 4 ms (the vendor's `VB/config.h:19`; DS
   Figure 2 gives 1.8 ms from WAKEUP to I²C).
3. Read REVID (0x10); failure → abort (`:890-900`). REVID reads 0x65 = TPS65185 1p2 (DS Table 19) `[measured]`.
4. Write UPSEQ0 = 0xE4, UPSEQ1 = 0x55 (`:904-905`); read back. These are the datasheet reset values (DS §8.6.10–11)
   and the standby reads before any write already show them `[measured]`, so the read-back cannot prove a write
   landed; it only checks the bus.
5. Arm the rail guard, then PWRUP high and VCOM_CTRL high in one TCA write (`:916`; rising PWRUP starts the
   sequence, DS §8.4.4.3).
6. Poll PWR_GOOD (TCA P07) up to 200 ms (`:919-934`).
7. Write ENABLE 0x01 = 0x3F (`:951`), then VCOM2 0x04 = VCOM[8] only, then VCOM1 0x03 = VCOM[7:0] (`:956-960`).
8. Poll the PG register (0x0F) for `& 0xFA == 0xFA` with a bound (`:972-981`).
9. XSTL high, then XOE high (`:968-989`). MODE goes high at scan start. (S4.)

TPS65185 write rules (`plus_tps_wr` refuses anything else without a bus transfer; DS §8.6):

- VCOM2 (0x04): bit 7 ACQ starts a kick-back measurement, **bit 6 PROG commits VCOM[8:0] to nonvolatile memory**
  (the power-up default; at most 100 writes, DS §7.5; the device shuts the rails and goes to STANDBY, DS §8.3.7.2),
  bit 5 HiZ floats VCOM, bits 4:3 AVG, bits 2:1 not used, bit 0 VCOM[8] (DS §8.6.5). **kiban writes VCOM2 only
  with bits 7..1 clear.** The power-up value reads 0x00 `[measured]` (the datasheet's reset value says 0x04, i.e.
  "not used" bit 2 set), so writing VCOM[8] alone changes nothing else. No other register is tied to the
  nonvolatile memory in the datasheet.
- Allowed: ENABLE = 0x3F (rails, V3P3 switch and VCOM buffer on; ACTIVE/STANDBY bits clear; DS §8.6.2), VCOM1,
  VCOM2 as above, UPSEQ0/1, TMST1 = 0x80 (READ_THERM).
- VCOM in S2 was −1.20 V (the vendor's default `EPD_VCOM_MV`, `VB/config.h:20`). The TPS's own power-up default is
  0x07D = −1.25 V `[measured]`. The vendor firmware applies a per-unit calibrated value when it has one
  (`main/business/diagnostics/panel_vcom.cc`); this unit's value is not known to us `[to-verify]`.

Measured in S2 (rails up with XOE low, no scan; 5 normal runs) `[measured]`, I²C reads at 100 kHz take 0.45 ms,
which is the resolution:

| Event | Time |
|---|---|
| PWRUP high → P07 (PWR_GOOD) high | 33.4 ms |
| PWRUP high → PG register = 0xFA (after the ENABLE/VCOM writes) | 34.8 ms |
| INT1 / INT2 during the hold and after power-down | 0x00 / 0x00 |

(DS default sequence: VN, VB, then four strobes 6 ms apart, Figure 38.)

Our additions, tried as S4 variants only after the vendor order works: reading the thermistor in standby between
steps 4 and 5 (§4.5), and writing VCOM before step 5 so the rails come up at the final VCOM (Q12).

### 4.3 Power-down (after every refresh, and on any failure)

Vendor order `[source]` `:1021-1042`: XOE, MODE, SPV low → ≥ 12 µs ("E0470A14-AF 6.1: XOE LOW must precede VPOS/VNEG OFF
by ≥ 12 µs", `:1032`) → XSTL low and back to GPIO → PWRUP and VCOM_CTRL low → 1 tick → WAKEUP low. Ours
(`plus_pwr_down`) keeps WAKEUP high after PWRUP falls, so that P07 and the PG register stay meaningful, polls P07
low (bound 50 ms) and the PG register to 0 (bound 400 ms), reads INT1/INT2 once (reading clears them, DS §8.3.10),
then drops WAKEUP and reads the TCA output register back. If P00–P02 are already low it does nothing else (the TPS
sleeps and P07 cannot be read as power good).

**PWR_GOOD on P07 reads 1 while the TPS sleeps** (WAKEUP low: the open-drain output is released and the pull-up
wins) and 0 in STANDBY `[measured]`. A "PG fell" check is only valid while WAKEUP is still high.

Measured `[measured]`: PWRUP low → P07 low 3.97 ms (the read before it, at 3.5 ms, still saw it high); the PG
register right after shows 0xBA (VDDH off first: DWNSEQ0 puts VDDH on strobe 1, DS §8.6.12); PG & 0xFA = 0 after
181.4–181.9 ms (DWNSEQ1 delays ≈ 81 ms plus the 100 ms VN discharge, DS §8.3.1). After a power-up aborted ≈ 0.4 ms
after PWRUP rose (PG deadline 0), only VN had come up and the PG register reached 0 after 98 ms.
After WAKEUP falls the TPS still answers on I²C for ≈ 40 ms (39.6–40.6 ms, after a full power-down) before it
sleeps; `plus_pwr_down` waits for it to stop answering (bound 1 s) and reports that as the last read-back.

### 4.4 Failure handling (fail safe)

- **Every wait is bounded and every failure returns `esp_err_t`.** No retries, `abort()` or `esp_restart()` inside
  kiban (the vendor retries power-up 3 times then restarts, `:1001-1013`); the product decides.
- Any failure from step 5 on runs the full power-down. Power-down always runs every step even if one fails, and
  takes the shared I²C lock with a bounded wait; another user holds it for one transfer (≤ 50 ms), and on the Plus
  up to ≈ 152 ms after a failed one (2 ms + two cleanser reads, 005 §8).
- **Two-level off.** A rail guard timer is armed at PWRUP: if the refresh has not powered down within its expected
  time + 1 s, the timer drops XOE (GPIO, immediate) and schedules the I²C power-down.
- Tested in S2 `[measured]`: injected I²C failures at steps 3, 5, 6, 7 and 8, a PG deadline of 0, and a rail guard
  shorter than the hold (20 ms and 100 ms; at 20 ms it expires during power-up, waits for the power lock and
  powers down right after) all ended with P00–P02 low read back, P07 low before WAKEUP dropped (where the rails
  had started), the PG register at 0 and INT1/INT2 clean.
- **During a refresh** the coordinator reads PWR_GOOD once per phase slot. PWR_GOOD low or an I²C error → abort:
  XOE low at once, power-down, `glass` invalid for the region.
- **Abort and DC.** The tables are balanced only per completed transition (§3.4), so an abort leaves the glass in
  an unknown, partly driven state. The next submit touching an invalid region is forced to a recovery refresh:
  equal numbers of white and black push frames (balanced by construction), then GC16 from white. The vendor
  recovers the same way, clear then GC16 (`epd_refresh.cc:370-388`). Recovery counts (S8): 2 × (15 black, 15 white) push frames, then GC16 white → white. A caller
  cannot cancel a running waveform.
- **A settled glass at boot** (`kiban_panel_config_t.glass_settled`, default false; user, 2026-12-26). After an orderly
  power-off the glass holds a whole image, only not one kiban knows. A product that knows this (the reset reason is
  power-on) sets it, and the first submit runs GC16 white → white and the image, without the push frames: that
  transition takes every pixel to black (18 pushes), then to white (17), the same drive whatever it showed
  `[source: tables, counted]`. On the glass, starts after power-offs with a picture shown: no trace of it (user,
  2026-12-26) `[measured]`. It holds for the first submit only; a failure of it, and any later abort, get the full
  recovery. A crash, a watchdog or a restart can cut a refresh: leave it false there.
- **Reset while the rails are up** (panic, watchdog, brownout). **The TCA9555 keeps its outputs and configuration
  across an ESP reset** `[measured]`: with WAKEUP left high, both a system software reset without shutdown
  handlers and esptool's reset into download mode followed by a USB reset booted the app with P02 still high and
  the TPS answering. So PWRUP can stay high too. The board init therefore first drives P01 and P00 low, then P02,
  before anything else (the spike does this in `app_main` after setting every bus pin to a low GPIO output), and a
  shutdown handler does the same on `esp_restart()` (observed: WAKEUP left high, `esp_restart()`, next boot found
  P00–P02 low and the TPS silent). The app reaches the off write ≈ 0.7 s after reset. The state of XOE while the
  ESP is in reset (floating or
  pulled) is `[to-verify]`.
- Underrun: the S31's LCD_CAM has an underrun interrupt (`LCD_LL_EVENT_UNDERRUN`, IDF `hal/lcd_ll.h`); the bus
  counts it. 0 underruns in 5,000+ PSRAM-direct phases `[measured]`, and the data reaching the pad was checked with
  known patterns (§1.3), so the internal bounce path (§2.1) is not built.

### 4.5 Temperature

The vendor returns a constant 25 °C (`VD/panel/epd_board_adapter.c:1044-1046`) though it has a thermistor read.
All public tables are one range, 0–50 °C (research/006 §1). kiban reads TMST at every power-up and reports it in
the stats. Outside 0–50 °C the refresh still runs and the stats carry a flag (Q7).

**A thermistor is fitted** `[measured]`: in STANDBY, TMST1 = 0x80, then TMST1 reads READ_THERM clear and CONV_END
set already at the first poll (≤ 0.44 ms), TMST_VALUE = 24 °C (signed °C, DS Table 3) while the BQ27220 read
26.1–26.6 °C; INT2 EOC set (DS §8.3.11). So the BQ27220 fallback is not needed; it stays the proxy only if a read
fails. Reading INT2 here clears it (DS §8.3.10).

### 4.6 Internal-flash writes (`kiban/flash_guard.h`)

An erase or a write of the internal flash through ESP-IDF's `spi_flash` disables the cache that code in flash and
the frames in PSRAM are reached through, and holds the other core, for the length of the operation; a run's phases
are computed on both cores from PSRAM each 11.8 ms slot, so such an operation during a scan leaves phases late and
the glass half-driven (grey, ghosts of the previous image, vertical streaks). Measured on the test unit with a
product's image copy into the other app slot (2.8 MB, no network) while turning pages `[measured]`: one DU had
2 late phases, slot ready max 45.0 ms (normal ≈ 10.9 ms), gen max 20.7 / 32.4 ms, power-up 725 ms (normal 42);
the glass showed both pages greyed.

The guard: one recursive mutex. `run_quiet()` holds it from the first check of the rails to the rails verified off,
for every run of a submit; a product holds it around each internal-flash operation (`kiban_flash_write_begin()` /
`_end()`), one bounded chunk at a time (one 4 KB sector or write, or one 64 KB erase step), so a refresh waits for
at most one chunk before it powers up (`kiban_panel_stats_t.flash_wait_ms`) and a writer waits for at most one run.
Flash reads stop the cache as well and are guarded the same way. On the E-Ink 4 the calls do nothing. A product's
emergency path that resets right after (a slot switch on held keys) may skip it.

With the guard, the same copy while turning pages: 8 refreshes, every one late 0, flash wait 11–195 ms; a firmware
self-update of 2.8 MB (download 54 s): 7 refreshes, all late 0, flash wait 0–238 ms `[measured]`. The pages turned
slowly during the copy (one turn 1.85 s, a page layout 3.6 s): a copy that writes back to back keeps the cache off
most of the time for every task in flash or PSRAM, with or without the guard `[measured]`.

The vendor firmware of this board serialises its whole waveform with flash writes through one recursive mutex in
the same way (its OTA and resource writes per call, every public NVS call wrapped at link time) `[source]`.

## 5. API

### 5.0 Roles of `panel.h` and `epd.h`

Decided (user, 2026-12-05):

- **`panel.h` is the product-facing display interface.** It names refreshes by purpose (clean image, gray content,
  fast page turn, region) and reports what the board can do through `kiban_panel_caps()`: size, frame format,
  levels, modes, which modes honour a region. Whether the glass has a controller chip behind it or is driven by
  kiban itself is not visible through it.
- **`epd.h` is the low-level driver of one controller chip** (the E-Ink 4's SSD1677). Its modes, native orientation
  and frame formats are the chip's. Another chip gets its own low-level driver.
- **Today: two paths.** The Plus implements `panel.h`; the E-Ink 4 keeps `epd.h` and bunko's display layer
  (`bk_ui/display.c`, the only file that calls the driver) picks one at build time.
- **When a third board comes**, it implements `panel.h` (over its own chip driver if it has a controller), and the
  E-Ink 4 gets a thin `panel.h` over `epd.h`: CLEAN → FULL, FAST → PARTIAL, GRAY → the 4-gray overlay, no region
  (`region_modes` = 0). bunko then uses `panel.h` only, and `epd.h` is used only inside kiban and by spikes.
- So `panel.h` must not assume the Plus: the frame format comes from `caps` (1, 2 or 4 bpp, always ink scale,
  0 = paper); modes are named by purpose and listed in `caps`; the glass state and the boot recovery belong to the
  driver; ghost policy (a clean refresh every N fast ones) stays in the product.

### 5.1 `kiban/panel.h` (new)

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

- Frame format on the Plus (`fb_bpp` = 4): portrait, row-major, 2 px per byte, first pixel in the high nibble, value = ink 0 (paper) .. 15
  (full ink) (Q2). kiban owns rotation, the level map and the drive format.
- `submit` blocks until the glass is done and the rails are off (Q4). One owner task, as for `epd.h`.
- `levels` is honest: if calibration finds fewer than 16 distinguishable levels, it says so, and the level map
  folds 16 inputs onto them.

### 5.2 The E-Ink 4 keeps its path (for now)

Decided (user, 2026-12-04): the E-Ink 4 does **not** move to 4 bpp frames. Its `epd.h` path (1 bpp fast partial,
1 bpp full, 2 bpp four-gray overlay) and bunko's 2 bpp framebuffer on it stay as they are. Each board takes frames
in its own native format; `kiban_panel_caps()` reports it, and the Plus is the 4 bpp board. Whether the E-Ink 4
gets a thin `panel.h` over `epd.h` is decided by §5.0: not now, when a third board comes.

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
| S1 TPS wake | WAKEUP only: REVID, TMST read, UPSEQ read back, WAKEUP low; TCA output register at boot after an ESP reset | — | **passed** (`s1`, `wake_hold` + `rawreset` / esptool reset, `boot`): REVID 0x65 (TPS65185 1p2); thermistor fitted, 24 °C vs gauge 26 °C (§4.5); UPSEQ 0xE4/0x55 read back (= reset values, §4.2); register dump in STANDBY recorded (§4.2); P07 reads 0 in STANDBY, 1 in SLEEP; TCA outputs and config persist across ESP resets, and the shutdown handler drops them on `esp_restart()` (§4.4); non-whitelisted TPS writes refused |
| S2 rails, XOE low | full power-up/down without scanning; measure power-up and PWR_GOOD fall time; injected failures (PG deadline 0, I²C error at step 8) | — | **passed** (`s2 …`): P07 high 33.4 ms and PG register 0xFA 34.8 ms after PWRUP (bound 200 ms); P07 low 3.97 ms after PWRUP fell, rails register 0 after 182 ms; INT1/INT2 0x00 every run; PG deadline 0, I²C errors at steps 3/5/6/7/8 and the rail guard each ended with P00–P02 low (read back) (§4.2–§4.4) |
| S3 bus, rails off | full phase engine into the bus with rails off: SPV period by timestamps, late-slot count, generator time per core, PSRAM DMA underruns, 1,000 phases | — | **passed at 85 Hz** (`s3 85 1000 1 {gc16,gl16,du}` with the bus, CKV and SPV on the pads, and `s3 85 1000 0` with every pad held low; XOE and MODE low, TPS asleep throughout): period 11,765 µs, deviation ≤ 0.017 % of T; 0 late slots, 0 refused starts and 0 msync errors in every 1,000-phase run; 0 underruns; pad edges per scan XLE 684, CKV 689, SPV 1; data path checked with known patterns (`s3data`, §1.3); critical path max 11.0 ms (§3.3); internal RAM ≈ 77 KB (§2.1). Requires the core 0 PMA repair (Q15) |
| S4 first light | the init recovery sequence (balanced white/black pushes, then GC16 to white), then CLEAN to black and back to white | watches: flashing, then black, then white | uniform white and black, no stripes; rails down after each. **Passed on the glass 2026-12-05** (`s4`, run twice): the user saw the recovery flashing, a uniform black and a uniform white with no stripes and no ghost of the black step; per refresh 0 late, 0 refused, 0 underruns, 0 msync errors, SPV period 11,764–11,766 µs, slot → ready max 10.96 ms, PWR_GOOD read max 0.51 ms, rails read back off after each. The dry run before it (`s4 dry auto`, XOE held low, rails really up): recovery = 2 × (15 black, 15 white) push frames then GC16 white → white, then GC16 to black, GC16 to white — 4 refreshes, each 0 late, 0 refused, 0 underruns, 0 msync errors, SPV period 11,765 µs; one PWR_GOOD read per slot, ≤ 0.51 ms, all good; per refresh power-up 42 ms (PG 0xFA at 34.8 ms), scan 599 ms (GC16) / 740 ms (pushes), power-down 225 ms incl. the wait for the TPS to stop answering (≈ 40 ms after WAKEUP low); rails read back off after each. A forced PWR_GOOD failure at the 11th slot stopped the engine within that slot, then the normal power-down; volume − at a wait ends the stage with rails off |
| S5 geometry | three 4-px-aligned squares at native (line 0, px 0) 120 px, (line 0, last px) 32 px, (last line, px 0) 64 px; two panels with the same lines and hatches, one drawn for `PHASE_BUS_PX0_MSB` = 1 (one mark), one pre-permuted for = 0 (two marks) (`examples/panel_spike_s31/main/s5_pattern.h`) | says the corner of each square, and which panel is clean | rotation and in-byte pixel order fixed. **Host check passed** (`test_s5_pattern`: through `phase_line` and both bus models, the matching panel is exact and the other broken in its lines and hatches; squares and marks exact under both; checkerboard and 4-px stripes are unchanged by the in-byte order and serve as controls only). **Passed on the glass 2026-12-05** (`s5`), held upright with the three touch keys at the bottom: BIG top-right, MEDIUM top-left, SMALL bottom-right (consistent), so native line 0 is the right edge and each line runs top to bottom: portrait px = 683 − y, py = x. The ONE-mark panel is clean and the TWO-mark panel broken: `PHASE_BUS_PX0_MSB` = 1 as built (the first pixel of a bus byte is in bits 7..6). Each refresh 0 late, 0 refused, 0 underruns, rails read back off. Dry run before it (`s5 dry auto`: 4 refreshes, 0 late, 0 refused, 0 underruns, 0 msync errors, rails read back off after each; volume − at step 3 ends with rails off) |
| S6 modes | GRAY ramp, FAST page flips, region update | watches flips and the region | durations within 10 % of §3.2 + power; no change outside the region. **Host check passed** (`test_s6_pattern`: the portrait box maps to exactly the native region; for every phase of GC16, GL16 and DU every pixel outside the region gets code 0 and every pixel inside the table's code). **Passed on the glass 2026-12-05** (`s6`): recovery; GL16 white → 16-band ramp; DU ramp → page A, then 5 more A/B flips; a 340 × 400 box (portrait px 172, py 408; native lines 172..511, columns 102..201) updated by region with GC16 → checkerboard, GL16 → gray 7, DU → page; GC16 → white. The user saw all of it as intended with nothing abnormal: ramp, clean flips, nothing outside the box flashed or changed, page whole afterwards. 15 refreshes, each 0 late, 0 refused, 0 underruns, 0 msync errors, rails read back off. Scan time GC16 / GL16 599.1 ms, DU 269.7 ms, region GC16 / GL16 592.6 ms, region DU 263.1 ms, against (phases + 1) × T = 576.5 / 247.1 ms: a fixed ≈ 22 ms per refresh (the first phase is generated before the timer starts, and the first slot is one period after start) is +4 % on GC16 and +9 % on DU. The engine's region (`region_y0/y1/col0/col1` in `plus_engine_cfg_t`) writes `00` outside it in every phase. Dry run before it (`s6 dry auto`: same 15 refreshes and numbers; volume − at step 4 ends with rails off) |
| S7 calibration | §6 card | takes the photos, confirms the ramp | map built, `levels` known. **Passed 2026-12-05: default map = identity (`0 1 … 15`), `caps.levels` = 16, decided by the eye.** Cards (`s7`, `s7_card.h`): CLEAN from white, GRAY from white, GRAY from flat gray 7, 3 phone shots each (HEIC, no flash, AE/AF locked), analysed by `tools/plus_gray_calib.py` (fiducial quadruple found by card geometry, homography, patch median over the local paper, L* with paper = 100). L* per waveform level 0..15, GRAY from white (spread over 3 shots ≤ 0.9): 20.5 25.1 42.5 49.2 40.5 44.4 50.8 60.4 68.5 76.0 82.5 87.5 93.0 94.8 98.6 102.3; CLEAN from white: same shape (black 20–33 between shots: glare in two shots); GRAY from gray 7: black 27.4, max difference to GRAY from white 1.04 level steps (at level 0, so at the §6 threshold). **The camera and the eye disagree on levels 2–5**: the photos put 2 and 3 lighter than 4 and 5 (consistent in all 9 shots); on the glass the user sees 2 and 3 darker than 4 and 5. Ramps through the camera's map (`s7ramp 0 1 1 4 2 3 6 7 7 8 9 10 11 12 14 15`, 14 distinct) and in camera L* order showed it; the identity ramp (`s7ramp 0 1 … 15`, also S6) looks even with no reversed or merged bands to the user. Why the photos differ is open (one guess: gray states drift after the refresh, photos were taken at once and the ramps looked at longer `[to-verify]`). Every refresh 0 late, 0 refused, 0 underruns, rails read back off |
| S8 abort | software abort at phase 20 of CLEAN, then recovery | watches the recovery result | rails down within bound; after recovery no visible ghost. **Passed on the glass 2026-12-05** (`s8`): GC16 white → page A, then GC16 page A → page B with the per-slot PWR_GOOD check forced to fail at check 20 (the abort path of §4.4: XOE low in the check, engine stop, power-down). Engine stopped 1.1 ms after the abort with 21 of 48 phases scanned; power-down done 227.2 ms after the abort (bound 300 ms: the ≈ 225 ms power-down of S4 plus one slot), rails read back off. The aborted screen (user photo): mostly black with page B's bars and marker white, i.e. stopped in GC16's black swing. Recovery = the S4 sequence unchanged, 2 × (15 black, 15 white) push frames then GC16 white → white, then GC16 white → page B: the user saw page B clean, no trace of page A or of the aborted state, so these recovery counts stand. Every other refresh 0 late, 0 refused, 0 underruns, rails off. Dry run before it (`s8 dry auto`: abort → engine 1.0 ms, → power-down 227.1 ms) |
| S9 soak | 200 mixed refreshes; static image 1 h then CLEAN; 200 GRAY toggles of one region between white and level 4 (GL16 drift, §3.4) then CLEAN | final look for retention | no late slots beyond stats limit; no visible retention. **Passed on the glass 2026-12-05** (`s9`), 408 refreshes in all, every one 0 late slots, 0 refused, 0 underruns, 0 msync errors, inside the 10 % duration bound, rails read back off. Part 1, 200 mixed refreshes (CLEAN, GRAY, FAST, full and region, 8 ops in turn): the first 100 without load (slot → ready max 10.97 ms of the 11.77 ms period, PWR_GOOD check max 523 µs), the second 100 with a task at priority 1 on each core streaming 512 KB of flash rodata (1900 and 2405 passes; slot → ready max 11.08 ms, check max 600 µs). Scan GC16 / GL16 599 ms, DU 270 ms, power-down max 224 ms. Part 2, 200 GL16 toggles of the S6 box between white and level 4, then GC16 → white. Part 3, page A standing 1 h with the rails off, then GC16 → white. The user looked at the cleared screen on white and then on a GC16 mid gray: no ghost of the box, of page A's bars or of its marker. So GC16's −1 net on unchanged pixels and the GL16 drift (§3.4, Q9) leave nothing visible at this count |

## 8. Open questions (each with the recommended default)

| # | Question | Default |
|---|---|---|
| Q1 | kiban creates one worker task on the second core + LCD/DMA interrupts: a second exception to 002 §2 "no hidden tasks" (TinyUSB is the first) | Yes, created at panel init, core and priority in `kiban_panel_config_t` |
| Q2 | 4 bpp scale | Ink scale, 0 = paper, 15 = full ink (bunko's scale; the opposite of `epd.h`'s 2 bpp) |
| Q3 | Who rotates portrait → native | kiban, per submit, region only |
| Q4 | Blocking or asynchronous submit | Blocking (as today); asynchronous only if a product shows a need |
| Q5 | Rails off after every refresh, or kept on for a short window | Off after every refresh. Measured cost per refresh: ≈ 35 ms up (§4.2), ≈ 4 ms to PWR_GOOD low and ≈ 182 ms until all rails read off (§4.3); the next refresh can start its power-up after PWR_GOOD fell (DS §8.3.1: a power-up during power-down completes the power-down first) `[inference]` |
| Q6 | Phase rate | 85 Hz if S3 passes, otherwise the highest rate that does; never faster than 85 Hz |
| Q7 | Temperature outside 0–50 °C | Refresh anyway, flag in stats; no refusal |
| Q8 | FAST with gray content | Level map thresholds to 0/15; gray `from` allowed |
| Q9 | GC16's −1 net on unchanged pixels (§3.4) and its missing 48th phase | Keep the vendor table as is: S9 (200 GL16 toggles, 1 h static) left no visible retention; any change is our own table (research/006 option B) |
| Q10 | Peripheral | LCD_CAM RGB via LL; PARLIO only if S3 shows start jitter |
| Q11 | Region on CLEAN | Allowed (flashes only the region) |
| Q12 | Our deviations from the vendor power-up order (thermistor read in standby, VCOM written before the rails) | Vendor order for first light; deviations only after S2 shows they behave |
| Q13 | The E-Ink 4 also takes 4 bpp submits | **Decided: no** (user, 2026-12-04). Each board keeps its native format; the E-Ink 4 path is unchanged (§5.2); it gets a `panel.h` over `epd.h` when a third board comes (§5.0) |
| Q14 | No retries and no restart inside kiban on power-up failure (the vendor retries 3 times, then restarts) | kiban returns the error; the product chooses retry or message |
| Q15 | Core 0 runs flash code uncached under the stock bootloader: its PMA entries are found locked with a layout that leaves flash unmatched on core 0, presumably set by the stock bootloader `[inference]` (research/005). Repair in the app by programming the unused, unlocked PMA entry 15 on core 0 (flash window, RX, cacheable), or align the IDF version with the stock bootloader | Repair in kiban's Plus board init, first thing on core 0, with a check that entry 7 or 15 already covers flash (the spike does exactly this); changing the bootloader stays out of bounds (CLAUDE.md) |
