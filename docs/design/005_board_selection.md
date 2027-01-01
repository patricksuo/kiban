# 005 · Board selection: one kiban, two boards

Status: 2026-12-05. Decisions B1–B7 taken by the user the same day (§6). Round 1 implemented, panel checked on
the glass and power-off checked on the device (§8). Builds on
002 (public API and rules), 004 (Plus panel driver; §5.0 roles of `panel.h` and `epd.h`) and research/005 (Plus
board facts). Reviewed once (Gemini 4 Neon); its findings were checked against the sources and are folded in.

## 0. Scope

- How a product build chooses the board, how the sources are laid out, which public headers and functions exist on
  which board, and what that changes for products.
- The Plus bring-up (`kiban_board_init()` on the S31) and the rules it keeps.
- Not in scope: the panel driver itself (004), bunko's two-size, two-depth `bk_gfx` (bunko doc), Plus features
  beyond a list (camera, modem; the front light is design/007).

## 1. Choosing the board and building

### 1.1 Kconfig

A choice, default from the IDF target (B1):

```
choice KIBAN_BOARD
    prompt "Target board"
    default KIBAN_BOARD_EINK4 if IDF_TARGET_ESP32S3
    default KIBAN_BOARD_EINK4PLUS if IDF_TARGET_ESP32S31

    config KIBAN_BOARD_EINK4
        bool "Metalio E-Ink 4 (ESP32-S3)"
        depends on IDF_TARGET_ESP32S3
    config KIBAN_BOARD_EINK4PLUS
        bool "Metalio E-Ink 4 Plus (ESP32-S31)"
        depends on IDF_TARGET_ESP32S31
endchoice
```

- Build time only: one image per board.
- Why not the target alone: a later board may share a chip with an existing one. The choice costs nothing today.
- The existing E-Ink 4 options (`KIBAN_EPD_BUSY_TIMEOUT_MS`, `KIBAN_EPD_SPI_HZ`) get `depends on KIBAN_BOARD_EINK4`.
- Products see `CONFIG_KIBAN_BOARD_*` through `sdkconfig.h`; `kiban_board_name()` returns a string for logs.

### 1.2 CMake

- ESP-IDF evaluates each component's `CMakeLists.txt` once before the configuration exists (early expansion), to
  collect requirements. So `REQUIRES` / `PRIV_REQUIRES` are chosen by `IDF_TARGET` (`esp32s3` / `esp32s31`), and
  `SRCS` by `CONFIG_KIBAN_BOARD_*` inside `if(NOT CMAKE_BUILD_EARLY_EXPANSION)`.
- The Plus panel sources (`src/panel/`) are compiled with `-O2`: at the default optimisation `phase_line()` does
  not fit the 11.76 ms phase period (004 §3.3; the spike builds them with `-O2`, and even then the margin is
  ≈ 0.8 ms).
- The panel driver calls DMA and timer functions from an ISR. `src/panel/` checks the required options with
  `#error`, as `kiban_usb` does for its own: `CONFIG_GDMA_CTRL_FUNC_IN_IRAM`, `CONFIG_GDMA_ISR_HANDLER_IN_IRAM`,
  `CONFIG_GPTIMER_ISR_HANDLER_IN_IRAM`. A Plus product's `sdkconfig.defaults` needs those three,
  QIO flash, `CONFIG_SPIRAM_MEMTEST=n` against the bootloader's 9 s watchdog, and panic → reboot.
- IDF versions: the E-Ink 4 builds as today (bunko on 6.0.2); the Plus is built and tested with 6.1.1 only.

## 2. Sources and public headers

### 2.1 Layout

```
components/kiban/
  include/kiban/          public headers, one set (§2.3)
  src/                    drivers for chips both boards carry: i2c_dev, ioexp (TCA9555), sensors (BQ27220,
                          PCF8563, SC7A20H), charger (CX25601N), battery, battery_soc; front ends of keys and haptic
  src/board/eink4/        board.c, pins.h, epd.c, touch (CST816S), sdcard, audio, power, key and motor back ends
  src/board/eink4plus/    board.c, pins.h, touch (FT6336U), power, key and motor back ends
  src/panel/              Plus panel driver (004)
```

Drivers that look shared but hold board facts today, and how they split:

| Today | Board fact in it | Split |
|---|---|---|
| `keys.c` | POWER and the top key read as GPIOs | front end (debounce, events) shared; raw sampling per board (Plus: POWER is TCA P17, top key GPIO61) |
| `haptic.c` | motor on GPIO44 | per board (Plus: TCA P03) |
| `sdcard.c` | 1-bit bus, DAT3 on GPIO46 | per board |
| `battery_soc` | 1000 mAh, E-Ink 4 OCV curve and sleep draw | constants come from the board (Plus: 2000 mAh cell, 4.3 V full `[source]`) |
| `ioexp.c`, `touch.c` | 400 kHz hard-coded | take `kiban_board_i2c_hz()` |
| `sensors.c` `kiban_rtc_wake_after` | RTC INT reaches the power switch | on the Plus the RTC INT goes to TCA P16 `[source]`: it cannot power the board on; documented, behaviour in the power round |

### 2.2 One owner of the TCA9555

Today `ioexp.c` and the panel's `plus_power.c` each open the expander with their own handle and lock, and
`kiban_ioexp_set()` writes both ports. On the Plus that is a race (a motor pulse and a refresh can overwrite each
other's port-0 bits) and every write rewrites port 1 (P12, P13, P14).

**Rule:** `ioexp.c` owns the device handle and the lock. It offers an internal masked write of one port
(`kiban_ioexp_port_update(port, mask, value)`, one byte, read-modify-write under the lock). `plus_power.c`, the
Plus motor and the Plus board init use only that. Port 1 is never written on the Plus in the first round.

### 2.3 Board facts out of the public headers (B2)

Moved to `src/board/<board>/pins.h` (minor version 0.5.0):

| Header | Macros |
|---|---|
| `board.h` | `KIBAN_PIN_*` |
| `epd.h` | `KIBAN_EPD_PIN_*` |
| `ioexp.h` | the pin numbers `KIBAN_IOEXP_USB_MUX_SEL` … `KIBAN_IOEXP_ACCEL_INT` (register addresses stay) |
| `sdcard.h` | `KIBAN_SD_PIN_*` |
| `audio.h` | `KIBAN_AUDIO_PIN_*`, `KIBAN_AUDIO_UART_*` |
| `touch.h` | `KIBAN_TOUCH_ADDR` |
| `battery_soc.h` | `KIBAN_BATTERY_CAPACITY_MAH` → `kiban_board_battery_mah()` |

Users to update in the same change: `kiban_usb` (USB mux bit), `examples/probe` (power key, capacity), bunko
`bk_ui/battery.c` (capacity). The expander bits matter most: on the Plus, E-Ink 4's bit 1 (`PA_SWITCH`) is the
TPS65185 PWRUP line.

`epd.h` exists only on the E-Ink 4 and `panel.h` only on the Plus: each starts with
`#if defined(ESP_PLATFORM) && !CONFIG_KIBAN_BOARD_…` `#error`. The `ESP_PLATFORM` test keeps bunko's host tests,
which include `kiban/epd.h` without `sdkconfig.h`, building.

## 3. Functions per board, first round

| Header | E-Ink 4 | Plus, first round | Plus facts |
|---|---|---|---|
| `board.h` | as today | yes; `kiban_board_rail_set()` → `ESP_ERR_NOT_SUPPORTED` | I²C SDA 0 / SCL 1; TCA9555 0x20; expander INT GPIO2 |
| `ioexp.h` | as today | yes (§2.2) | |
| `keys.h` | as today | yes | VOL+ P10, VOL− P11, POWER P17 (low = pressed); top key GPIO61 (internal pull-up required); cover keys from touch at y = 1600, x = 100 / 200 / 300 |
| `touch.h` | CST816S | FT6336U; `kiban_touch_reset()`, `kiban_touch_sleep()` → `ESP_ERR_NOT_SUPPORTED` (P12 is shared; the vendor does the same `[source]`) | 0x38, INT GPIO5, portrait x 0–683, y 0–1215 |
| `sensors.h` | as today | yes | BQ27220 0x55, PCF8563 0x51, SC7A20H 0x19 |
| `charger.h` | as today | reads only (§4.3) | CX25601N 0x6B; stock VREG 4400 mV, ICHG 960 mA |
| `battery.h`, `battery_soc.h` | as today | yes | cell 424860-2000, 2000 mAh `[source]` |
| `haptic.h` | GPIO44 | yes | TCA P03, high = on |
| `panel.h` | no (004 §5.0) | yes | 004 |
| `epd.h` | yes | no | |
| `power.h` | as today | light sleep; `kiban_power_usb_poll()` from the charger's VBUS bit; `kiban_power_prepare()` stops the motor only; no deep sleep, no power-off (§4.5) | |
| `sdcard.h` | 1-bit | yes (since 2026-12-05, §8), raw access too (2026-12-06, USB drive mode) | SDMMC slot 0 through the IOMUX, 4-bit: CLK 24, CMD 25, D0–D3 20–23 `[source]` (= the S31's slot-0 IOMUX pins); internal pull-ups; no power-enable, card-detect or LDO line |
| `audio.h` | BT module | yes (`src/audio.c`, both boards) | same scheme `[source]`: I²S BCLK 42 / WS 43 / DOUT 44 / DIN 45, AT UART TX 39 / RX 38, amp enable P04, amp and BT on rail P14 |
| `kiban_usb` | as today | yes (2026-12-06, §8): high-speed OTG + UTMI PHY, port switched by GPIO36 (`kiban_board_usb_route_otg`) | the vendor runs the USB SD reader on the S31's high-speed UTMI port, switched by GPIO36 `[source]` |
| `light.h` (front light) | `kiban_light_present()` false, the rest `ESP_ERR_NOT_SUPPORTED` | yes (design/007): LEDC PWM, duty capped at the vendor's 10 %, off in `kiban_power_prepare()`, on restart and around light sleep; on, off and the two channels seen on the device `[measured]` 2026-12-08 | GPIO6 cool, GPIO7 warm (YX6016N EN / PWM, high = on) `[source]`, `[measured]` by eye; vendor caps duty at 10 % `[source]`, kept (user) |
| camera, 4G modem | — | not planned | |

"Later" means:

- Functions that return `esp_err_t` exist and return `ESP_ERR_NOT_SUPPORTED`, so a product builds unchanged.
  `kiban_usb` follows the same rule on the Plus instead of its `#error`.
- Functions that cannot report an error (`kiban_power_deep_sleep()` and `kiban_power_off_for()`, both noreturn;
  `kiban_sd_card()`, `kiban_sd_mount_point()`) are **not declared** on the Plus until
  their round. A product that calls them gets a compile error at exactly the place where it must choose what to do
  on the Plus. In bunko that is the sleep path (§5).

## 4. Plus bring-up

### 4.1 Order of `kiban_board_init()` on the Plus

1. Panel pins safe before anything else (`plus_pins_init_safe()`, 004 §4.4): XOE low first, then every bus pin an
   output, low. A reset in the middle of a refresh can leave the TPS65185 powered, since the expander keeps its
   outputs across resets.
2. GPIO36 high, level before direction: the USB-C port stays on USB-Serial/JTAG (research/005).
3. I²C master on SDA 0 / SCL 1.
4. TCA9555 with retries; output and configuration read first (boot info).
5. Port 0 only, one byte at a time, output level before direction:
   - P01 (PWRUP) and P00 (VCOM_CTRL) low, then P02 (WAKEUP) low: the rails are forced off (`plus_pwr_force_off`,
     004 §4.3);
   - P03 (motor) low;
   - **P05 on if it is off, never off** (§4.2).
6. The `esp_restart()` shutdown handler that forces the rails off (004 §4.4).
7. GPIO61 input with the internal pull-up.
8. Core 0 check (§4.4).
9. No charger writes (§4.3).
10. The front light: LEDC takes GPIO6 / GPIO7 and holds them low; its lock and restart handler (design/007). A
    failure is logged and leaves the light unusable, not the board.

### 4.2 Expander bits

| Bit | Function `[source]` | First round |
|---|---|---|
| P00–P02 | TPS65185 VCOM_CTRL, PWRUP, WAKEUP | the panel driver's (004) |
| P03 | motor | `haptic.h` |
| P04 | amp enable | low at every boot; switched by `audio.c` only |
| P05 | camera / screen rail | **turned on if off, never turned off.** The stock firmware drives it high at every boot (`VD/panel/epd_board_adapter.c:196-197`). After a real power cut the expander resets to all inputs, so a driver that never writes P05 would leave the panel dark at the next boot. After turning it on, wait the vendor's settle time (80 ms) before the first refresh. 004 §4.2 refers here. |
| P12 | touch / modem / camera reset | not touched |
| P13 | power-off pulse line | not touched (§4.5) |
| P14 | modem + BT + amp rail | not touched |

P12 and P14: the stock firmware also drives them high at every boot. After a real power cut they would be inputs
too. That case only arises once power-off exists, so it belongs to §4.5.

### 4.3 Charging (B4)

002 §2 enforces VREG ≤ 4200 mV at every `kiban_board_init()`. On the Plus the stock firmware sets 4400 mV and the
cell is likely a 4.4 V one (research/005); writing the charger is not allowed until the cell rating is known.

- `kiban_board_init()` behaves as `leave_charger = true`.
- In `charger.c`, `kiban_charger_apply()` and `kiban_charger_set_enabled()` return `ESP_ERR_NOT_SUPPORTED` on the
  Plus without any I²C traffic. So the battery's temperature and voltage gates cannot write either.
- `kiban_board_charger_ok()` stays `bool` and returns false; the log says why (read-only board). bunko's message
  "charging stays disabled" is wrong on the Plus (charging runs under the stock settings) and changes (§5).
- Two fixes found on the way, both boards: `charger.c` creates its lock lazily and assumes the first call is in
  board init (not true when board init skips the charger): create it once safely, as `i2c_dev.c` does.
  `battery.c` `charge_gates()` sets the two `*_blocked` fields before it returns when the policy is not in force.

### 4.4 Core 0

Under our bootloader, core 0 runs flash code at full speed without repair (research/005), so the spike's PMA repair
does not move into kiban (004 Q15). A unit with the stock bootloader would run core 0's flash code ≈ 200× slower
and miss the panel's phase period. Plus board init checks PMA entry 7 on core 0 and logs an error if no entry gives
cacheable execution over flash. Our bootloader is a prerequisite of a Plus build.

### 4.5 Sleep and power-off (B5)

On the Plus the power key is TCA P17, not a wake-capable GPIO, and the top key GPIO61 is not an RTC GPIO, so a
deep sleep with the power key as its wake (`kiban_power_deep_sleep()`, the E-Ink 4's) might never end. **No deep
sleep on the Plus in the first round** (§3).

Power-off instead, verified in the first round with the user present, on battery:

1. The stock firmware (still in `ota_0`): power off, then the power key powers it on. This shows the hardware path
   without our code.
2. Our app: the same pulse train on P13 (the E-Ink 4's `kiban_power_off()` does it on its P1.3; on the Plus the line
   idles **low**, not high `[source]` `VB/config.h:91`), then the power key. Cold boot after it: P05, P12, P14 as
   the stock firmware sets them.

**Passed 2026-12-05** (`examples/probe_s31`, details §8). `kiban_power_off()` exists on the Plus; P13 is written only
low at boot and by it. `kiban_power_off_for()` waits for the RTC wake to be checked on the Plus. bunko's sleep is a
power-off on both boards (bunko design/022): `kiban_power_off()` on the Plus, `kiban_power_off_for(0)` on the
E-Ink 4.

What a power-off test needs on this board (learned the hard way the same day, when the board was left unreachable
once and the stock app came up garbled once):

- The app under test has a key-only escape that needs no USB: probe_s31's guard task, VOL− + TOP held 3 s → boot
  partition `ota_0` (stock) and a **whole-chip RTC-watchdog reset**, after TOP (GPIO61, the BOOT strap) is released.
  A software restart (`esp_restart()`) into the stock app left it garbled and without touch; a watchdog or USB
  reset does not.
- A TOP tap reports state by buzz (1 = on, no VBUS; 2 = on, VBUS; none = off).
- USB attach after a battery boot is handled (`kiban_power_usb_poll()`, §8), otherwise the board is on but unseen.
- Boot evidence is kept across resets (an RTC-memory ring of the last boots with the expander state before init)
  and read before anything switches slots: a stock boot overwrites that RTC memory.
- Holding POWER 15 s cuts power in hardware; POWER 3 s then boots.

## 5. Products

bunko on the Plus needs, besides the display (004 §5.3):

- `bk_ui/display.c`: `panel.h` instead of `epd.h` (004 §5.0).
- `bk_ui/input.c`: the panel height from `bk_gfx` / the display layer, not `KIBAN_EPD_PORTRAIT_H` (800 would treat
  y 800–1215 on the Plus as off-panel cover-key taps).
- `bk_ui/battery.c`: `kiban_board_battery_mah()`.
- Sleep path: power-off once §4.5 passes; until then no sleep on the Plus.
- `main.c`: the charger message.
- `kiban_usb`: unchanged calls; on the Plus the drive mode runs on the high-speed port (§8).

Keys keep their names: the Plus has the same seven (POWER, top key as AI, VOL+, VOL−, cover LEFT / MIDDLE / RIGHT).
manabu stays an E-Ink 4 build.

002 §2 gets two Plus exceptions, both pointing here: Tasks (the panel worker task, 004 Q1) and Charging (§4.3).

## 6. Decisions

| # | Question | Decided (user, 2026-12-05) |
|---|---|---|
| B1 | How the board is chosen | Kconfig choice, default by target (§1) |
| B2 | Board facts out of the public headers (0.5.0) | Yes, the full list of §2.3 |
| B3 | Plus functions in the first round | §3 |
| B4 | Charging on the Plus | Read-only, enforced in `charger.c` (§4.3) |
| B5 | Sleep and power-off on the Plus | No deep sleep; power-off verified in the first round (§4.5) |
| B6 | P05 | Turned on if off, never off (§4.2) |
| B7 | `kiban_usb` on the Plus | Stub first; the USB SD reader with the SD round (done 2026-12-06, §8) |

## 7. Open items

- The cell's rated charge voltage (4.2 or 4.4 V).
- What P05 feeds (panel logic, the TPS65185 input, or only the camera).
- Which keys can wake the S31 from deep sleep, if any; whether the expander INT (GPIO2) can.
- Whether the Plus expander's port-1 inputs toggle on their own, as P1.2 does on the E-Ink 4 (002 §4 item 1).
- `plus_engine` allocates its LUT and worker on the first run and has no teardown: `panel.h` needs an init and a
  deinit (004 §2.1 rule: allocate at init). Also to define with `panel.h`: `kiban_panel_config_t`,
  `kiban_panel_stats_t`, and what `timeout_ms` means when a running waveform cannot be cancelled.

## 8. Round 1 as built

- Implemented as §1–§4, with these differences:
  - Plus I²C default 100 kHz (`KIBAN_BOARD_I2C_HZ_DEFAULT`): S1–S9 were validated at it.
  - `kiban_board_init()` calls `plus_pwr_init()` (rails forced off, the `esp_restart()` handler); `panel.h` does not
    call it again.
  - The Plus panel sources also need `esp_hal_i2s` (`hal/lcd_periph.h` includes `hal/i2s_ll.h`), and a Plus product
    sets `CONFIG_FREERTOS_HZ=1000` besides §1.2's list.
  - Only the capacity moved out of `battery_soc`; its OCV curve and sleep draw are still the E-Ink 4's.
  - Plus light sleep with `power_key` wakes on the expander INT (GPIO2), `[to-verify]` (§7).
  - The 0.5.0 version bump is not done yet.
- `panel.h` (004 §5.1) is implemented in `src/panel/panel.c` with the S4–S9 refresh and S8 recovery. Three kiban
  tasks: the phase worker, a refresh coordinator on the other core, and the frame conversion (002 §2 exception).
  - A submit's frame conversion (rotation and level map, 684 × 1216 px) runs on a third task, `plus_conv`, beside the
    thermistor read and the power-up, and is joined before the scan: the scan starts when both the rails and the
    target are ready, whichever came first. The frame is walked in strips of 128 portrait columns (both images are
    in PSRAM); after a run the glass and target images change places. A whole frame converts in 37.6 ms and the
    powered rails waited ~10 µs for it `[measured]` (bunko on the S31, 2026-12-10; 0 late in 24 refreshes).
  - A conversion not joined within 1 s fails its submit (`ESP_ERR_TIMEOUT`) but leaves the panel up: it is a bounded
    loop, so late, not stuck, and the next submit joins it before it touches the target. Seen once, in an install
    whose flash writes ran beside the refresh, before the flash guard (bunko 028 §4.5): the panel used to refuse
    every later submit until deinit + init, and the screen stayed as it was until the restart.
  - `kiban_panel_on_scanned()` calls the product when a run's last phase is on the glass, before the ~235 ms
    power-down: bunko makes its next page there, which beside the conversion took both twice their time.
- Checks:
  - Host tests 7/7. Builds: E-Ink 4 probe and bench (IDF 6.0.3), Plus probe and panel spike (IDF 6.1.1).
  - bunko for the E-Ink 4 builds against it with one change (`bk_ui/battery.c`: `kiban_board_battery_mah()`).
  - On the glass 2026-12-05 (`examples/probe_s31`, `panel`): init (internal −83 KB, PSRAM −1.25 MB); first submit =
    recovery + CLEAN, 2.86 s; GRAY 16-band ramp 0.96 s; FAST page 0.64 s; CLEAN / GRAY / FAST on a 340 × 400 region
    0.90 / 0.90 / 0.57 s; CLEAN white; deinit (PSRAM all back, internal −136 B `[to-verify]`: probably task memory
    freed later by the idle task), init again, recovery. Every refresh 0 late, 0 refused, 0 underruns, rails off.
    The user saw every step as intended: clean white after recovery, an even ramp, nothing outside the region
    changed.
- Power-off and cold boot, checked on the device 2026-12-05:
  - `kiban_power_off()` (P13 100 ms high / 100 ms low, idle low) cuts power **with USB attached** too: the USB device
    vanished < 1 s after the first pulse. POWER ~3 s boots it.
  - After the cut the expander comes up at its power-on default (output 0xffff, config 0xffff; reset reason
    power-on), i.e. every pin an input pulled high (TCA9555 internal 100 kΩ pull-ups, datasheet): P13 high, P04
    (amp enable) high. Board init now sets port 0 and 1 as the stock firmware does: P04 low, P05 on, P13 low at
    every boot, P12 / P14 high where not already high; read back output 0xf7e0 / config 0xe3c0 (the outputs as
    stock's 0x1420; the other latch bits belong to inputs).
  - Full battery cycle: USB out, POWER held 3 s → probe_s31's guard powers off; TOP tap: no buzz; POWER 3 s boots;
    TOP tap: 1 buzz; USB in → seen at once; the boot ring shows the power-on boot with the expander at 0xffff /
    0xffff.
  - USB attach after a battery boot: reproduced on the Plus (cable plugged later: no USB device, as on the E-Ink 4);
    fixed by the E-Ink 4's D+ pull-up override while VBUS is absent, polled once a second. The VBUS bit (CX25601N
    0x1F bit 7) reads as on the E-Ink 4: 0x00 with USB, set without. A whole-chip watchdog reset also brings USB
    back.
- SD card on the Plus (`src/board/eink4plus/sdcard.c`): SDMMC slot 0, 4-bit, internal pull-ups, FAT mount, never
  formats, transfers bounced through a 4 KiB internal-RAM buffer (the vendor keeps the SDMMC DMA off PSRAM on the
  S31) — facts from the vendor's `SdCardManager.cc` and IDF's S31 slot table. No rail is switched: the card needs none
  beyond what board init leaves on. `kiban_power_prepare()` unmounts it before a power-off. Raw access for USB drive
  mode returns `ESP_ERR_NOT_SUPPORTED` until that round.
- I2C corruption on the Plus, found and fixed 2026-12-05:
  - Symptoms (bunko reading a book from SD while refreshing): the expander's P05 (camera / screen rail) found **low**
    at boot (output read 0xf700 / 0xf707 before init) though no code clears it; SD reads failing (`0x107` / `0x108`)
    from the first refresh on and never recovering; "thermistor not read"; two panics (a store to address 0 inside
    the IDF I2C ISR; a corrupted return address in bunko's input task); once the board vanished from USB until a
    forced power cut. Reproduced on the earlier known-good build (A0: 4 boots, 21 refreshes: P05 low at boots 3 and
    4, 368 SD errors, 3 thermistor failures, 65 late slots).
  - Cause: ESP-IDF 6.1.1's `i2c_master` sets `contains_read` for a read and clears it only in the receive ISR
    (`i2c_master.c:292`, `:777`); a read that NACKs or times out leaves it set (the next transaction start and
    `i2c_master_probe` do not reset it), so a later transaction's ISR copies RX bytes through stale read state
    into whatever its operation list points at. With several tasks on the bus (input every 15 ms incl. a duplicate
    touch read, the guard every 50 ms, the panel's PWR_GOOD check every 11.8 ms phase, `i2c_master_probe` of the
    TPS per refresh) this corrupted TCA9555 read-modify-writes (P05 written low) and stacks.
  - Rules now in place:
    - every kiban I2C transfer goes through `kiban_i2c_xfer` (`src/i2c_dev.h`): one bus-wide lock; reads through a
      static bounce buffer copied out only on success; on the Plus, after any failed transfer, a 2 ms pause and a
      one-byte read of the TCA9555 that clears the stale state;
    - TCA9555 writes come from a shadow loaded once at boot by two pairs of reads that agree, never from a
      read-back; Plus guards: P05 / P12 / P14 never go from high to low, P13 goes high only from
      `kiban_power_off`, P00..P02 change only from the panel power, none of P00..P05 / P12..P14 is turned into an
      input (a refused write logs an error and writes nothing);
    - no `i2c_master_probe` in kiban's components: "TPS asleep" = WAKEUP low on the latch and P07 high (TCA reads
      only);
    - `kiban_panel_busy()`: products keep other I2C off the bus while a submit runs (bunko's guard does). The part
      that matters is `kiban_panel_bus_quiet()`: one run from its first check of the rails to the rails verified off
      (a FAST page: ≈ 0.55 s of the 0.65 s; the rest of a submit only computes). In it the panel reads the expander
      itself, once per 11.8 ms slot and in its power waits, and reads both input ports, so `kiban_keys_poll()`
      still gives POWER and the volume keys there without a transfer of its own (the top key is a GPIO); it does
      not read the touch controller there, whose contacts are counted on its INT line instead
      (`kiban_touch_contacts()`, research/005). The slot's check grew from one byte to two: `[measured]` 0 late
      slots, slot → ready max 11.0–11.08 ms of 11.77 ms, check max ≈ 0.62 ms (FAST, 25 °C);
      `kiban_keys_last_touch()` hands the touch report the key poll read to the product (one touch read per poll);
    - the window is binding in kiban, not a rule each product keeps: the public I2C calls (charger, gauge, RTC, IMU
      through `kiban_i2c_rd` / `wr` / `wr_buf` / `wr16`; `kiban_ioexp_read16` / `write16` / `set`) wait for its
      end first, before any kiban lock, bounded at 3.5 s, then transfer anyway (`kiban_i2c_quiet_wait`;
      counted in `kiban_i2c_stats_t.quiet_waits`, `quiet_wait_max_ms`, `quiet_overruns`). Not in `kiban_i2c_xfer`:
      a caller holding the expander's lock would stall the panel, which takes that lock in its window. The panel's
      own paths (`plus_power.c`, its rail guard, the shutdown handler, `kiban_power_prepare`'s forced rails-off),
      board init and the internal `ioexp_port.h` calls do not wait. A wait blocks its caller up to ≈ 2.9 s
      `[inference: the longest window]`. `kiban_touch_read` does not wait but returns `ESP_ERR_NOT_FINISHED` in the
      window (the key poll reads touch every 15 ms and would stall); a window opening between its check and its
      transfer still gets that one read;
    - the motor (P03) shares output port 0: `kiban_haptic_pulse` drops a pulse asked for while `kiban_panel_busy()`
      (`ESP_ERR_INVALID_STATE`, `kiban_haptic_dropped()`), and a submit that starts during a pulse waits for its off
      write before its window, up to 150 ms (a 120 ms deny pulse fits), then cuts the pulse short
      (`kiban_panel_stats_t.haptic_wait_ms`). An atomic on each side, stored then the other loaded: either the pulse
      sees the submit or the submit sees the pulse. A page turn's 40 ms tick can thus start the window up to 40 ms
      later;
    - bunko's Plus build sets `CONFIG_I2C_ISR_IRAM_SAFE` (static internal RAM +2.8 KB with the other changes).
    - Diagnostics kept: the expander's real outputs against the shadow once per submit; run markers in `panel.c`;
      bunko logs the expander outputs at the first SD error.
  - A2 on the device (same workload as A0, 4 boots incl. 3 restarts with the reader reopening, 52 refreshes: 8
    CLEAN incl. 4 recoveries, 44 FAST): **0 late slots**, ready max 11.58 ms of the 11.77 ms period, PWR_GOOD check
    max ≈ 0.6 ms (one 1.04 ms), expander 0xf7e0 at every boot, no shadow mismatch, no refused write, no SD error, no
    I2C error, no thermistor failure, no panic, no USB loss.
- I2C failures are logged and counted (2026-12-07, both boards): `kiban_i2c_xfer` logs a failed transfer with its
  `esp_err`, the device address, the lengths and the SDA / SCL levels read right after it, at the start of a run of
  failures and at most once a second during it, and logs the end of a run of two or more;
  `kiban_board_i2c_stats()` returns the counters (failures, timeouts, the current and the longest run with their
  durations, the last error, and the callers that gave up waiting for the bus lock). The lock's wait outlasts its
  longest hold: the caller's time-out + 100 ms on the E-Ink 4; + 150 ms on the Plus, whose failure path holds the
  bus for up to 2 ms + two 50 ms cleanser reads after the failed transfer. The TPS65185 and the Plus touch handles
  are known to the log (their failures name their address). The E-Ink 4's touch reads stay outside this path (they NACK while the controller
  idles, and use `i2c_master_transmit_receive` directly with a stack buffer).
  - Why: on the E-Ink 4 (ESP-IDF 6.0.3, bunko's heap-tracing build, Wi-Fi joined, a book open, 2026-12-06) one
    expander read ended with `I2C transaction timeout detected` (the hardware time-out event, not the 50 ms software
    one), then every transfer on the bus (the expander and the charger) failed at once for 2.0 s (26 key polls at
    80 ms) with nothing logged by `i2c_master` (a NACK is logged at debug level only), and then all worked again
    with nothing done. The error codes were not logged then.
  - Reproduction tried on the same build with the logging in (2026-12-07): 10 HTTPS downloads of 6 MB with page
    turns (24 s to 274 s each), 9 Wi-Fi join / leave rounds, traced heap dumps after the downloads, audio open /
    close: **0 failed transfers**. Cause not found; nothing changed in the transfer path. No recovery step is added
    on the E-Ink 4 (the Plus's cleanser read answers ESP-IDF 6.1.1's stale read state, which is not shown here; in
    6.0.3 a timed-out bus is reset and cleared by the next transaction, `i2c_master.c`, `s_i2c_transaction_start`).
    If it happens again the log line says which of NACK / time-out / stuck line it is.
  - Seen again with the logging in (E-Ink 4, 2026-12-10, idle on USB with the battery full and charging stopped by
    the voltage gate): runs of 2.02–2.05 s and 26–27 failed key polls each, `ESP_ERR_INVALID_RESPONSE` after one
    `I2C transaction timeout detected`, SCL read low at the first failure and 1 s into the run, high again at its end
    (SDA high throughout); the charger's read fails in the same runs. So it is a held clock line with a fixed 2 s
    release, not a NACK. Counts `[measured]`, one unit, bunko at 0.3.13 plus the UI wake-up: a trial build with a
    GPIO interrupt on the panel's BUSY pin (not kept) 5 runs in 15 min; the build without it 0 runs in its first
    20 min after a restart, then 7 runs in the next 64 min (two of them 16 s apart). The trial build is therefore
    not the cause. Earlier idle recordings of this unit (before kiban v0.6.1's voltage gate) show none
    `[measured, the session's logs]`; whether the gate's stopped-charging state, the full battery or the USB host
    matters is not known. Cause still open; no recovery step added.
  - Read against the BQ27220's documents (2026-12-19; datasheet SLUSCB7A §7.3.1.2–7.3.1.4, TRM SLUUBD4A §3.7,
    §5.1.2, §5.5.2, §5.9.54–55, §6.3, §8.2.2 `[source]`, TI's HTML viewer): the gauge's I2C engine "releases both
    SDA and SCL if the I2C bus is held low for 2 seconds"; in SLEEP "a short ≤ 100-µs clock stretch occurs on all
    I2C traffic", addressed to the gauge or not (in NORMAL ≤ 4 ms, only in its own packets); SLEEP is entered by
    itself when Current() is below Sleep Current with Operation Config A [SLEEP] set (default 1), the gauge then
    measuring every 20 s; BatteryStatus() bit 12 is SLEEP. Packets to the gauge need 66 µs of free bus between
    them, 1-byte writes above 100 kHz, and standard commands at most twice a second. On the unit
    (bunko 0.3.22's start on USB, the cell at 4.15 V, 0 mA): BatteryStatus `0x5268` =
    OCVCOMP, SLEEP, FC, TCA, OCVGD, BATTPRES `[measured]`; three more runs that day in the first 315 s of a console
    session (2,022–2,042 ms each, the first failure an expander read), none in the 6 min after, none of them at the
    minute's battery poll. So the 2 s is the gauge's own figure and the gauge was in SLEEP, the one mode in which it
    holds the clock in other devices' packets; **the gauge holding SCL until its own time-out is the likely
    mechanism** `[inference]`: no run has been recorded with the SLEEP bit read at its start, none with the gauge
    out of SLEEP for comparison, and what makes a ≤ 100 µs stretch become a held line is not known. The bus runs at
    400 kHz with the driver's default SCL time-out (`board/eink4/board.c`). Sleep Current's default was not found.
  - The gauge's SLEEP bit beside the runs (2026-12-19, bunko 0.3.22, 30 min idle at the library on USB, the cell
    at 4.15 V and 0 mA with charging enabled: the voltage gate does not act below 4250 mV and logged nothing in
    this start, so it is the charger that is idle; the console's `pwr mark` every 30 s and right after a run) `[measured]`:
    BatteryStatus `0x5268` (SLEEP set), 4149 mV and 0 mA in all 61 readings that answered; four runs (2,022–2,042 ms,
    28–31 failures each; 82 s, 507 s and 1,025 s apart), the reading 0.15–0.25 s after each run's end the same
    `0x5268`; a gauge read inside a run fails like every other transfer. Eight runs (226 failed transfers) in the 61 min since that start,
    most of it without a console command. So every run seen was with the gauge in SLEEP, and this state has no
    reading out of SLEEP to set against it: the comparison (the gauge kept out of SLEEP by a load, on battery, the
    counters read after the cable is back) has not been run. The gauge is read four commands in a row once a
    minute (`kiban_gauge_read_basic`), above the documents' two standard commands a second; the runs do not fall
    on those reads.
  - **On battery, the gauge out of SLEEP, it still occurs** (2026-12-19, the same start; bunko's `pwr plan 20 0 3`,
    the cable out for 34 min: 20 min at the library, then a book open, the gauge sampled every 10 s to the card)
    `[measured]`: BatteryStatus `0x4268` / `0x4269` at the marks (SLEEP clear), −39 to −40 mA throughout; the
    failure count went from 279 to 307, one run of 28, and one sample failed, 6.7 min into the book phase with
    −39 mA before and after it. So SLEEP is not needed for a run, and "the gauge's ≤ 100 µs stretch in other
    devices' packets" does not explain this one. The rate may differ: 1 run in 34 min here against 8 in 61 min in
    SLEEP on USB (about 4.5 expected in 34 min at that rate; one sample each, not a finding). What stays: the 2 s
    is the BQ27220's documented bus time-out `[source]`, and which device holds SCL is still not shown.
  - **With no gauge command on the bus, it still occurs** (2026-12-19/20; a build of bunko 0.3.22 against this
    tree with a switch in `g16()` that is not in the tree: every gauge command refused before the bus, or held
    to at least 550 ms after the one before it; the unit idle at the library on USB, full, 0 mA; four phases of
    40 min in one start, the failure counter read once a minute through the console) `[measured]`:

    | Phase | Gauge reads | Runs | Failed transfers |
    |---|---|---|---|
    | 1 | none (40 polls refused, no reading logged) | 11 | 295 |
    | 2 | as built | 6 | 158 |
    | 3 | 550 ms apart (40 readings logged) | 3 | 80 |
    | 4 | as built | 8 | 213 |

    All 28 runs began with a time-out on an expander (`0x20`) read, 26–27 failures each. So reading the gauge
    is not what starts a run. The runs cluster (phase 2: six in its first 14 min, none in the next 26), so 3
    with the reads spaced against 6 and 8 as built is not a finding. A gauge that is never addressed can still
    hold SCL (its engine follows every packet on the bus) `[inference]`, so this does not clear the gauge as the
    holder.
  - **At 100 kHz it did not occur in 80 min** (2026-12-20; the same build with the bus speed set to 100,000 Hz
    in `board/eink4/board.c`, not in the tree; the same state: idle at the library on USB, full, 0 mA, gauge
    reads as built, the counter read once a minute) `[measured]`: 0 failed transfers, no time-out line, 80
    battery readings. At 400 kHz the four 40-min phases above had 11, 6, 3 and 8 runs (28 in 160 min). One
    start, 80 min, the speed not measured on the wire; on battery at 400 kHz 34 min held one run. So the bus
    speed, or the edge timing that goes with it on the internal pull-ups, takes part in it `[inference]`; the
    BQ27220's documents ask for single-byte writes and 66 µs between its packets above 100 kHz `[source]`.
    The tree still runs this board at 400 kHz. Not tried: 100 kHz over days of use and on battery, a probe on
    SCL, external pull-ups.
- USB drive mode on the Plus (2026-12-06): `kiban_usb` runs TinyUSB mass storage on the S31's high-speed OTG controller
  with its UTMI PHY (TinyUSB sets it up; esp_tinyusb 2.4.0 supports the S31), full- and high-speed configuration
  descriptors (MSC endpoints 64 / 512 B); the USB-C port is switched by GPIO36 through `kiban_board_usb_route_otg()`
  (new board call; `kiban_board_usb_on_esp()` is always true on the Plus). Order and delays follow the vendor firmware
  `[source]`: install, soft disconnect, 250 ms, GPIO36 low, 100 ms, connect; stop: disconnect, 200 ms drain,
  uninstall, 150 ms, the card back (raw close, remount), then USB-Serial/JTAG (bus clock on, pad off, GPIO36 high,
  250 ms, PHY defaults, pad on, 100 ms) on every path. `kiban_sd_raw_open/close` on the Plus use the mount's host
  configuration (internal bounce buffer). On the device: the Mac saw "E-Ink 4 Plus SD card" at 480 Mb/s about 2 s
  after the start, the 15.7 GB FAT32 volume mounted; `diskutil eject` ended drive mode and the console came back about
  2 s later; after a reset the card mounted and listed as before.

