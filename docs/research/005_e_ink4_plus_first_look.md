# 005 Metalio E-Ink 4 Plus: first look

Status: 2026-12-04, read-only probe of a stock unit over USB. Nothing written to flash.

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

1. Confirm the recovery path (ROM download mode by keys) before writing anything.
2. Port `examples/probe` to `esp32s31` (ESP-IDF 6.1.1): I²C scan, TCA9555, charger, gauge, RTC, touch.
3. Parallel panel spike (own driver; EPDiy only as a reference).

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
- Motor on P03 (high = on) works.
- Download mode by keys not confirmed: the stock "power off" is a standby, not a power cut, so the strapping
  pin is not sampled.
