# E-Ink 4 (ESP32-S3): TinyUSB mass storage. E-Ink 4 Plus (ESP32-S31): a stub until the Plus SD round
# (design/005 §3); chosen by target because requirements are collected before the configuration exists.
if(IDF_TARGET STREQUAL "esp32s31")
    idf_component_register(
        SRCS "src/usb_drive_stub.c"
        INCLUDE_DIRS "include"
        REQUIRES kiban
    )
else()
    idf_component_register(
        SRCS "src/usb_drive.c"
        INCLUDE_DIRS "include"
        REQUIRES kiban
        PRIV_REQUIRES log freertos esp_hw_support esp_hal_usb sdmmc espressif__esp_tinyusb
    )
endif()
