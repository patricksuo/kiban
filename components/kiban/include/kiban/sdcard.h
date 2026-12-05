// SD card and FAT VFS. E-Ink 4: SDMMC 1-bit, DAT3 held high. Never formats: a card that does not mount is reported,
// not repaired.
// E-Ink 4 Plus: not in the first round (design/005 §3). The esp_err_t functions return ESP_ERR_NOT_SUPPORTED;
// kiban_sd_card() and kiban_sd_mount_point() are not declared there.
#pragma once

#include "esp_err.h"
#include "sdkconfig.h"
#include "sdmmc_cmd.h"

#ifdef __cplusplus
extern "C" {
#endif

// Requires the panel/SD rail on (kiban_board_init()). mount_point e.g. "/sd".
esp_err_t kiban_sd_mount(const char *mount_point, int max_freq_khz);
esp_err_t kiban_sd_unmount(void);
#if !CONFIG_KIBAN_BOARD_EINK4PLUS
const sdmmc_card_t *kiban_sd_card(void);   // NULL when not mounted
// Mount point given to the current kiban_sd_mount(), NULL when not mounted.
const char *kiban_sd_mount_point(void);
#endif

// Raw block access without a filesystem (used by kiban_usb to export the card over USB).
// Initialises the SDMMC host and the card with the same pins and DAT3 handling as kiban_sd_mount().
// ESP_ERR_INVALID_STATE while the FAT volume is mounted or a raw handle is already open; kiban_sd_mount()
// returns ESP_ERR_INVALID_STATE while a raw handle is open. The card stays owned by kiban: release it with
// kiban_sd_raw_close(), never free it.
esp_err_t kiban_sd_raw_open(int max_freq_khz, sdmmc_card_t **card);
esp_err_t kiban_sd_raw_close(void);

#ifdef __cplusplus
}
#endif
