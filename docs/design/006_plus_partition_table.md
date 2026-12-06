# 006 · Partition table for the E-Ink 4 Plus

Status: 2026-12-05. Decided by the user: the Plus takes kiban's own table now, the E-Ink 4's table v2
(design/003 §6), with no transition table. **Switched on our unit 2026-12-05 by §6** (§8). Counterpart of design/003; bunko design/021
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
| ota_0 | app / ota_0 | 0x80000 | 5M | stock app 2.0.79: segments end at 0x4F9434, the flashed image (checksum padding + SHA-256) at 0x4F9460 |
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
| `assets_a` / `assets_b` | 3,424 KiB: 4 KiB slot record + 3,420 KiB image (design/003 §6.1) | today's 24 + 32 px 2-bit packs: 2,130 KiB. The Plus sizes (bunko 021 D6, 30 + 40 px, 2-bit): ≈ 3,328 KiB `[inference: glyph area ∝ size², 975,860 B × (30/24)² + 1,205,336 B × (40/32)²]` | ≈ 92 KiB (2.7 %) for the Plus sizes, **before** the asset image's own file alignment and its licence file (not measured): a small change in compression can exceed the slot. 4-bit packs (≈ 2×) do not fit (§7 Q3) |
| `coredump` | 64 KiB | bunko's crash dump | — |

## 4. Escape and recovery without the stock app

- **bunko's VOL− + TOP guard** (bunko 021 §11) selects **bunko's other slot** instead of `ota_0`, then does the same
  whole-chip watchdog reset once TOP is released.
  - If the other slot holds a valid image (the previous version, after an update), `esp_ota_set_boot_partition()`
    accepts it and that version boots.
  - If the other slot is empty or not a valid image, `esp_ota_set_boot_partition()` refuses it. The guard gives its
    failure buzz (five short) and nothing changes. Recovery is then over USB.
- **USB.**
  - While bunko runs, esptool resets the S31 into its ROM download mode over USB-Serial/JTAG. bunko handles a cable
    plugged in after a battery boot (`kiban_power_usb_poll()`, design/005 §8).
  - If bunko is not running: hold POWER 15 s (forced off), plug USB, press POWER 3 s.
  - **Unverified on this board:** reaching the ROM over USB while our bootloader is in a reset loop (no valid app,
    or a damaged table). It resets the chip every few milliseconds. Whether the Mac keeps the USB device long enough
    for esptool to catch the ROM is not known, and ROM download by keys from power-off is not repeatable
    (research/005). The runbook (§6) is ordered so that this state lasts only one 4 KiB write.
- **Back to the stock firmware** means writing the backup (§6.4); no key does it. After the switch the stock app, its
  `resources` and its `font_data` are no longer on the device.

## 5. What bunko changes for v2 on the Plus

Before the switch (bunko, checked by its own build and host tests):

- **Partition file:** `sdkconfig.defaults.plus` names `partitions/kiban_16mb_v2.csv`. Delete and regenerate
  `sdkconfig.plus`, so that the new default is taken.
- **Settings:** the product `nvs`, as on the E-Ink 4; the stage-1 RAM-only path goes away. `bk_settings.c` checks
  key positions against 479 / 799 (the E-Ink 4's screen) and rejects the Plus's larger values once saving works. Its
  bounds come from the board's size.
- **UI packs:** read from `assets_a/b`, as on the E-Ink 4. The embedded `.bkf` lines in `bk_ui/CMakeLists.txt` go;
  the same `esp32s31` block also adds `esp_hal_wdt esp_driver_gpio` for `guard_plus.c`, and that line stays.
- **Escape:** `guard_plus.c` selects bunko's other slot (§4) instead of `ota_0`.
- **Updates stay refused on the Plus until all of these hold** (stage 1's refusal in `bk_ota_job.c` and `dbg_ota.c`
  stays until then):
  1. `BK_OTA_BOARD` is per board. Today it is `"metalio-eink4"` for both (`bk_ota.h:11`). On the Plus the E-Ink 4's
     catalog entry would pass the signature check and erase `ota_1` before `esp_ota_end()` rejects the S3 image,
     destroying the other slot.
  2. Rollback on both sides (§7 Q1): our bootloader and bunko's Plus build (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`
     in `sdkconfig.defaults.plus`; with it off in the app, `esp_ota_set_boot_partition()` marks the slot
     `UNDEFINED`, never `NEW`, and the bootloader never makes it pending).
  3. Without rollback, `bk_ota/try` would never be cleared: `bk_ota_confirm()` returns early when the slot is not
     pending (`bk_ota_boot.c`). A later VOL− + TOP to the older slot would then show a false "update rolled back".
     This needs either Q1 done, or `bk_ota_boot_check()` clearing `try` when it equals the running version.
- **Asset slot image:** built by `tools/assets/build_assets.py` with `--ver` ≥ bunko's `firmware/UI_MIN` (its default 1 matches
  today's `UI_MIN = 1`). An image below `UI_MIN` still loads, but no later firmware update would confirm. Its printed
  flash hint carries `--chip esp32s3`; for the Plus use the commands in §6, not that hint.
- `scr_update.c` restarts with `esp_restart()` after an update. bunko to bunko is expected to work, unlike a software
  restart into the stock app; to verify in check 7 of §6.3.

## 6. Switching a device to v2 (one-time, over USB)

Port `/dev/cu.usbmodem1101`; IDF 6.1 environment (`esptool` 5.x). Never `--baud 921600`, never `idf.py flash`. The
first command enters the ROM through USB-Serial/JTAG (its default `--before`). Every later command uses
`--before no-reset` and finds the flasher stub still running. Every write, erase and read uses `--after no-reset`,
so nothing boots until all checks pass. Files live in one session directory `S`; `B` = the bunko v2 build directory;
`V` = `ebook/vendor/metalio-plus-stock`.

Short forms below:

- `E0` = `esptool --port /dev/cu.usbmodem1101 --after no-reset` (the first command only);
- `E` = `esptool --port /dev/cu.usbmodem1101 --before no-reset --after no-reset`.

### 6.1 Preconditions

1. USB attached; bunko stage 1 running; the user present.
2. `shasum -a 256 $V/full-16MB-20261204.bin` equals `SHA256SUMS`.
3. bunko built for v2 on the Plus (§5). `$B/partition_table/partition-table.bin` (3,072 B) decodes to §3. The asset
   slot image `$S/assets_slot.bin` (record `seq` 1, `--ver` ≥ `UI_MIN`) is built.
4. **Fresh reads; nothing written:**
   ```
   E0 read-flash 0x8000   0xc00    $S/pre_pt.bin        # must equal pt.bin (3,072 B)
   E  read-flash 0x8c00   0x400    $S/pre_pt_tail.bin   # must be all 0xFF
   E  read-flash 0x9000   0x4000   $S/pre_nvs.bin       # the stock NVS to preserve
   E  read-flash 0xd000   0x2000   $S/pre_otadata.bin
   E  read-flash 0x10000  0x30000  $S/pre_nvs_area.bin  # the product nvs to be (old "model" area)
   E  read-flash 0xff0000 0x10000  $S/pre_coredump.bin
   ```
   - Keep every file with its SHA-256.
   - The stock app may have rewritten its NVS since 2026-12-04 (any run can). **`pre_nvs.bin` is the stock NVS to
     preserve**, not the backup's copy.
   - `pre_nvs_area.bin` and `pre_coredump.bin` are checked fresh, because the stock app ran after the backup was
     taken. If either is not all 0xFF, add `E erase-region 0x10000 0x30000` or `E erase-region 0xff0000 0x10000`
     to step 3 of §6.2.

### 6.2 Writes, in this order

Order rule: at every moment either the old table finds a valid app, or the new one does.

| Step | Commands | If power or USB is lost here |
|---|---|---|
| 1. bunko into the future `ota_0`; future `ota_1`'s header gone | `E write-flash 0x40000 $B/bunko.bin`<br>`E erase-region 0x4c0000 0x1000`<br>`E verify-flash 0x40000 $B/bunko.bin` | The old table and `otadata` are untouched and select the stock layout's `ota_1` (`0x580000`), where stage-1 bunko stays intact: everything written lies below `0x580000`. The stock app at `0x80000` is already damaged, but it is not selected. Repeat step 1 |
| 2. table and `otadata` | `E write-flash 0x8000 $B/partition_table/partition-table.bin`<br>`E erase-region 0xd000 0x2000`<br>`E verify-flash 0x8000 $B/partition_table/partition-table.bin`<br>`E read-flash 0xd000 0x2000 $S/post_otadata.bin` (must be all 0xFF) | **During the 4 KiB table write only:** a torn table → no valid table → bootloader reset loop (§4, unverified recovery). After the table and before the erase: the old `otadata` selects index 1, i.e. the new `ota_1`. Its header is erased, so the bootloader walks back to index 0 and boots v2 bunko (no-fonts screen) `[source]` `bootloader_utility.c:590-600`. After the erase: blank `otadata` → `ota_0` |
| 3. asset slots | `E write-flash 0x940000 $S/assets_slot.bin`<br>`E erase-region 0xc98000 0x1000`<br>`E verify-flash 0x940000 $S/assets_slot.bin` | v2 bunko boots throughout. A torn slot write leaves a record with a partial image; bunko's per-file checks reject it and it shows its no-fonts screen. Repeat step 3 |
| 4. the stock NVS untouched | `E read-flash 0x9000 0x4000 $S/post_nvs.bin` (must equal `pre_nvs.bin`) | — |
| 5. boot | `esptool --port /dev/cu.usbmodem1101 --before no-reset --after watchdog-reset verify-flash 0x8000 $B/partition_table/partition-table.bin` | — |

Not written at all: the bootloader (`0x2000`), `vendor_nvs` (`0x9000`), `phy_init`, and `nvs` and `coredump` unless
§6.1 found them not blank.

Any failure inside a step: repeat the step. A failure that persists means the full rollback (§6.4).

### 6.3 Checks after the boot, in this order

1. Running from `ota_0`; `otadata` now holds `seq` 1 for `ota_0` (written by the bootloader on its first boot from
   blank, `bootloader_utility.c:487-498`).
2. The product `nvs` initialises without a first-use erase; a key written, rebooted, read back.
3. Asset slot A chosen.
4. `vendor_nvs` (`0x9000`) equals `pre_nvs.bin` (read again over USB).
5. Escape with `ota_1` empty: VOL− + TOP is refused (five short buzzes) and bunko stays.
6. bunko's `ota` console: a second bunko build to `ota_1`, selected and booted, then back to `ota_0`. VOL− + TOP now
   boots the other slot. The image is *confirmed* (pending → valid) only once §7 Q1 is done; before that it
   boots as an undefined-state slot.
7. One asset update to slot B (`seq` 2); slot B is chosen over A. bunko's `esp_restart()` after an update brings
   bunko back.

### 6.4 Full rollback (back to the stock firmware, our bootloader kept)

There is a no-valid-app window here that cannot be avoided: the stock app's slot (`0x80000`) overlaps v2's `ota_0`
and `ota_1`. It lasts while the stock app is written. The order keeps the stock table and `otadata` for last, so a
lost connection leaves v2's table, and only the stock app has to be written again.

```
dd if=$V/full-16MB-20261204.bin of=$S/bk_10000.bin bs=4096 skip=16             # 0x10000 .. end
dd if=$V/full-16MB-20261204.bin of=$S/bk_otadata.bin bs=4096 skip=13 count=2   # 0xd000, 8 KiB
E0 write-flash 0x10000 $S/bk_10000.bin
E  verify-flash 0x10000 $S/bk_10000.bin
E  write-flash 0xd000 $S/bk_otadata.bin        # the backup's otadata: ota_0, seq 1, valid
E  write-flash 0x8000 $V/pt.bin                # the stock table, last
E  verify-flash 0xd000 $S/bk_otadata.bin
E  verify-flash 0x8000 $V/pt.bin
E  read-flash 0x9000 0x4000 $S/rb_nvs.bin      # compare with pre_nvs.bin
#  only if it differs:  E write-flash 0x9000 $S/pre_nvs.bin ; E verify-flash 0x9000 $S/pre_nvs.bin
esptool --port /dev/cu.usbmodem1101 --before no-reset --after watchdog-reset verify-flash 0x8000 $V/pt.bin
```

- `0x9000`–`0xCFFF` (the stock NVS) is not written unless its read-back differs from `pre_nvs.bin`.
- The bootloader stays ours: the stock app is verified under it (research/005). The stock 24 KiB DIO bootloader in
  the backup is written only if ours ever fails.
- The backup's `0x10000` onwards includes its erased `ota_1`: stage-1 bunko is gone after a rollback.

## 7. To decide

| # | Question | Default |
|---|---|---|
| Q1 | (Plan in §9.) App rollback on the Plus: our bootloader has none, so an update that boots and crashes stays selected. The guard's escape still works if its task runs | Rebuild our bootloader with rollback, as its own step **before the first update on the Plus**, together with bunko's `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` (§5). Bootloader Kconfig: `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`, `CONFIG_BOOTLOADER_REGION_PROTECTION_ENABLE=n` (without it the stock app faults on core 0 if ever restored, research/005), QIO, 80 MHz, 16 MB, `CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK=n`, image ≤ `0x6000` B (today's is 21,536 B). Risk: `0x2000`–`0x7FFF` is the only bootloader (no recovery bootloader sector: eFuse `RECOVERY_BOOTLOADER_FLASH_SECTOR` = 0), and key-entered ROM download is not repeatable. A torn write or a bad build leaves only the unverified USB path of §4. So: written with `--after no-reset`, verified, then booted. Rollback file: `ourbl_qio_0x2000.bin`. Making key-entered download repeatable first lowers the risk (research/005 "Next" 1) |
| Q2 | When to switch | After bunko's §5 changes for v2 (packs out of the app, settings in `nvs`, guard → other slot; updates still refused), with the runbook (§6) reviewed and the user present |
| Q3 | Asset slots for larger packs: the 2-bit Plus sizes leave ≈ 92 KiB (2.7 %) before padding and the licence file; 4-bit packs do not fit | Measure the real 30/40 px pack image before building it into a slot. If it does not fit, or for 4-bit packs, a Plus-specific split (smaller app slots, larger asset slots) as a Plus v3, with its own switch |
| Q4 | Does the full rollback keep our bootloader? | Yes (the stock app is verified under it); the stock bootloader only if ours fails |

## 8. The switch on our unit (2026-12-05)

- §6.1: the backup's SHA-256 matched; 0x8000 (0xC00 B) equal to `pt.bin`, 0x8C00–0x8FFF all 0xFF; the product NVS
  area and the coredump area all 0xFF (no erase needed); the stock NVS read fresh (3,085 non-0xFF bytes).
- §6.2: every write and verify in one stub session with no reset, in the §6.2 order; `otadata` read all 0xFF after
  the erase; the stock NVS at 0x9000 byte-identical to the fresh read afterwards. Then the boot.
- First boot: the bootloader listed table v2 and loaded the app at 0x40000; bunko read its settings from the
  product `nvs` and the UI packs from `assets_a` (seq 1, ver 1, 2,161 KiB of 3,420 KiB); Home drawn (recovery +
  CLEAN 3.0 s). The user saw Home and keys and touch working; VOL− + TOP with `ota_1` empty gave five short
  buzzes and no restart, as specified (§4).
- The stock app, `model`, `resources` and `font_data` are gone from the unit; restoring them = §6.4.


## 9. Rollback bootloader (Q1) — plan, 2026-12-06 (not written to a device yet)

Purpose: let the bootloader send an update that does not confirm itself back to the other slot, as on the E-Ink 4
(design/003 §5 Q1), before bunko's updates are allowed on the Plus (bunko 021 §16). Reviewed once (Gemini 4 Neon);
its findings are folded in.

### 9.1 The image: `tools/plus_bootloader/`

- A stub IDF 6.1.1 project whose only purpose is its bootloader: `sdkconfig.defaults` (QIO, 80 MHz, 16 MB,
  partition table at 0x8000, `CONFIG_BOOTLOADER_REGION_PROTECTION_ENABLE=n`, watchdog 9 s,
  `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`, rollback off) and `sdkconfig.rollback` (rollback on, anti-rollback off).
  `build.sh norollback|rollback OUTDIR` builds out of tree; `compare.py A B` compares two images.
- **Reproducibility (checked 2026-12-06):** `build.sh norollback` gives an image equal to today's
  `ourbl_qio_0x2000.bin` (21,536 B, SHA-256 `b7b039e2…`) **under the mask** of what changes with every build:
  `esp_bootloader_desc.date_time` (24 B at 0x48), the checksum byte (last byte before the SHA-256) and the appended
  SHA-256 (last 32 B). The date stays in the image on purpose: the boot banner shows which bootloader runs.
- **Rollback image (built 2026-12-06):** sdkconfig differs from the no-rollback one only by
  `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` / `# CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK is not set` (and their
  `CONFIG_APP_*` compatibility aliases). 21,632 B (limit 0x6000 = 24,576 B). `esptool image-info`: ESP32-S31 (chip
  id 32), **flash mode DIO in the header** (the ROM starts in DIO; the bootloader switches to QIO itself), 80 MHz,
  16 MB, 3 segments, checksum and SHA-256 valid. The image written must be a fresh build from this recipe, compared
  again (`compare.py` against the no-rollback build differs only in the rollback code) and its SHA-256 recorded next
  to the other bootloader files in `ebook/vendor/metalio-plus-stock/SHA256SUMS` before the write.

### 9.2 No test from RAM; the safety net is ROM download by keys

- `esptool load-ram` cannot run this bootloader from download mode: its segments are linked into
  0x2f0696b0–0x2f07afb0, the ROM's download-mode buffers (IDF `bootloader.memory.ld`); load-ram does not attach the
  flash the bootloader reads first; and the ROM's bootloader offset is set only by a normal flash boot. Even when
  run, it would not show that the ROM loads the flash copy, nor an automatic rollback (the next reset runs the flash
  bootloader). So the new image cannot be tried before it is written.
- **Precondition, met 2026-12-06:** ROM download by keys from a real power-off is repeatable (3/3, research/005):
  power off; hold the top key; POWER ~3 s; top key 2 s more. It does not depend on anything in flash, so it reaches
  the ROM even with a broken bootloader at 0x2000. (Whether the ROM stays reachable over USB *without* the keys
  while a bad bootloader resets in a loop is still not known and is not relied on.)

### 9.3 Writing it

`P=/dev/cu.usbmodem1101`, `BL=<fresh rollback build>`, `OLD=ebook/vendor/metalio-plus-stock/ourbl_qio_0x2000.bin`.
All commands keep the flasher stub between steps (`--after no-reset-stub`; esptool's `no-reset` would exit it) and
never let esptool rewrite the image header (`keep`). Never `--baud 921600`, never `idf.py flash`.

```
esptool --port $P --after no-reset-stub read-flash 0x2000 0x6000 pre_bl.bin
#   pre_bl.bin must equal OLD followed by 0xFF up to 0x6000; otherwise stop
esptool --port $P --before no-reset --after no-reset-stub write-flash \
        --flash-mode keep --flash-freq keep --flash-size keep 0x2000 $BL
esptool --port $P --before no-reset --after no-reset-stub verify-flash 0x2000 $BL
#   only if verify passed:
esptool --port $P --before no-reset --after watchdog-reset verify-flash 0x2000 $BL
```

The write itself is 6 sectors, well under a second. The board then boots on the new bootloader.

### 9.4 Failure points

| Where | State | Recovery |
|---|---|---|
| read, or the comparison fails | nothing written | stop and look |
| write interrupted (USB or power lost) | 0x2000–0x7FFF partly old / erased / new: the ROM rejects it | key ROM download (§9.2), then write OLD back with the same commands (keep, verify) |
| verify fails | the stub is still connected | write OLD back in the same session, verify, only then reset |
| boot: the new bootloader does not boot bunko | ROM runs it; it resets or hangs | key ROM download, write OLD back |
| boot: bunko runs | done | §9.5 |

Leaving download mode after a key entry: `--before no-reset --after watchdog-reset`, only after the top key is
released (a reset while it is held enters download mode again).

### 9.5 Checks after

1. The boot banner `ESP-IDF v6.1.1 2nd stage bootloader` with the new `compile time`, and bunko from the selected slot.
2. design/003 §5 Q1 on the Plus with a bunko build that has `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` (bunko 021
   §16): a known build in the other slot, select it (NEW → PENDING_VERIFY), restart before it confirms → ABORTED and
   back to the first slot; select it again and let it confirm → VALID.
3. The stock-app rollback (§6.4) under this bootloader: not tested (it would erase bunko); argued from
   `REGION_PROTECTION=n` being unchanged.

### 9.6 Written on our unit (2026-12-06)

- §9.3 as listed: 0x2000 read back equal to `ourbl_qio_0x2000.bin` + 0xFF; the rollback build
  (`ourbl_qio_rollback_0x2000.bin`, 21,632 B, SHA-256 `da538201…1385`, in the backup's `SHA256SUMS`; equal to the
  recipe's no-rollback build under the mask apart from the rollback code) written and verified in the stub, then a
  watchdog reset. Boot banner `ESP-IDF v6.1.1 2nd stage bootloader`, `compile time Dec  6 2026 12:30:41`; bunko loaded
  from `ota_1` and drew Home (recovery + CLEAN, 0 late). Key ROM download was not needed.
- Rollback test on our unit 2026-12-06, bunko with `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` (bunko d555405), console
  `ota` commands (each console open resets the chip = one boot):
  - Start: `ota_0` VALID, `ota_1` UNDEFINED. The rollback build written to `ota_0` (esptool, verified) and selected;
    it booted with `ota_0` still VALID (the entry was already VALID).
  - Unconfirmed: from `ota_0`, `ota copy` into `ota_1` (erase 6.2 s, write 6.2 s, verify 0.17 s), `ota sel 1` →
    `ota_1` NEW, `ota arm` (health gate held). Boot → `ota_1` PENDING_VERIFY, not confirmed. Boot → the bootloader
    went back to `ota_0`: `ota_1` ABORTED, `ota_0` still VALID (untouched). Boot log `[ota_1:PENDING_VERIFY
    ota_0:VALID]`. Passed.
  - Confirmed: `ota sel 1` → NEW → boot → "health gate passed: ver 100 confirmed" → VALID; `ota sel 0` → NEW → boot
    → confirmed → VALID. End state: both slots hold the rollback build, both VALID, booting `ota_0`.
  - Not covered here: the guard's VOL− + TOP from a PENDING_VERIFY slot (needs the real keys; bunko 021 §16), and
    bunko's rollback notice (`bk_ota/try` is set only by a real install, not by `ota sel`).

