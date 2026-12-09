# 005 Metalio E-Ink 4 Plus: first look

Status: 2026-12-04. Read-only probe of a stock unit over USB, then the panel spike (S1–S3) from `ota_1`, then our
own bootloader at `0x2000` (see "Bootloader and recovery"). The stock app in `ota_0`, the partition table and NVS
are untouched; otadata changed only through `otatool.py switch_ota_partition`.

## Chip and memory [measured, esptool 5.7.0]

| Item | Value |
|---|---|
| Chip | ESP32-S31NRV16, revision v0.0 |
| Features (eFuse) | Wi-Fi 6, BT 5.4 (LE), IEEE 802.15.4, dual core + LP core, 300 MHz, embedded PSRAM 16 MB |
| Crystal | 40 MHz |
| USB | native USB-Serial/JTAG (appears as `usbmodem`), no bridge chip |
| Flash | 16 MB, JEDEC manufacturer 0x85, device 0x2018 |
| Full read | 16 MB in 69.7 s (1.9 Mbit/s), two reads identical |

The USB port did not enumerate at first and did after the user retried (cable or standby; cause not isolated).

## Stock firmware layout [measured, from the flash image]

- Second-stage bootloader at **0x2000** (not 0x0), built with ESP-IDF `v6.1-dirty`; its strings name a
  primary and a recovery bootloader, and contain the app-rollback messages.
- Partition table at 0x8000:

| Name | Type | Offset | Size |
|---|---|---|---|
| nvs | data/nvs | 0x9000 | 16K |
| otadata | data/ota | 0xd000 | 8K |
| phy_init | data/phy | 0xf000 | 4K |
| model | data/spiffs | 0x10000 | 400K |
| ota_0 | app | 0x80000 | 5M |
| ota_1 | app | 0x580000 | 5M |
| resources | data/spiffs | 0xa80000 | 400K |
| font_data | data/0x40 | 0xae4000 | 5M |
| coredump | data/coredump | 0xfe4000 | 64K |

- otadata: one record, seq 1, state 2 (valid), so ota_0 runs. ota_1 is empty.
- ota_0: project `Metalio-E-Ink4-Plus`, app version 2.0.79, built 2026-11-11, ESP-IDF `v6.1-dirty`, hash valid.

## Stock runtime figures [measured, the stock firmware's own monitor log]

- Internal RAM free 87 KB, lowest 35 KB, largest block 42 KB; DMA-capable free 56 KB, lowest 4 KB.
- PSRAM free 12.9 MB.
- CPU idle load 3–4 % / 10 % (core 0 / core 1).
- Battery 70 %, 4.04 V, charging over USB.

Internal SRAM is the tight resource on this chip under the stock firmware; the parallel panel driver's DMA
buffers must be budgeted against it.

## Next

1. Make ROM download mode by keys from a powered-off device repeatable (see "Bootloader and recovery").
2. Port `examples/probe` to `esp32s31` (ESP-IDF 6.1.1): I²C scan, TCA9555, charger, gauge, RTC, touch.
3. Parallel panel: S1–S9 passed (first light, geometry, modes and region, gray calibration, abort and recovery, soak; design/004 §7); no panel API yet.

## Probe on the device [measured, `examples/probe_s31`, 2026-12-04]

The probe runs from ota_1 under the stock bootloader (stock app in ota_0 untouched; back with
`otatool.py switch_ota_partition --slot 0`). The boot-time PSRAM test of 16 MB outran the stock bootloader's 9 s
watchdog (reset every 8.75 s, saved PC in `s_test_psram`), so `CONFIG_SPIRAM_MEMTEST=n`.

- Memory under the probe: internal free 443 KB (largest 368 KB), DMA-capable 411 KB, PSRAM 16 MB at 200 MHz.
  The 87 KB seen under the stock firmware is its own use, not the chip's limit.
- I²C (SDA 0 / SCL 1): 0x19 SC7A20H (WHO_AM_I 0x11), 0x20 TCA9555, 0x38 FT6336U, 0x51 PCF8563, 0x55 BQ27220,
  0x6B CX25601N. TPS65185 (0x68) silent while WAKEUP is low, as expected.
- TCA9555 as the stock firmware leaves it: output 0x1420 (P05 camera/screen rail on, P12 touch/4G reset high,
  P14 4G/BT/amp rail on), config 0xe3c0 (inputs P06, P07, P10, P11, P15, P16, P17), polarity 0.
- Charger as the stock firmware sets it: VREG **4400 mV**, ICHG **960 mA** (regs 0x02–0x05 = 00 03 c0 0d).
  The vendor's discharge curve is for a "424860-2000" cell with full at 4300 mV, i.e. a 4.4 V cell is likely.
- Gauge: design capacity reads 3000 mAh (default, unconfigured; the cell is 2000 mAh) as on the E-Ink 4, so its
  % is not usable. 4166 mV, +872 mA, 32 °C during the probe.
- RTC: VL (clock integrity) bit set, never set.
- Keys: volume + = P10, volume − = P11, power = P17, all low while pressed. The top key is GPIO61 (strapping pin),
  low while pressed, **no board pull-up**: it needs the internal pull-up, otherwise it reads 0 always.
- Touch FT6336U: chip id 0x64, firmware 0x04. Coordinates are portrait, x 0–683, y 0–1215 (a corner tap gave
  621, 1215). The three bezel keys report fixed points at y = 1600: left x = 100, middle x = 200, right x = 300.
- Touch INT (GPIO5) and the report after a lift (2026-12-09, by hand during page turns, 54 refreshes with a touch)
  `[measured]`: INT falls at every report while a finger is down, under 12 ms apart (668 of 668 gaps inside
  contacts), and is never seen low by a 15 ms poll; between two contacts the gaps were 45 ms and more (1 in 45–60,
  2 in 60–100, 43 over 100). A read after the finger has lifted answers with fingers 0, event 1 (lift) and the last
  contact's coordinates, on the panel and on the bezel keys alike. So contacts can be counted without I2C and the
  last one's place read afterwards (`kiban_touch_contacts()`).
- Motor on P03 (high = on) works.
- Download mode by keys not confirmed: the stock "power off" is a standby, not a power cut, so the strapping
  pin is not sampled.

## Panel power and CPU facts from the panel spike [measured, `examples/panel_spike_s31`, 2026-12-04]

Details and sequences in design/004 §1.3, §3.3, §4. Datasheet: TI TPS65185 SLVSAQ8G (Sep 2017).

- **Core 0 runs flash code uncached under the stock bootloader.** A 10k-iteration register loop in flash took
  21,011 µs on core 0 and 95 µs on core 1 (the same loop in IRAM: 94 µs on both). The cycle counter runs at
  320 MHz on both cores and masking interrupts changes nothing. Cause: core 0's PMA entries are all locked (L bit)
  before the app runs and entry 7 is a NAPOT region over PSRAM (`0x50000000`, 64 MB, RWX), while IDF 6.1.1 puts
  "TOR up to `0x44000000`, RX" there (`esp_hw_support/port/esp32s31/cpu_region_protect.c`) and gets it on core 1,
  which the app configures itself. The app cannot rewrite locked entries, so on core 0 no entry matches flash
  (`0x40000000`–`0x44000000`). That the stock bootloader (IDF v6.1-dirty) set them is `[inference]`. Entry 15 is
  unused and unlocked on both cores; programming it on core 0 as NAPOT over the flash window, RX, cacheable,
  unlocked brings core 0 to 96 µs. Everything that runs from flash on core 0 was affected before the repair,
  including the I²C driver (one register read took ≈ 3 ms instead of 0.45 ms). The repair lives in
  `examples/panel_spike_s31` only and is now a no-op: under our bootloader core 0's entry 7 is IDF 6.1.1's
  "TOR up to `0x44000000`, RX" and the flash loop takes 101 µs on core 0 before any repair (97 µs after app start,
  99 µs on core 1).
- CPU clock: 320 MHz, IDF 6.1.1's default for the S31 and also the vendor firmware's setting (its `sdkconfig`); the
  eFuse feature list above says 300 MHz.
- I²C (IDF 6.1.1 `i2c_master`, after the repair): one TCA9555 register read 0.45 ms at 100 kHz, 0.15 ms at 400 kHz.
- TPS65185: REVID 0x65 (TPS65185 1p2). Answers only while WAKEUP (TCA P02) is high. Power-up values in STANDBY:
  `00:00 01:00 02:03 03:7d 04:00 05:7f 06:fe 07:00 08:00 09:e4 0a:55 0b:1e 0c:e0 0d:20 0e:78 0f:00 10:65`
  (VCOM −1.25 V, ±15 V; VCOM2 reads 0x00 and INT_EN2 0xFE where the datasheet's reset values say 0x04 and 0xFF).
- A thermistor is fitted on the TPS65185: 24 °C while the BQ27220 read 26 °C.
- PWR_GOOD (TCA P07) reads 1 while the TPS sleeps and 0 in STANDBY; it is only meaningful while WAKEUP is high.
- Rails with XOE low: P07 high 33.4 ms after PWRUP; P07 low ≈ 4 ms after PWRUP falls; all rails off after ≈ 182 ms.
- TCA9555 outputs and configuration persist across ESP resets (system software reset, esptool reset into download
  mode, USB reset): WAKEUP left high stayed high.
- Not touched in any test: P05 (stayed on), P12, P13, P14, the charger, VCOM2 bits 7..1.

## Bootloader and recovery [measured, 2026-12-04]

- eFuse (read-only `espefuse summary`): `RECOVERY_BOOTLOADER_FLASH_SECTOR` 0, `BOOTLOADER_ANTI_ROLLBACK_EN` 0,
  `SECURE_VERSION` 0, `SECURE_BOOT_EN` 0, `DIS_DOWNLOAD_MODE` 0, `DIS_USB_JTAG` 0, `DIS_USB_OTG_DOWNLOAD_MODE` 0.
- The bootloader at `0x2000` is ours: ESP-IDF 6.1.1, 21,536 bytes (limit `0x6000`), QIO / 80 MHz / 16 MB (stock is
  DIO; QIO since 2026-12-05, research/007 §7), 9 s watchdog, no app rollback, no anti-rollback, and
  `CONFIG_BOOTLOADER_REGION_PROTECTION_ENABLE=n`.
  - Why that option: the stock app (built with the vendor's IDF 6.1) programs only PMA entry 7 at start-up, and
    zeroes it first (`csrwi 0xbc7, 0` / `csrwi 0xbd7, 0`, found in the stock image). An IDF 6.1.1 bootloader with
    region protection leaves entry 8 as "TOR up to `0x50000000`, no access"; once entry 7's address is zeroed,
    entry 8 covers `0`–`0x50000000`, including flash, and the next fetch faults. `[source + stock image; not run]`
  - The stock bootloader locked entry 7 as a PSRAM window on core 0, which is what made core 0 run flash code
    uncached under IDF 6.1.1 apps (above). IDF 6.1.1's own bootloader never locks PMA entries.
- Verified under our bootloader: the stock app boots and works (screen, touch, keys checked by the user); our app
  in `ota_1` boots with core 0 at full speed. Rollback: write the stock bootloader's 24 KB (kept outside this repo
  with its SHA-256) back to `0x2000`; done once, read back identical.
- ROM download mode:
  - After a power cut the ROM in download mode enumerates on USB-Serial/JTAG (303A:1001), not on the OTG port.
  - An RTS hard reset (`esptool --after hard-reset`) keeps the chip in download mode (`waiting for download`);
    `--after watchdog-reset` leaves it and boots the app.
  - **By keys, from a powered-off device: repeatable, 3 of 3 on 2026-12-06** (USB attached; board on kiban table
    v2 with bunko): (1) power off (bunko's sleep = `kiban_power_off()`, a real cut); (2) hold the top key (GPIO61,
    the BOOT strap); (3) still holding it, press POWER ~3 s and release POWER; (4) keep the top key 2 s more, release.
    No boot buzz, the screen keeps the sleep image; USB enumerates as 303A:1001 and
    `esptool --no-stub --before no-reset --after no-reset chip-id` answers from the ROM without any reset — the proof
    that the ROM is in download mode. Leaving it: `--before no-reset --after watchdog-reset`, **only after the top
    key is released** (a reset while it is held re-enters download mode). Earlier (stock firmware, its "off" not a
    real cut) ~16 minutes of attempts had failed.
  - While USB is attached and the chip sits in ROM, a 3 s power-key press does nothing.
- USB on the console:
  - The single USB-C port is switched by GPIO36 (ANA_SW): high = USB-Serial/JTAG, low = the OTG/HS PHY (vendor
    firmware); the vendor app drives it high at boot, which re-enumerates USB once at ≈ 1.9 s.
  - Opening the console on macOS resets the chip. A reader that reconnects after that re-enumeration resets the
    stock app again every ≈ 2 s; open once and do not reconnect.
