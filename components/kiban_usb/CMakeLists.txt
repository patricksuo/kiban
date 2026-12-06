# TinyUSB mass storage. E-Ink 4 (ESP32-S3): the full-speed OTG PHY shared with USB-Serial/JTAG (usb_drive.c).
# E-Ink 4 Plus (ESP32-S31): the high-speed OTG controller and its UTMI PHY, the port switched by GPIO36
# (usb_drive_s31.c). Chosen by target because requirements are collected before the configuration exists.
if(IDF_TARGET STREQUAL "esp32s31")
    set(src "src/usb_drive_s31.c")
else()
    set(src "src/usb_drive.c")
endif()
idf_component_register(
    SRCS ${src}
    INCLUDE_DIRS "include"
    REQUIRES kiban
    PRIV_REQUIRES log freertos esp_hw_support esp_hal_usb sdmmc espressif__esp_tinyusb
)
