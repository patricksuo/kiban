# The bench of examples/bench (same sources) built for the E-Ink 4 Plus (ESP32-S31). Target-specific parts of
# bench_main.c sit behind CONFIG_IDF_TARGET_*; this build uses no kiban component, only the panel pin numbers.
set(BENCH ${CMAKE_CURRENT_LIST_DIR}/../../bench/main)
set(PANEL ${CMAKE_CURRENT_LIST_DIR}/../../../components/kiban/src/panel)
idf_component_register(
    SRCS "${BENCH}/bench_main.c" "${BENCH}/bench_core.c"
    INCLUDE_DIRS "${BENCH}" "${PANEL}"
    PRIV_REQUIRES console fatfs sdmmc esp_driver_sdmmc esp_driver_gpio esp_timer heap esp_hw_support esp_rom esp_psram
                  spi_flash esp_driver_dma
)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wextra -Wshadow)
