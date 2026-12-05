# 006 · Partition table for the E-Ink 4 Plus

Status: draft, 2026-12-05, for discussion. Nothing is written to a device. Counterpart of design/003 (the E-Ink 4's
table) for bunko design/021 stage 2. Decisions marked **Default** wait for the user.

## 0. Why

bunko's stage 1 on the Plus keeps its settings in RAM and its two UI font packs inside the app image, because the
stock table has neither a product NVS nor asset slots, and the stock `nvs` must never be opened by a product (002 §2,
bunko 021 D2). Stage 2 gives the Plus its own table: a product NVS, asset slots, and an app slot sized for bunko.

## 1. Constraints

| Constraint | Source |
|---|---|
| Our bootloader (IDF 6.1.1, QIO) at `0x2000` reads the table at `0x8000` and boots the slot `otadata` selects; no app rollback | research/005 "Bootloader and recovery" |
| Never write the stock `nvs` (vendor Wi-Fi credentials, device identity; the stock app also keeps its PHY calibration there) | 002 §2; `[source]` vendor `sdkconfig`: `CONFIG_ESP_WIFI_NVS_ENABLED=y`, `CONFIG_ESP_PHY_CALIBRATION_AND_DATA_STORAGE=y` |
| While the stock app is the escape (bunko's VOL− + TOP → `ota_0`, bunko 021 §11), it must keep working: every partition it opens must keep its label, type and offset | bunko `guard_plus.c`; §2.2 below |
| The stock app image fills `ota_0`: 0x4F9434 B (≈ 4.97 MB) of the 5 MB slot | `[measured]` `esptool image-info` on the backup's `ota_0` (segment 5 ends at file offset 0x4F9434) |
| Recovery: USB is reachable while any app runs (esptool auto-reset); ROM download by keys from power-off is not repeatable; the full 16 MB backup exists | research/005; `ebook/vendor/metalio-plus-stock/` (`full-16MB-20261204.bin`, SHA-256 `d0903b23…` in `SHA256SUMS`) |
| Large data (books, reading fonts) lives on the SD card; the UI must draw without a card | bunko 021 §6, design/003 §1 |

## 2. Stock layout

### 2.1 Table and contents

The table decoded from `pt.bin` (3,072 B, identical to the backup at `0x8000`) with `gen_esp32part.py`, and how much
of each region holds data in the backup (`[measured]`, last non-0xFF byte, 4 KiB sectors not erased):

| Name | Type / subtype | Offset | Size | In use in the backup |
|---|---|---|---|---|
| nvs | data / nvs | 0x9000 | 16K | 1 sector |
| otadata | data / ota | 0xd000 | 8K | 1 sector |
| phy_init | data / phy | 0xf000 | 4K | erased |
| model | data / spiffs | 0x10000 | 400K | erased |
| *(not in the table)* | | 0x74000 | 48K | erased |
| ota_0 | app / ota_0 | 0x80000 | 5M | 5,093 KiB (the stock app, 2.0.79) |
| ota_1 | app / ota_1 | 0x580000 | 5M | erased in the backup (now: our test apps) |
| resources | data / spiffs | 0xa80000 | 400K | 296 KiB |
| font_data | data / 0x40 | 0xae4000 | 5M | 4,868 KiB |
| coredump | data / coredump | 0xfe4000 | 64K | erased |
| *(not in the table)* | | 0xff4000 | 48K | erased |

The vendor's `partitions/16m.csv` is the same table `[source]`.

### 2.2 What the stock app opens `[source]` vendor tree (facts only)

| Partition | How | Needed for |
|---|---|---|
| `nvs` | `nvs_flash_init()` (default label) | settings, Wi-Fi, PHY calibration |
| `otadata`, `ota_0`, `ota_1` | `esp_ota_get_next_update_partition()` in `main/infra/ota/firmware_image.cc:92,258` | its own firmware update: **it writes the other app slot, i.e. `ota_1`** |
| `resources` | by label: `lv_adapter_epdiy.cc:676` (`mmap_assets`), `resources_upgrade.cc:133` | images |
| `font_data` | by label: `font_loader.h:30`, `epd_font24.h:18` | all UI text |
| `coredump` | by subtype: `sd_log_writer.cc:191`; `CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=y` | crash dumps |
| `model` | **not opened** (no reference; `board.cc` only lists every partition in a diagnostics JSON) | — |
| `phy_init` | not used (`CONFIG_ESP_PHY_INIT_DATA_IN_PARTITION` not set) | — |

So with the stock app kept as the escape, the free room is: all of `ota_1` (5 MiB), `model` (400 KiB), the two
48 KiB gaps. `ota_0`, `resources` and `font_data` are full of the stock app's data and cannot shrink (font_data has
252 KiB spare; the app needs its whole slot).

## 3. What bunko needs

| Item | Size | Source |
|---|---|---|
| App without the embedded UI packs | ≈ 2.31 MB (0x463a50 with packs − 2,181,196 B of packs) | `[measured]` bunko build-plus 2026-12-05; bunko 021 §11 |
| UI packs, today's sizes (24 + 32 px, 2-bit) | 2,130 KiB image + 4 KiB slot record | design/003 §6 |
| UI packs at the Plus sizes of bunko 021 D6 (30 + 40 px, 2-bit) | ≈ 3.4 MB `[inference]`: glyph area ∝ size², 0.98 MB × (30/24)² + 1.2 MB × (40/32)² | — |
| … with 4-bit coverage (bunko 021 D3, later) | ≈ 2 × that `[inference]` | — |
| Product NVS | 192 KiB on the E-Ink 4 | design/003 §3 |
| Two asset slots (A/B, power-loss-safe updates) and two app slots (OTA) | as the E-Ink 4 | design/003 §6 |

## 4. Options

### A. Keep the stock app; bunko lives in `ota_1` and `model`

The stock partitions keep their labels, types and offsets byte-for-byte; `ota_1` shrinks to bunko's app and an asset
slot takes the rest of its old 5 MiB; the unused `model` area becomes the product NVS.

- One bunko app slot: no A/B OTA for bunko (its other slot is the stock app). Updates over USB.
- One asset slot: today's 24/32 px packs fit with 42 KiB to spare; **the Plus-size packs (D6) do not fit**, nor
  4-bit packs.
- The escape keeps working, and the stock app keeps all its data.
- Hazard: the stock app's own firmware update writes `ota_1` (§2.2): run from the escape, it would erase bunko (and,
  with `ota_1` now 2.9 MiB, fail on its ≈ 5 MB image). Never start the stock firmware's update while bunko is installed.

### B. Shrink stock data partitions

`font_data` (4,868 KiB of 5 MiB used), `resources` (296 of 400 KiB) and `ota_0` (4.97 of 5 MiB) are full. Moving or
cutting them breaks the stock app's text or images, which defeats the escape. Gain without breaking: ≈ 0.3 MiB.
**Not viable.**

### C. Give up the stock app as the escape: the E-Ink 4's table v2

The stock `nvs` stays where it is, byte-for-byte, with an inert subtype (`vendor_nvs`); everything else is bunko's,
as on the E-Ink 4. The stock `ota_0`, `resources` and `font_data` are overwritten (they are in the backup).

- Two 4.5 MiB app slots (A/B OTA, rollback by the other slot), two asset slots of 3,424 KiB.
- The same CSV as the E-Ink 4 (`partitions/kiban_16mb_v2.csv`): one table for both boards.
- Plus-size 2-bit packs (≈ 3.4 MB) fill a 3,420 KiB slot almost exactly; 4-bit packs do not fit. A Plus-specific split
  (e.g. 3.5 MiB apps, ≈ 4.4 MiB asset slots) would fit the 2-bit Plus packs with room, not the 4-bit ones.
- The escape changes: VOL− + TOP would switch to bunko's other slot (the previous version); back to stock = restoring
  the backup over USB (ROM download via esptool while an app runs, or after a forced power-off with USB plugged in).

### Recommendation

**Default: A now, C later.** A is the smallest change that ends stage 1's RAM-only settings and embedded packs while
the stock app is still the safety net during bring-up. C comes when bunko runs well on the Plus and the user accepts
losing the stock app; it is also the point where Plus-size or 4-bit UI packs become possible. The pack size question
(bunko 021 D3 / D6) therefore decides how soon C is needed (§7, P1).

## 5. Table A

```
# kiban partition table for the E-Ink 4 Plus, plus_16mb_a1 (16 MB): the stock app kept in ota_0 as the escape.
# Every stock partition the stock app opens keeps its label, type, subtype and offset (design/006 §2.2).
# Name,      Type, SubType,  Offset,   Size
nvs,         data, nvs,      0x9000,   16K      # STOCK, never opened by a product
otadata,     data, ota,      0xd000,   8K
phy_init,    data, phy,      0xf000,   4K
bk_nvs,      data, nvs,      0x10000,  192K     # product NVS, in the stock "model" area (unused, erased)
ota_0,       app,  ota_0,    0x80000,  5M       # STOCK app (the escape)
ota_1,       app,  ota_1,    0x580000, 2944K    # bunko
assets_a,    data, 0x40,     0x860000, 2176K    # bunko UI packs: 4 KiB slot record + image (design/003 §6.1)
resources,   data, spiffs,   0xa80000, 400K     # STOCK
font_data,   data, 0x40,     0xae4000, 5M       # STOCK
coredump,    data, coredump, 0xfe4000, 64K      # shared (one coredump partition per table)
```

| Region | Size | Today | Room |
|---|---|---|---|
| `ota_1` (bunko) | 2,944 KiB | ≈ 2,256 KiB without packs `[inference from §3]` | ≈ 690 KiB (≈ 30 %) |
| `assets_a` | 2,176 KiB (4 + 2,172) | 2,130 KiB | 42 KiB: no larger packs |
| `bk_nvs` | 192 KiB | settings, Wi-Fi | as the E-Ink 4 |
| free | 0x40000–0x80000 (256 KiB), 0xff4000–0x1000000 (48 KiB) | — | not assigned |

Notes:
- The product NVS is called `bk_nvs`, not `nvs`: the stock app calls `nvs_flash_init()` on the label `nvs`, so the
  stock `nvs` keeps that label in table A. bunko's `bk_settings` opens `bk_nvs` on the Plus (its E-Ink 4 build keeps
  `nvs`, which there is the product's).
- `bk_nvs` covers the start of the old `model` area, which is erased in the backup: NVS sees an empty partition, no
  first-use erase.
- `ota_1` keeps index 1, so `otadata` needs no change.
- `coredump` is shared: the last crash of either app lands there; the stock app's log writer may read a bunko dump.
- One asset slot: bunko's chooser takes the single slot (`bk_uifont_esp.c:144` tries `assets_a` and `assets_b`; a
  missing `assets_b` means no record) `[source]`. Asset updates over Wi-Fi need a second slot: on table A packs are
  written over USB only.

## 6. Switching a device to table A (one-time, over USB)

Preconditions:
- USB attached; bunko's stage 1 escape checked on this unit; the backup's SHA-256 matches `SHA256SUMS`.
- **Read** (no write) the current `0x8000` sector and the stock `nvs` (`0x9000`, 16 KiB) into the session directory.
  The table must equal `pt.bin`. The `nvs` read is the reference for the check in step 5: the stock app changes its
  `nvs` whenever it runs, so the 2026-12-04 backup is not the reference.
- bunko built for table A: settings on `bk_nvs`, UI packs read from `assets_a`, not embedded. Check that its
  `partition-table.bin` decodes to §5. The asset slot image (record `seq` 1 + image) is built the same way as for the
  E-Ink 4.

Steps:

1. One esptool session, `--after watchdog-reset`, writing only:
   - the table at `0x8000`;
   - bunko at `0x580000`;
   - the asset slot image at `0x860000`.

   Not written: the bootloader, `otadata`, `nvs`, `bk_nvs` (erased already), `ota_0`, `resources`, `font_data`.
2. Read back `0x8000` and compare with the built table. Read back and hash bunko's and the asset image's ranges.
3. Boot: `otadata` still selects index 1, so bunko runs from the new `ota_1`. Checks:
   - running partition `ota_1`;
   - `nvs_flash_init_partition("bk_nvs")` succeeds; a test key written, rebooted, read back;
   - `assets_a` chosen;
   - settings survive a reboot.
4. Escape check: VOL− + TOP → the stock app boots. Its screen, touch, fonts and images look as before. Back to bunko
   with `otatool.py switch_ota_partition --slot 1` over USB.
5. Read the stock `nvs` again: equal to the precondition read, except changes the stock app itself made in step 4
   (compare the read before step 4 as well). Make the first comparison before the escape check.

| Failure | What to do |
|---|---|
| The write or the read-back of `0x8000` fails | Write `pt.bin` back to `0x8000`, then the stage-1 bunko build to `0x580000` (that build fits the stock 5 MiB `ota_1`): the device is as before |
| bunko does not boot | USB still works through our bootloader. Select `ota_0` with `otatool` (the stock app still runs: nothing it uses moved), or roll back as above |
| bunko boots, packs missing | Rewrite the asset slot image at `0x860000`; bunko's no-fonts screen meanwhile (its embedded fallback font) |
| The stock app misbehaves in step 4 | Restore the table with `pt.bin`; compare `resources` and `font_data` with the backup (they should never have been written) |

Rollback to the stock table: `pt.bin` at `0x8000`, then a build that fits the stock `ota_1` (or restore the full
backup).

## 7. To decide

| # | Question | Default |
|---|---|---|
| P1 | Table now: A (stock app kept as the escape) or C (the E-Ink 4's v2, stock app gone) | A now; C when bunko runs well on the Plus and the user accepts losing the stock app |
| P2 | In table A, the split of the old `ota_1` | bunko app 2,944 KiB, `assets_a` 2,176 KiB |
| P3 | Product NVS on the Plus | `bk_nvs`, 192 KiB at `0x10000` (the unused `model` area) |
| P4 | Coredump | Shared with the stock app (one partition per table) |
| P5 | UI packs at the Plus sizes (bunko 021 D6: 30/40 px) or 4-bit (D3 later) | They do not fit table A: keep the 24/32 px 2-bit packs while on A; larger packs come with C (or with a Plus-specific C split, decided then) |
| P6 | The stock app's firmware update (writes `ota_1`) while bunko is installed | Never run it; noted on bunko's escape (hint) and here |
| P7 | How the asset slot is written on table A | Over USB at the switch (single slot: no safe update over Wi-Fi); bunko's pack-install path refuses on the Plus as today |
| P8 | Table name and place | `partitions/plus_16mb_a1.csv` in kiban, with bunko copying it as it does the E-Ink 4's |

## 8. Open items

- The stock app with `ota_1` at 2,944 KiB: its `esp_ota_get_next_update_partition()` still returns `ota_1`. Whether
  anything in the stock app checks the size of `ota_1` at boot (beyond its update path) is unchecked `[to-verify]` in
  step 4.
- The stock app with a partition `bk_nvs` of subtype nvs in the table: `nvs_flash_init()` opens only `nvs`. Nothing
  else iterates NVS partitions in the vendor tree as far as read `[source]`, to confirm in step 4.
