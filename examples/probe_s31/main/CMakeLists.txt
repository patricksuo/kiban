idf_component_register(
    SRCS "probe_s31.c"
    PRIV_REQUIRES console esp_driver_i2c esp_driver_gpio esp_timer app_update esp_psram spi_flash esp_system kiban
)
