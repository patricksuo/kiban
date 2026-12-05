# 006 · Partition table for the E-Ink 4 Plus

Status: draft, 2026-12-05. Decided by the user: the Plus takes kiban's own table now, the E-Ink 4's table v2
(design/003 §6), with no transition table. Not written to a device yet. Counterpart of design/003; bunko design/021
stage 2. Open points in §7.

## 1. Constraints

| Constraint | Source |
|---|---|
| Our bootloader (IDF 6.1.1, QIO, 21,536 B) at `0x2000` reads the table at `0x8000` and boots the slot `otadata` selects. It is built **without app rollback** | research/005 "Bootloader and recovery"; `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` not set in its build |
| Never write the stock NVS (vendor Wi-Fi credentials, device identity, the stock app's PHY calibration) | 002 §2; `[source]` vendor `sdkconfig`: `CONFIG_ESP_WIFI_NVS_ENABLED=y`, `CONFIG_ESP_PHY_CALIBRATION_AND_DATA_STORAGE=y` |
| Recovery: USB-Serial/JTAG is reachable while any app runs (esptool resets the S31 into ROM download mode over it, `--after watchdog-reset` back); ROM download by keys from power-off is not repeatable; the full 16 MB backup exists | research/005; `ebook/vendor/metalio-plus-stock/full-16MB-20261204.bin` (SHA-256 `d0903b23…` in `SHA256SUMS`) |
| Large data (books, reading fonts) lives on the SD card; the UI must draw without a card | bunko 021 §6, design/003 §1 |

## 2. Stock layout

Decoded from `pt.bin` (3,072 B, identical to the backup at `0x8000`) with `gen_esp32part.py`. It is the same table as
the E-Ink 4's stock one (design/003 §2) and the vendor's `partitions/16m.csv` `[source]`. Contents of the backup
`[measured]` (last non-0xFF byte):

| Name | Type / subtype | Offset | Size | In the backup |
|---|---|---|---|---|
| nvs | data / nvs | 0x9000 | 16K | 1 sector used |
| otadata | data / ota | 0xd000 | 8K | 1 sector used |
| phy_init | data / phy | 0xf000 | 4K | erased |
| model | data / spiffs | 0x10000 | 400K | erased |
| ota_0 | app / ota_0 | 0x80000 | 5M | stock app 2.0.79, image 0x4F9434 B |
| ota_1 | app / ota_1 | 0x580000 | 5M | erased (our test apps since) |
| resources | data / spiffs | 0xa80000 | 400K | 296 KiB |
| font_data | data / 0x40 | 0xae4000 | 5M | 4,868 KiB |
| coredump | data / coredump | 0xfe4000 | 64K | erased |

Why the stock app is not kept as an escape: it fills its 5 MiB slot, and its `resources` and `font_data` are full.
Keeping it would leave bunko one 5 MiB region for its app and UI packs together, with no A/B slots. The table the
E-Ink 4 already runs needs no such compromise. The stock app is in the backup.

## 3. The table

```
# kiban partition table v2 (16 MB), on the E-Ink 4 and the E-Ink 4 Plus: 4.5 MB app slots, two asset slots (A/B).
# Name,      Type, SubType,  Offset,   Size
vendor_nvs,  data, 0xfe,     0x9000,   16K
otadata,     data, ota,      0xd000,   8K
phy_init,    data, phy,      0xf000,   4K
nvs,         data, nvs,      0x10000,  192K
ota_0,       app,  ota_0,    0x40000,  4608K
ota_1,       app,  ota_1,    0x4c0000, 4608K
assets_a,    data, 0x40,     0x940000, 3424K
assets_b,    data, 0x40,     0xc98000, 3424K
coredump,    data, coredump, 0xff0000, 64K
```

`partitions/kiban_16mb_v2.csv`, unchanged. `gen_esp32part.py --flash-size 16MB` (IDF 6.1.1) accepts it.

### 3.1 Differences from the E-Ink 4

The table is byte-for-byte the same. The differences are around it:

| Item | E-Ink 4 | Plus | Consequence |
|---|---|---|---|
| Bootloader | stock, IDF 5.5, at `0x0` | ours, IDF 6.1.1, at `0x2000` | none for the table: both read it at `0x8000` |
| App rollback | on in the bootloader: a new slot boots as pending and falls back if not confirmed (design/003 §5 Q1) | **off** in our bootloader | an update that boots and crashes stays selected (§7 Q1) |
| Flash mode | QIO | QIO | none |
| Stock NVS | `vendor_nvs` at `0x9000`, subtype `0xfe`, nothing mounts it | the same | the stock NVS stays byte-for-byte |
| App MMU page, flash size | 64 KiB, 16 MB | 64 KiB, 16 MB | the same alignment holds |

### 3.2 Regions on the Plus

| Region | Size | Plus contents | Room |
|---|---|---|---|
| `vendor_nvs` | 16 KiB | the stock NVS, never opened | — |
| `nvs` | 192 KiB | bunko settings (same label as on the E-Ink 4) | as the E-Ink 4 |
| `ota_0` / `ota_1` | 4,608 KiB | bunko, ≈ 2.31 MB without embedded packs `[measured: build-plus 2026-12-05, packs subtracted]` | ≈ 2× |
| `assets_a` / `assets_b` | 3,424 KiB: 4 KiB slot record + 3,420 KiB image (design/003 §6.1) | today's 24 + 32 px 2-bit packs: 2,130 KiB. The Plus sizes (bunko 021 D6, 30 + 40 px, 2-bit): ≈ 3,328 KiB `[inference: glyph area ∝ size², 975,860 B × (30/24)² + 1,205,336 B × (40/32)²]` | ≈ 90 KiB with the Plus sizes. 4-bit packs (≈ 2×) do not fit (§7 Q3) |
| `coredump` | 64 KiB | bunko's crash dump | — |

## 4. Escape and recovery without the stock app

- **bunko's VOL− + TOP guard** (bunko 021 §11) selects **bunko's other slot** instead of `ota_0`, then does the same
  whole-chip watchdog reset once TOP is released.
  - If the other slot holds a valid image (the previous version, after an update), `esp_ota_set_boot_partition()`
    accepts it and that version boots.
  - If the other slot is empty or not a valid image, `esp_ota_set_boot_partition()` refuses it. The guard gives its
    failure buzz (five short) and nothing changes. Recovery is then over USB.
- **USB.**
  - While bunko runs, esptool reaches the ROM over USB-Serial/JTAG. bunko handles a cable plugged in after a battery
    boot (`kiban_power_usb_poll()`, design/005 §8).
  - If bunko is not running: hold POWER 15 s (forced off), plug USB, press POWER 3 s. Our bootloader is then
    reachable over USB as long as it is intact.
- **Back to the stock firmware** means writing the backup (§6, full rollback); no key does it. After the switch the
  stock app, its `resources` and its `font_data` are no longer on the device.

## 5. What bunko does on the Plus after the switch

- Settings in the product `nvs`, as on the E-Ink 4. The stage-1 RAM-only path goes away.
- UI packs read from `assets_a/b`, as on the E-Ink 4. No packs embedded in the app.
- A/B app updates and A/B pack updates, as on the E-Ink 4; stage 1's refusal of updates goes away. The app confirms
  itself as on the E-Ink 4. Without bootloader rollback an unconfirmed slot is not abandoned automatically (§3.1,
  §7 Q1).
- The guard escape points at the other bunko slot (§4).
- The Plus build uses `partitions/kiban_16mb_v2.csv`, as the E-Ink 4 build already does.

## 6. Switching a device to v2 (one-time, over USB)

**Preconditions, in this order:**

1. USB attached; bunko stage 1 running.
2. The backup's SHA-256 equals `SHA256SUMS`.
3. **Fresh reads, nothing written.** Read `0x8000` (one sector; it must equal `pt.bin`) and the stock NVS at `0x9000`
   (16 KiB). Keep both in the session directory with their SHA-256. The stock app may have rewritten its NVS since
   2026-12-04 (any run can), so **the fresh read is the stock NVS to preserve**, not the backup's copy.
4. bunko is built for v2 on the Plus, and its `partition-table.bin` decodes to §3. The asset slot image is built as
   for the E-Ink 4: a slot record with `seq` 1, then the pack image.

**Writes, in one esptool session with `--after watchdog-reset`:**

| Address | Written | Why |
|---|---|---|
| `0x8000` | the v2 table | |
| `0xd000` | 8 KiB `otadata` **erased** | its entries point at slots by index. Blank is the state a bootloader handles from new (design/003 §6.2) |
| `0x40000` | bunko | `ota_0` |
| `0x4c0000` | first sector erased | `ota_1` now begins inside the old stock app; this leaves no stray image header |
| `0x940000` | asset slot A: record (`seq` 1) + image | |
| `0xc98000` | first sector erased | `assets_b` holds no record |

Not written:

- the bootloader (`0x2000`);
- `vendor_nvs` (`0x9000`);
- `nvs` (`0x10000`–`0x3ffff`, the old `model` area, already erased in the backup);
- `coredump` (already erased in the backup).

From the bunko write at `0x40000` on, the old stock app (from `0x80000`) is partly overwritten. Only the full rollback
brings it back.

**Read back before the first boot:**

- `0x8000` against the built table;
- the hashes of the bunko and asset ranges;
- `0xd000` blank;
- `0x9000` against the fresh read.

| Failure | What to do |
|---|---|
| A write or a read-back fails | Repeat that write. If it still fails: full rollback |
| bunko does not boot | Our bootloader is still reachable over USB. Read the boot log; rewrite bunko or the table |
| bunko boots, but the packs are missing | Rewrite asset slot A. bunko's no-fonts screen shows meanwhile (its fallback font in the app) |
| Anything else, or the user wants the stock firmware back | Full rollback |

**Full rollback** (back to the stock firmware, keeping our bootloader):

1. Write the backup's bytes `0x8000`–`0xFFFFFF` at `0x8000`.
2. Write the **fresh NVS read** (precondition 3) at `0x9000`.
3. `otadata` now comes from the backup, so it selects the stock `ota_0`.

The bootloader stays ours, since the stock app is verified under it (research/005). The stock 24 KiB DIO bootloader
in the backup is written only if ours ever fails.

**Checks after the switch, in this order:**

1. Running from `ota_0`.
2. The product `nvs` initialises. It was erased flash, so there is no first-use erase. Write a key, reboot, read it
   back.
3. Asset slot A is chosen.
4. `vendor_nvs` (`0x9000`) equals the fresh read.
5. Escape with `ota_1` empty: VOL− + TOP is refused (five short buzzes) and bunko stays.
6. One app update to `ota_1`, confirmed, then back to `ota_0`. VOL− + TOP now boots the other slot.
7. One asset update to slot B (`seq` 2); slot B is chosen over A.

## 7. To decide

| # | Question | Default |
|---|---|---|
| Q1 | App rollback on the Plus: our bootloader has none, so an update that boots and crashes stays selected (the guard's escape still works if its task runs) | Rebuild our bootloader with `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` (as the E-Ink 4's has it), as its own step **before the first update on the Plus**: write `0x2000`, read it back, run design/003 §5 Q1's test. Rollback file: `ourbl_qio_0x2000.bin` |
| Q2 | When to switch | After bunko is built for v2 on the Plus (packs out of the app, settings in `nvs`, guard → other slot), the runbook (§6) has been reviewed, and with the user present |
| Q3 | 4-bit UI packs on the Plus (bunko 021 D3, later) do not fit a 3,424 KiB slot | Decide when they exist: a Plus-specific split (smaller app slots, larger asset slots) as a Plus v3, with its own switch |
| Q4 | Does the full rollback keep our bootloader? | Yes (the stock app is verified under it); the stock bootloader only if ours fails |
