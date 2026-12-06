// E-Ink 4 Plus SD card: SDMMC slot 0, 4-bit, through the IOMUX (the S31's slot-0 pins are CLK 24, CMD 25,
// D0-D3 20-23, which are the board's wiring [source] VB/config.h:105-110, IDF esp_hal_sd/esp32s31 sdmmc_pins.h).
// Facts from the vendor firmware (read as facts only, VD/../storage/SdCardManager.cc): 4-bit width, the
// internal pull-ups, no power-enable or card-detect line, no LDO for the IO voltage (IDF: SDMMC IO power is
// external on the S31), never formatted, and transfers bounced through a 4 KiB buffer in internal RAM (the vendor
// keeps the SDMMC DMA off PSRAM on the S31). Never formats: a card that does not mount is reported, not repaired.
// Raw access (kiban_sd_raw_open/close, USB drive mode) uses the same host and slot configuration as the mount.
#include "kiban/sdcard.h"

#include <stdlib.h>
#include <string.h>

#include "driver/sdmmc_host.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_vfs_fat.h"

static const char *TAG = "kiban.sd";
static sdmmc_card_t *s_card;       // FAT mount (owned by the VFS layer)
static sdmmc_card_t *s_raw;        // raw open (owned here)
static char s_mount[16];
static void *s_bounce;             // internal DMA bounce buffer, allocated once and kept

#define BOUNCE_BYTES 4096

// Only buffers in internal RAM go to the DMA directly; anything else is bounced through s_bounce.
static bool check_buffer(int slot, const void *buf, size_t size)
{
    return esp_ptr_internal(buf) && sdmmc_host_check_buffer_alignment(slot, buf, size);
}

// Host and slot configuration shared by the FAT mount and the raw open.
static esp_err_t sd_config(int max_freq_khz, sdmmc_host_t *host, sdmmc_slot_config_t *slot)
{
    if (!s_bounce) {
        // 64 B: at least a cache line on the S31, more than the DMA's 4 B.
        s_bounce = heap_caps_aligned_alloc(64, BOUNCE_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        ESP_RETURN_ON_FALSE(s_bounce, ESP_ERR_NO_MEM, TAG, "bounce buffer");
    }
    *host = (sdmmc_host_t)SDMMC_HOST_DEFAULT();   // slot 0 on the S31
    host->max_freq_khz = max_freq_khz > 0 ? max_freq_khz : SDMMC_FREQ_DEFAULT;
    host->check_buffer_alignment = check_buffer;
    host->dma_aligned_buffer = s_bounce;
    host->unaligned_multi_block_rw_max_chunk_size = BOUNCE_BYTES / 512;
    *slot = (sdmmc_slot_config_t)SDMMC_SLOT_CONFIG_DEFAULT();
    slot->width = 4;
    slot->flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    return ESP_OK;
}

esp_err_t kiban_sd_mount(const char *mount_point, int max_freq_khz)
{
    if (s_card) return ESP_OK;
    if (s_raw) return ESP_ERR_INVALID_STATE;
    ESP_RETURN_ON_FALSE(mount_point, ESP_ERR_INVALID_ARG, TAG, "mount point");
    sdmmc_host_t host;
    sdmmc_slot_config_t slot;
    ESP_RETURN_ON_ERROR(sd_config(max_freq_khz, &host, &slot), TAG, "config");
    const esp_vfs_fat_sdmmc_mount_config_t mcfg = {
        .format_if_mount_failed = false,   // never format
        .max_files = CONFIG_KIBAN_SD_MAX_FILES,
        .allocation_unit_size = 0,
    };
    strncpy(s_mount, mount_point, sizeof s_mount - 1);
    s_mount[sizeof s_mount - 1] = '\0';
    esp_err_t err = esp_vfs_fat_sdmmc_mount(s_mount, &host, &slot, &mcfg, &s_card);
    if (err != ESP_OK) {
        s_card = NULL;
        ESP_LOGE(TAG, "mount failed: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "mounted %s: %s, %llu MB, %d-bit, %d kHz", s_mount, s_card->cid.name,
             (unsigned long long)s_card->csd.capacity * s_card->csd.sector_size / (1024 * 1024),
             1 << s_card->log_bus_width, s_card->real_freq_khz);
    return ESP_OK;
}

esp_err_t kiban_sd_unmount(void)
{
    if (!s_card) return ESP_OK;
    esp_err_t err = esp_vfs_fat_sdcard_unmount(s_mount, s_card);
    s_card = NULL;
    return err;
}

const sdmmc_card_t *kiban_sd_card(void) { return s_card; }

const char *kiban_sd_mount_point(void) { return s_card ? s_mount : NULL; }

// Same as the FAT VFS layer's host deinit (fatfs/vfs/vfs_fat_sdmmc.c call_host_deinit).
static esp_err_t host_deinit(const sdmmc_host_t *host)
{
    return (host->flags & SDMMC_HOST_FLAG_DEINIT_ARG) ? host->deinit_p(host->slot) : host->deinit();
}

esp_err_t kiban_sd_raw_open(int max_freq_khz, sdmmc_card_t **card)
{
    ESP_RETURN_ON_FALSE(card, ESP_ERR_INVALID_ARG, TAG, "card");
    *card = NULL;
    ESP_RETURN_ON_FALSE(!s_card && !s_raw, ESP_ERR_INVALID_STATE, TAG, "card in use");
    sdmmc_host_t host;
    sdmmc_slot_config_t slot;
    ESP_RETURN_ON_ERROR(sd_config(max_freq_khz, &host, &slot), TAG, "config");
    sdmmc_card_t *c = calloc(1, sizeof *c);
    ESP_RETURN_ON_FALSE(c, ESP_ERR_NO_MEM, TAG, "no memory");
    esp_err_t err = host.init();
    if (err != ESP_OK) goto fail_free;
    err = sdmmc_host_init_slot(host.slot, &slot);
    if (err != ESP_OK) goto fail_host;
    err = sdmmc_card_init(&host, c);
    if (err != ESP_OK) goto fail_host;
    s_raw = c;
    *card = c;
    ESP_LOGI(TAG, "raw open: %s, %d-bit, %d kHz", c->cid.name, 1 << c->log_bus_width, c->real_freq_khz);
    return ESP_OK;
fail_host:
    host_deinit(&host);
fail_free:
    free(c);
    ESP_LOGE(TAG, "raw open failed: %s", esp_err_to_name(err));
    return err;
}

esp_err_t kiban_sd_raw_close(void)
{
    if (!s_raw) return ESP_OK;
    esp_err_t err = host_deinit(&s_raw->host);
    free(s_raw);
    s_raw = NULL;
    return err;
}
