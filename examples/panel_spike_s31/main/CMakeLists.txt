# The panel sources are compiled into this spike only; the kiban component's own build is unchanged.
set(PANEL ${CMAKE_CURRENT_LIST_DIR}/../../../components/kiban/src/panel)
idf_component_register(
    SRCS "panel_spike.c" "spike_s3.c" "spike_s4.c" "s5_pattern.c" "s6_pattern.c" "s7_card.c"
         "${PANEL}/plus_power.c" "${PANEL}/plus_bus.c" "${PANEL}/plus_engine.c"
         "${PANEL}/phase_gen.c" "${PANEL}/plus_waveforms.c"
    INCLUDE_DIRS "." "${PANEL}"
    PRIV_REQUIRES console esp_driver_i2c esp_driver_gpio esp_driver_gptimer esp_driver_pcnt esp_driver_dma
                  esp_hal_lcd esp_hal_i2s esp_hal_rmt esp_hal_gpio esp_mm esp_timer app_update esp_psram esp_system
)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
