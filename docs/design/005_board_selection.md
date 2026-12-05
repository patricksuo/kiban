# 005 · Board selection: one kiban, two boards

Status: draft, 2026-12-05, for discussion. Nothing here is implemented. Decisions marked **Default** wait for the
user. Builds on 002 (public API and rules), 004 (Plus panel driver, §5.0 roles of `panel.h` and `epd.h`) and
research/005 (Plus board facts).

## 0. Scope

- How a product build chooses the board, how the sources are laid out, and which public headers exist on which
  board.
- The Plus bring-up (`kiban_board_init()` on the S31) and the rules it must keep.
- Not in scope: the panel driver itself (004), bunko's two-size, two-depth `bk_gfx` (bunko doc), new Plus-only
  features beyond a list (front light, camera, modem).

## 1. Choosing the board

**Default: a Kconfig choice `KIBAN_BOARD`, with the default taken from the IDF target.**

```
choice KIBAN_BOARD
    default KIBAN_BOARD_EINK4      if IDF_TARGET_ESP32S3
    default KIBAN_BOARD_EINK4PLUS  if IDF_TARGET_ESP32S31
config KIBAN_BOARD_EINK4      depends on IDF_TARGET_ESP32S3
config KIBAN_BOARD_EINK4PLUS  depends on IDF_TARGET_ESP32S31
endchoice
```

- Build time only: one image per board. A runtime switch would carry both drivers in every image and gains
  nothing, since a chip runs on one board.
- Why not the target alone: a later board may use the same chip as an existing one (the E-Ink 4 and a third
  S3 board, for example). The choice keeps that open at no cost today.
- Products see `CONFIG_KIBAN_BOARD_*` through `sdkconfig.h` and `kiban_board_name()` (a string for logs).

## 2. Source layout

```
components/kiban/
  include/kiban/          public headers, one set (§3)
  src/                    shared drivers: i2c_dev, ioexp (TCA9555), sensors (BQ27220, PCF8563, SC7A20H),
                          charger (CX25601N), battery, battery_soc, haptic front end, keys front end
  src/board/eink4/        board.c, pins, epd.c, touch_cst816s.c, audio, power
  src/board/eink4plus/    board.c, pins, touch_ft6336u.c, audio, power
  src/panel/              Plus panel driver (004), compiled only for the Plus
```

- `CMakeLists.txt` adds `src/board/<board>/` and, for the Plus, `src/panel/`, by the Kconfig choice.
- Both boards carry the same chips for the expander, gauge, RTC, accelerometer and charger (research/005 probe:
  TCA9555, BQ27220, PCF8563, SC7A20H, CX25601N), so those drivers stay shared and take bus and pins from the board.
- **Pin macros leave the public headers** (`KIBAN_PIN_*`, `KIBAN_EPD_PIN_*` move to `src/board/<board>/pins.h`).
  Neither bunko nor manabu uses them (checked 2026-12-05: only kiban's own sources do). It is a public-header
  change, so the minor version goes up (0.5.0).

## 3. Headers per board

| Header | E-Ink 4 | Plus, first round | Plus facts |
|---|---|---|---|
| `board.h` | as today | yes | I²C SDA 0 / SCL 1; TCA9555 0x20; expander INT GPIO2 |
| `ioexp.h` | as today | yes (shared driver) | |
| `keys.h` | as today | yes | VOL+ P10, VOL− P11, POWER P17 (low = pressed); top key GPIO61, internal pull-up required; cover keys from touch at y = 1600, x = 100 / 200 / 300 |
| `touch.h` | CST816S | yes, FT6336U | 0x38, INT GPIO5, portrait x 0–683, y 0–1215 |
| `sensors.h` | as today | yes (shared) | BQ27220 0x55 (design capacity unconfigured, % unusable as on the E-Ink 4), PCF8563 0x51 (INT on P16), SC7A20H 0x19 |
| `charger.h` | as today | **read-only** (§4.3) | CX25601N 0x6B; stock sets VREG 4400 mV, ICHG 960 mA |
| `battery.h`, `battery_soc.h` | as today | yes, reading only | cell "424860-2000", 2000 mAh `[source]` |
| `haptic.h` | GPIO44 | yes | motor on TCA P03, high = on |
| `panel.h` | no (`epd.h`, 004 §5.0) | **yes** | 004 |
| `epd.h` | yes | no | |
| `sdcard.h` | 1-bit | later | SDMMC slot 0, 4-bit: CLK 24, CMD 25, D0–D3 20–23 `[source]` |
| `audio.h` | BT module, I²S slave | later | the same scheme `[source]`: I²S BCLK 42 / WS 43 / DOUT 44 / DIN 45, AT UART TX 39 / RX 38; amp enable P04; amp and BT share rail P14 |
| `power.h` | as today | later, sleep only | power-off is a pulse train on P13 (15 × 100 ms, `[source]`): **not touched** until decided (§4.2) |
| front light (new) | — | later | GPIO6 cool, GPIO7 warm, vendor caps duty at 10 % `[source]` |
| camera, 4G modem | — | not planned | |

"Later" means: the header exists on the Plus but returns `ESP_ERR_NOT_SUPPORTED` until its round, so a product
builds unchanged and finds out at run time.

## 4. Plus bring-up

### 4.1 Order of `kiban_board_init()` on the Plus

1. I²C master on SDA 0 / SCL 1.
2. TCA9555 with retries, as on the E-Ink 4. Read output and configuration first (boot info, as `kiban_board_boot_info`).
3. Write only the bits kiban owns, output latch before direction: P00–P02 low (panel power control, the TPS
   asleep), P03 low (motor). Every other bit stays as found (§4.2).
4. Touch out of reset only if the stock state left it in reset (P12 is shared with the modem and camera; it read
   high under the stock firmware, research/005).
5. The top key's internal pull-up on GPIO61.
6. No charger writes (§4.3).

### 4.2 Expander bits kiban does not touch

| Bit | Function `[source]` | Rule |
|---|---|---|
| P04 | amp enable | left as found until the audio round |
| P05 | camera / screen rail | never switched (shared with the panel) |
| P12 | touch / modem / camera reset | never pulled low |
| P13 | power-off pulse line | never pulsed |
| P14 | modem + BT + amp rail | never switched |

These match the standing rules of the bring-up. Power-off and the shared rails get their own round with
measurements; until then `power.h` on the Plus offers light and deep sleep only.

### 4.3 Charging

002 §2 says: "The charge policy is enforced at every `kiban_board_init()`; VREG ≤ 4200 mV until the cell rating is
confirmed". On the Plus the stock firmware sets 4400 mV, and the cell is likely a 4.4 V one (research/005).
Enforcing 4200 mV is a charger write, and no charger writes are allowed on the Plus until the cell rating is known.

**Default:** on the Plus, `kiban_board_init()` behaves as `leave_charger = true`: the charger is read, never
written; `kiban_board_charger_ok()` reports false with a reason. 002 §2 gets a Plus exception that points here.
The real policy follows once the cell rating is confirmed.

### 4.4 Core 0 PMA

Under our bootloader, core 0 runs flash code at full speed without any repair (research/005). The spike's repair
does not move into kiban. 004 Q15 is closed by that.

## 5. Products

- bunko's display layer picks `epd.h` or `panel.h` by `CONFIG_KIBAN_BOARD_*` (004 §5.0); `bk_gfx` gets the Plus
  size and depth (bunko doc).
- Key and touch events keep their names; the Plus has the same seven keys (POWER, the top key as AI, VOL+, VOL−,
  cover LEFT / MIDDLE / RIGHT).
- manabu is untouched: it stays an E-Ink 4 build.

## 6. To decide

| # | Question | Default |
|---|---|---|
| B1 | How the board is chosen | Kconfig choice, default by target (§1) |
| B2 | Pin macros out of the public headers (0.5.0) | Yes (§2) |
| B3 | Plus headers in the first round | board, ioexp, keys, touch, sensors, charger (read-only), battery, haptic, panel; the rest return `ESP_ERR_NOT_SUPPORTED` (§3) |
| B4 | Charging on the Plus | Read-only until the cell rating is confirmed (§4.3) |
| B5 | Power-off on the Plus | Not in the first round; sleep only (§4.2) |

## 7. Open items

- The cell's rated charge voltage (4.2 or 4.4 V): label or vendor answer.
- Whether the top key (GPIO61) can wake from deep sleep, and which keys can.
- The expander INT on the Plus: whether P1 bits toggle on their own as on the E-Ink 4 (002 §4 item 1), before keys
  rely on it.
