// E-Ink 4 Plus: USB drive mode comes with the Plus SD round (design/005 §3, B7). The vendor runs a USB SD reader on
// the S31's high-speed UTMI port, switched by GPIO36 [source]; until kiban does, start refuses and stop is a no-op,
// so a product builds and runs unchanged.
#include "kiban_usb/usb_drive.h"

esp_err_t kiban_usb_drive_start(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t kiban_usb_drive_stop(void) { return ESP_OK; }   // nothing to route back: the port never left USJ
bool kiban_usb_drive_active(void) { return false; }
bool kiban_usb_host_mounted(void) { return false; }
bool kiban_usb_host_ejected(void) { return false; }
