// USB drive mode on the E-Ink 4 Plus (ESP32-S31): the SD card exported as USB mass storage on the S31's
// high-speed OTG controller and its internal UTMI PHY, which TinyUSB sets up itself. The USB-C port reaches either
// that PHY or USB-Serial/JTAG through an analog switch on GPIO36 (kiban_board_usb_route_otg).
// Facts from the vendor firmware (read as facts only, CloudZao/Metalio-E-INK4-Plus main/boards/common/storage/
// usb_virtual_disk.cc): TinyUSB high-speed config with skip_setup = false on the S31 (:637-647), a full-speed and a
// high-speed configuration descriptor (MSC endpoints 64 / 512 B, :150-158); start: install, soft disconnect,
// 250 ms, GPIO36 low, 100 ms, medium ready, soft connect (:700-746); stop: disconnect, uninstall, SD back, then
// USB-Serial/JTAG: its bus clock on, pad off, GPIO36 high, 250 ms, PHY defaults, pad on, 100 ms (:257-268, :751-760).
// The code is our own; descriptors, delays and the order follow those facts. MSC handling (raw card, host eject,
// never format) is the same as the E-Ink 4's (usb_drive.c).
#include "kiban_usb/usb_drive.h"

#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/usb_serial_jtag_ll.h"
#include "kiban/board.h"
#include "kiban/sdcard.h"
#include "sdkconfig.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_msc.h"

#if !CONFIG_IDF_TARGET_ESP32S31
#error "usb_drive_s31.c is the E-Ink 4 Plus (ESP32-S31) implementation"
#endif
#if !CONFIG_TINYUSB_MSC_ENABLED
#error "kiban_usb needs CONFIG_TINYUSB_MSC_ENABLED=y in the product's sdkconfig.defaults"
#endif

static const char *TAG = "kiban.usb";

#define DRAIN_MS       200   // deferred MSC writes reach the card between the detach and the uninstall
#define DISCONNECT_MS  250   // vendor kUsbDisconnectMs
#define SETTLE_MS      100   // vendor kUsbRouteSettleMs
#define AFTER_STOP_MS  150   // vendor teardown, before the medium goes back

static bool s_active;
static bool s_broken;                 // teardown failed: refuse to start until reboot
static volatile bool s_host_mounted;  // written by the TinyUSB task
static volatile bool s_host_ejected;
static tinyusb_msc_storage_handle_t s_storage;
static char s_remount[16];
static int s_freq_khz;

enum { ITF_MSC = 0, ITF_TOTAL };
enum { EP_MSC_OUT = 0x01, EP_MSC_IN = 0x81 };
#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_MSC_DESC_LEN)

static const tusb_desc_device_t s_device_desc = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = 0x00,
    .bDeviceSubClass = 0x00,
    .bDeviceProtocol = 0x00,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = TINYUSB_ESPRESSIF_VID,
    .idProduct = 0x4002,
    .bcdDevice = 0x0100,
    .iManufacturer = 0x01,
    .iProduct = 0x02,
    .iSerialNumber = 0x03,
    .bNumConfigurations = 0x01,
};

static const uint8_t s_fs_config_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_TOTAL, 0, CONFIG_TOTAL_LEN, 0, 100),
    TUD_MSC_DESCRIPTOR(ITF_MSC, 0, EP_MSC_OUT, EP_MSC_IN, 64),
};

static const uint8_t s_hs_config_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_TOTAL, 0, CONFIG_TOTAL_LEN, 0, 100),
    TUD_MSC_DESCRIPTOR(ITF_MSC, 0, EP_MSC_OUT, EP_MSC_IN, 512),
};

static const char *s_strings[] = {
    (const char[]){0x09, 0x04},  // English
    "kiban",
    "E-Ink 4 Plus SD card",
    "000001",
    "MSC",
};

// The port back on USB-Serial/JTAG, so the host sees a fresh attach of the console.
static void route_to_usj(void)
{
    usb_serial_jtag_ll_enable_bus_clock(true);
    usb_serial_jtag_ll_phy_enable_pad(false);
    kiban_board_usb_route_otg(false);
    vTaskDelay(pdMS_TO_TICKS(DISCONNECT_MS));
    usb_serial_jtag_ll_phy_set_defaults();
    usb_serial_jtag_ll_phy_enable_pad(true);
    vTaskDelay(pdMS_TO_TICKS(SETTLE_MS));
}

static void usb_event_cb(tinyusb_event_t *event, void *arg)
{
    (void)arg;
    if (event->id == TINYUSB_EVENT_ATTACHED) s_host_mounted = true;
    else if (event->id == TINYUSB_EVENT_DETACHED) s_host_mounted = false;
}

// As on the E-Ink 4: after a host eject esp_tinyusb takes the medium back for the app (never formats), so the
// host sees "medium not present" and does not remount it; that is the signal to stop.
static void msc_event_cb(tinyusb_msc_storage_handle_t handle, tinyusb_msc_event_t *event, void *arg)
{
    (void)handle;
    (void)arg;
    if (event->id == TINYUSB_MSC_EVENT_MOUNT_COMPLETE || event->id == TINYUSB_MSC_EVENT_FORMAT_REQUIRED ||
        event->id == TINYUSB_MSC_EVENT_MOUNT_FAILED)
        s_host_ejected = true;
    if (event->id != TINYUSB_MSC_EVENT_MOUNT_COMPLETE) ESP_LOGW(TAG, "msc event %d", (int)event->id);
}

static esp_err_t sd_restore(void)
{
    if (s_broken) return ESP_ERR_INVALID_STATE;
    kiban_sd_raw_close();
    if (!s_remount[0]) return ESP_OK;
    esp_err_t err = kiban_sd_mount(s_remount, s_freq_khz);
    if (err != ESP_OK) ESP_LOGE(TAG, "remount %s failed: %s", s_remount, esp_err_to_name(err));
    return err;
}

static void msc_release(void)
{
    if (s_storage) {
        if (tinyusb_msc_delete_storage(s_storage) != ESP_OK) {
            ESP_LOGE(TAG, "msc storage not released");
            s_broken = true;
            return;
        }
        s_storage = NULL;
    }
    tinyusb_msc_uninstall_driver();
}

esp_err_t kiban_usb_drive_start(void)
{
    if (s_active) return ESP_OK;
    ESP_RETURN_ON_FALSE(!s_broken, ESP_ERR_INVALID_STATE, TAG, "previous stop failed; reboot first");

    const sdmmc_card_t *mounted = kiban_sd_card();
    const char *mp = kiban_sd_mount_point();
    s_remount[0] = '\0';
    s_freq_khz = 0;
    if (mounted && mp) {
        strncpy(s_remount, mp, sizeof s_remount - 1);
        s_remount[sizeof s_remount - 1] = '\0';
        s_freq_khz = mounted->host.max_freq_khz;
    }
    esp_err_t err = kiban_sd_unmount();
    if (err != ESP_OK) ESP_LOGW(TAG, "unmount: %s", esp_err_to_name(err));
    sdmmc_card_t *card = NULL;
    err = kiban_sd_raw_open(s_freq_khz, &card);
    if (err != ESP_OK) {
        sd_restore();
        return err;
    }

    const tinyusb_msc_driver_config_t drv = {
        .user_flags.auto_mount_off = 0,
        .callback = msc_event_cb,
    };
    err = tinyusb_msc_install_driver(&drv);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "msc driver: %s", esp_err_to_name(err));
        sd_restore();
        return err;
    }
    tinyusb_msc_storage_config_t st = {
        .medium.card = card,
        .mount_point = TINYUSB_MSC_STORAGE_MOUNT_USB,
        .fat_fs = {.base_path = "/kiban_usb", .do_not_format = true, .config = {.format_if_mount_failed = false, .max_files = 1}},
    };
    err = tinyusb_msc_new_storage_sdmmc(&st, &s_storage);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "msc storage: %s", esp_err_to_name(err));
        s_storage = NULL;
        tinyusb_msc_uninstall_driver();
        sd_restore();
        return err;
    }

    // TinyUSB sets up the UTMI PHY itself (skip_setup = false). The port still goes to USB-Serial/JTAG here.
    tinyusb_config_t cfg = TINYUSB_CONFIG_HIGH_SPEED(usb_event_cb, NULL);
    cfg.descriptor.device = &s_device_desc;
    cfg.descriptor.full_speed_config = s_fs_config_desc;
    cfg.descriptor.high_speed_config = s_hs_config_desc;
    cfg.descriptor.string = s_strings;
    cfg.descriptor.string_count = sizeof s_strings / sizeof s_strings[0];
    s_host_mounted = false;
    s_host_ejected = false;
    err = tinyusb_driver_install(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "tinyusb: %s", esp_err_to_name(err));
        msc_release();
        sd_restore();
        return err;
    }
    // Detach, switch the cable to the OTG PHY, then attach: the host sees one clean attach of the drive.
    tud_disconnect();
    vTaskDelay(pdMS_TO_TICKS(DISCONNECT_MS));
    kiban_board_usb_route_otg(true);   // from here the console is gone until route_to_usj()
    vTaskDelay(pdMS_TO_TICKS(SETTLE_MS));
    tud_connect();
    s_active = true;
    ESP_LOGI(TAG, "drive mode on (high-speed OTG PHY)");
    return ESP_OK;
}

esp_err_t kiban_usb_drive_stop(void)
{
    if (!s_active) {
        if (kiban_board_usb_routed_otg()) route_to_usj();
        return ESP_OK;
    }
    tud_disconnect();
    vTaskDelay(pdMS_TO_TICKS(DRAIN_MS));
    esp_err_t first = tinyusb_driver_uninstall();   // also removes the UTMI PHY it created
    if (first != ESP_OK) {
        ESP_LOGE(TAG, "tinyusb uninstall: %s", esp_err_to_name(first));
        s_broken = true;
    }
    vTaskDelay(pdMS_TO_TICKS(AFTER_STOP_MS));
    s_active = false;
    s_host_mounted = false;
    s_host_ejected = false;
    esp_err_t err;
    if (s_broken) {
        ESP_LOGE(TAG, "usb teardown incomplete; SD left unmounted until reboot");
        err = ESP_ERR_INVALID_STATE;
    } else {
        msc_release();
        if (s_broken) ESP_LOGE(TAG, "usb teardown incomplete; SD left unmounted until reboot");
        err = sd_restore();   // the vendor reclaims the card before giving the port back
    }
    route_to_usj();           // on every path
    return err;
}

bool kiban_usb_drive_active(void) { return s_active; }

bool kiban_usb_host_mounted(void) { return s_active && s_host_mounted; }

bool kiban_usb_host_ejected(void) { return s_active && s_host_ejected; }
