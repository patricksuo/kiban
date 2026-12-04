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
