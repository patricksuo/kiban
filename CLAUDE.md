# CLAUDE.md — kiban

## What

Board SDK for the Metalio E-Ink 4: ESP-IDF components, **pure C (no C++)**. Consumed by the product
firmwares bunko (reader) and manabu (learning device) via `idf_component.yml`. Board logic from the
vendor firmware and FreeInk SDK (both MIT) was ported into C with attribution for the E-Ink 4; GPL code is not used.
Third-party code is taken with great caution: new work takes data (e.g. the E-Ink 4 Plus waveform tables, with
their notices) and facts only, and the code is written from scratch; any new third-party code is listed to the
user first.

This repo is **public**. Never commit personal data, local absolute paths, device identity, Wi-Fi
credentials, flash dumps, or names of the user's other projects.

## Language

Docs, code comments and commit messages in English. Conversation with the user in Chinese.

## Rules

- Discuss before implementing: no implementation without the user's explicit go; list any decision made on their behalf.
- ⛔ Charger (CX25601N): only `kiban_charger_apply()` / `kiban_charger_set_enabled()` write it (VREG, ICHG, EN_TERM,
  EN_CHG/HIZ/WDT). **VREG capped at 4200 mV** until the cell's rated charge voltage is confirmed; ICHG 480 mA default,
  max 960 mA; fail closed (user decisions 2026-11-18). No other charger register writes.
- ⛔ Never `espefuse burn*`. esptool without `--baud 921600`. E-Ink 4: never write the bootloader. The device runs the kiban
  partition table v2 (`partitions/kiban_16mb_v2.csv`): apps go to `ota_0` @ `0x40000` (or `ota_1` @ `0x4c0000`), e.g.
  `esptool --after watchdog-reset write-flash 0x40000 build/<app>.bin`. Never write `0x9000`–`0xCFFF` (`vendor_nvs`).
  Changing the table needs an explicit decision.
- E-Ink 4 Plus (ESP32-S31): the bootloader @ `0x2000` is our IDF 6.1.1 build in QIO with
  `CONFIG_BOOTLOADER_REGION_PROTECTION_ENABLE=n` (required: the stock app in `ota_0` would hang under a bootloader
  that programs PMA, research/005); the stock partition table stays. Experiments go to `ota_1` @ `0x580000` and boot
  via `otatool.py switch_ota_partition --slot 1`; `--slot 0` returns to the stock app. Leave ROM download mode with
  `--after watchdog-reset` (an RTS hard reset keeps the S31 in download mode). Opening the console on macOS resets
  the chip, so never auto-reconnect a reader to an app that re-enumerates USB (the stock app does at ~1.9 s).
  The stock bootloader (24 KB) and the full stock backup are kept outside this repo; writing the 24 KB back to
  `0x2000` restores the stock boot path. Apps on this board drive GPIO36 (ANA_SW) high at boot, as the vendor does.
- The public API is the contract for both products: changing it requires stating the impact on bunko/manabu and bumping the version.
- No product logic (layout, UI, content, playback policy).
- Third-party repos are read-only references, shallow-cloned into `vendor/` (gitignored).

## Docs

- `docs/research/NNN_name.md`: hardware / board research. `docs/design/NNN_name.md`: kiban's own designs.
- Evidence tags: `[measured]` read from this device · `[source]` third-party code with file:line ·
  `[community]` README/docs/issues · `[inference]` our judgement · `[to-verify]`. Never state inference as fact.
- Describe the current state only, not how it got there (history lives in git log).
