# 003 · Partition table for kiban products (D1)

Status: v1 **applied to the device** (2026-11-18; checks in research/003 "Partition table v1"). Decision D1 (design/002 §6): products
get their own partition table with a product-owned NVS; the stock bootloader stays. v2 (§6, two asset slots) is chosen.

## 1. Constraints

| Constraint | Source |
|---|---|
| Keep the stock bootloader (ESP-IDF 5.5.x). It reads the table at `0x8000` and boots the slot selected by `otadata` | `[source]` vendor sdkconfig: `CONFIG_PARTITION_TABLE_OFFSET=0x8000`; boots `ota_0` today `[measured]` P0 |
| The stock bootloader has app rollback enabled: a newly selected image boots as "pending verify" and must confirm itself | `[source]` vendor sdkconfig `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` (v2.0.63; the device runs v2.0.65's bootloader) |
| Never open the stock `nvs` (vendor Wi-Fi credentials, device identity) | design/002 §2 |
| One firmware on the device at a time (bunko **or** manabu); dual coexistence is deferred | bunko CLAUDE.md |
| Recovery is always possible (ROM download over USB after a real power-off) and the full 16 MB stock backup exists | research/003 B1 |
| Large data (books, dictionaries, audio) lives on the SD card | product scope |

## 2. Stock table (decoded from the device)

| Name | Type / subtype | Offset | Size |
|---|---|---|---|
| nvs | data / nvs | 0x9000 | 16K |
| otadata | data / ota | 0xd000 | 8K |
| phy_init | data / phy | 0xf000 | 4K |
| model | data / spiffs | 0x10000 | 400K |
| ota_0 | app / ota_0 | 0x80000 | 5M |
| ota_1 | app / ota_1 | 0x580000 | 5M |
| resources | data / spiffs | 0xa80000 | 400K |
| font_data | data / 0x40 | 0xae4000 | 5M |
| coredump | data / coredump | 0xfe4000 | 64K |

## 3. Table (plan B, chosen by the user 2026-11-18)

App code cannot move to the SD card, data can: space goes to the app slots first. CrossPoint-family Metalio images are
5.4–6.1 MB (fonts compiled in); kiban's probe with Wi-Fi, BLE, TLS and all drivers is 1.3 MB.

```
# kiban partition table v1 (16 MB), plan B: 6 MB app slots.
# Name,      Type, SubType,  Offset,   Size
vendor_nvs,  data, 0xfe,     0x9000,   16K     # stock NVS kept byte-for-byte, inert subtype: nothing mounts it
otadata,     data, ota,      0xd000,   8K
phy_init,    data, phy,      0xf000,   4K
nvs,         data, nvs,      0x10000,  192K    # product NVS
ota_0,       app,  ota_0,    0x40000,  6M
ota_1,       app,  ota_1,    0x640000, 6M
assets,      data, littlefs, 0xc40000, 3776K   # product assets (UI font subsets)
coredump,    data, coredump, 0xff0000, 64K
```

| Region | Role | First-use action |
|---|---|---|
| `vendor_nvs` | Stock NVS, preserved | none, never opened |
| `nvs` | Product settings, Wi-Fi credentials (product policy), SOC snapshot | the product erases this partition only, on the first `nvs_flash_init()` that reports no free pages / new version (it held stock data) |
| `ota_0` / `ota_1` | A/B app slots, 6 MB each | none |
| `assets` | LittleFS: assets that must work without an SD card. Planned: Japanese (Jōyō + kana, ~2300 glyphs) and Chinese (3500 common, ~3600 glyphs) UI subsets, kept separate because the glyph forms differ. Estimate `[inference]`: ~3 MB as two TTF subsets rendered on device, ~1–2 MB as bitmaps at two sizes / 2 bpp. Full sets, rare characters and reading fonts go on the SD card | formatted by the product on first use (this partition only) |
| `coredump` | Crash dumps | none |

The stock `model`, `resources` and `font_data` contents are overwritten by these regions; they are in the full backup.

## 4. Switching procedure (one-time, per device)

1. Build the probe with the new CSV; verify the generated `partition-table.bin` decodes to §3.
2. Write **only** `0x8000` (partition table) and the probe at the new `ota_0` (`0x40000`); bootloader and `otadata`
   untouched (otadata selects slot 0 by index, not by address).
3. Boot: the stock bootloader reads the new table and boots `ota_0`.
4. Probe checks: running partition `ota_0`; `nvs_flash_init()` on the product `nvs` (erase-on-first-use of that
   partition only); write/read a test key; `vendor_nvs` bytes unchanged (compare a read-back against the backup);
   coredump partition found; LittleFS format/mount on `assets`.
5. OTA check: write the probe to `ota_1`, select it, reboot, confirm it marks itself valid (rollback), select `ota_0`
   back.

Rollback to the stock layout: write the stock table bytes from the backup to `0x8000` (or restore the full backup).

## 5. Open questions

1. Does the device's v2.0.65 bootloader really have rollback enabled? **Yes** `[measured 2026-12-03]`: with
   `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` in the app, a slot selected by `esp_ota_set_boot_partition` (state
   NEW) boots as PENDING_VERIFY; restarted or panicking before `esp_ota_mark_app_valid_cancel_rollback()`, the
   bootloader marks it ABORTED and boots the other slot.
2. `assets` filesystem: LittleFS needs the `joltwallet/littlefs` managed component (not in core IDF); FAT with wear
   levelling is in core IDF. LittleFS is the usual choice for power-loss safety.

## 6. Table v2 (chosen by the user 2026-12-03: 4.5 MB app slots; on the development device since 2026-12-03)

Why: a product updates its UI fonts over Wi-Fi (bunko design 019). With one `assets` copy, a power loss while it is
rewritten leaves a device with no UI text. v2 keeps two asset slots and switches between them the way the app slots
switch: the new set is written into the slot not in use, checked, and only then marked newer. Chosen by the user
2026-12-03 over a single copy repaired from the SD card, and over staging in the unused tail of an app slot (ties the
asset size to the firmware size). Survey of other firmwares: bunko research/027.

```
# kiban partition table v2 (16 MB): 4.5 MB app slots, two asset slots (A/B).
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

Unchanged from v1: everything below `0x40000` (so `vendor_nvs` and the product `nvs` keep their contents), `ota_0`'s
address, `coredump`. Sizes against today's contents:

| Region | Size | Today | Room |
|---|---|---|---|
| `ota_0` / `ota_1` | 4,608 KiB | bunko 2.22 MB `[measured]`, kiban probe 1.3 MB | ≈ 2× bunko |
| `assets_a` / `assets_b` | 3,424 KiB (4 KiB slot record + 3,420 KiB image) | bunko UI fonts 2,130 KiB (24 + 32 px, JA/SC/TC/Latin) `[measured]` | 1,290 KiB, about one more pack size |

The alternative split, 5 MiB apps with 2,912 KiB asset slots, leaves the fonts 778 KiB (27%): not one more size.
Fonts compiled into the app are not an option (products keep fonts out of the image). A device coming from the stock
or a third-party firmware gets v2 with its first kiban-product install (over USB; the full table is written then).

### 6.1 Asset slot format

A slot = a **slot record** in its first 4 KiB sector, then the asset image (the product's own format, e.g. bunko's
`BKAS`) at offset `0x1000`, byte-for-byte as released (so its signed hash still applies).

| Offset | Type | Field |
|---|---|---|
| 0 | char[4] | magic `KBAS` |
| 4 | u16 | record version (1) |
| 6 | u16 | reserved (0) |
| 8 | u32 | `seq`: higher = newer; the writer sets the other slot's `seq` + 1 |
| 12 | u32 | image length in bytes |
| 16 | u8[32] | SHA-256 of the image |
| 48 | u32 | product's version of the image (opaque to kiban) |
| 52 | u32 | CRC-32 (zlib) of bytes 0–51 |

Little-endian. The rest of the sector stays erased.

**Writing** (only into the slot not in use): erase the record sector first and read it back blank (from here the
slot has no record); then erase `0x1000` up to the image length; write the image at `0x1000`; read the image back
and hash it, compare with the signed SHA-256; then write the 56-byte record (the sector is still erased, so this is a
plain program, no erase); read the record back. Until the record is written the slot has no valid record and is
ignored, whatever was in it before.

**Choosing at boot**: a slot is a candidate when its record has the magic, version 1, a matching CRC, and a length
that fits. Use the candidate with the higher `seq`; if the product's own checks of that image fail (format, per-file
CRC), use the other. Neither → the product's "no assets" path (bunko: a small font inside the firmware that can draw
the recovery text, bunko 019 §7a). Full-image SHA-256 at boot is not required: the record is written only after the
read-back hash matched, and products already check each file when they open it.

| Power loss | Effect |
|---|---|
| during the erase or the image write | the new slot has no record; the old slot stays in use |
| during the record write | the record's CRC fails; the old slot stays in use |
| after the record | the new slot is used (it passed the read-back before the record) |

### 6.2 Switching a device from v1 to v2 (one-time, over USB)

The product build that reads `assets_a/b` and the v2 CSV land together (a v1 build looks for `assets`).

1. Build with the v2 CSV; check that `partition-table.bin` decodes to §6.
2. Write over USB: the table at `0x8000`; **erase `otadata`** (`0xd000`, 8 KiB); the app at `0x40000`; the asset
   slot image (record with `seq` 1 + image) at `assets_a` (`0x940000`); erase the first sector of `assets_b`
   (`0xc98000`). Not written: the bootloader, `vendor_nvs`, `nvs`.
3. Boot: with `otadata` blank the stock bootloader boots `ota_0` `[measured 2026-12-03]`.
4. Checks, in this order: running `ota_0`; settings in `nvs` still there; asset slot A chosen. Then, **first**, the
   rollback test of §5 Q1 again starting from blank `otadata` (the one state the 2026-12-03 measurement did not
   cover): write `ota_1`, select it, boot it unconfirmed, restart → `ota_0` must come back. Only then one confirmed
   app update to `ota_1` and back, and one asset update to slot B.

Done on the development device 2026-12-03 with bunko `[measured]`: from blank `otadata` it booted `ota_0`, settings in
`nvs` intact, slot A chosen; `ota_1` selected and left unconfirmed → `PENDING_VERIFY`, then `ABORTED` and back on
`ota_0`; `ota_1` selected and confirmed → `VALID`, then `ota_0` selected back → `VALID`. Asset slots: B with `seq` 2
chosen over A; B with `seq` 3 and one byte flipped in a file → "file CRC", A used; B's record erased → A. Checking
the chosen image (directory and every file's CRC, 2.16 MB) takes 124 ms at boot.

Why `otadata` is erased: its entries point at slots by index, and the old `ota_1` entry (possibly `ABORTED`) would
then describe a region that now holds other bytes. Blank is the state the stock bootloader handles from new.

Back to v1: write the v1 table and the v1 `assets` image at `0xc40000`, erase `otadata`, write the app at `0x40000`
(or restore the full backup).
