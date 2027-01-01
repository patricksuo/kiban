# One component, two boards (design/005 §1). Requirements are collected before the configuration exists
# (early expansion), so they follow IDF_TARGET; the sources follow CONFIG_KIBAN_BOARD_*.
set(srcs "src/i2c_dev.c" "src/ioexp.c" "src/sensors.c" "src/charger.c" "src/battery.c" "src/battery_soc.c"
         "src/charge_gate.c" "src/keys.c" "src/light_duty.c" "src/flash_guard.c" "src/audio.c")
set(board "")
set(panel "")

if(IDF_TARGET STREQUAL "esp32s31")
    set(priv_req log freertos esp_timer heap esp_system esp_hw_support esp_driver_gptimer esp_driver_dma
                 esp_hal_lcd esp_hal_i2s esp_hal_rmt esp_hal_gpio esp_hal_usb esp_mm esp_driver_ledc
                 esp_driver_i2s esp_driver_uart)
else()
    set(priv_req log freertos esp_timer esp_driver_spi heap esp_driver_i2s esp_driver_uart esp_hal_usb)
endif()

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(CONFIG_KIBAN_BOARD_EINK4)
        set(board "eink4")
        list(APPEND srcs "src/board/eink4/board.c" "src/board/eink4/epd.c" "src/board/eink4/touch.c"
                         "src/board/eink4/sdcard.c" "src/board/eink4/haptic.c"
                         "src/board/eink4/power.c" "src/board/eink4/keys_hw.c" "src/board/eink4/light.c")
    elseif(CONFIG_KIBAN_BOARD_EINK4PLUS)
        set(board "eink4plus")
        set(panel "src/panel/plus_power.c" "src/panel/plus_bus.c" "src/panel/plus_engine.c"
                  "src/panel/phase_gen.c" "src/panel/plus_waveforms.c" "src/panel/plus_requirements.c"
                  "src/panel/panel.c")
        list(APPEND srcs "src/board/eink4plus/board.c" "src/board/eink4plus/touch.c"
                         "src/board/eink4plus/haptic.c" "src/board/eink4plus/power.c"
                         "src/board/eink4plus/keys_hw.c"
                         "src/board/eink4plus/sdcard.c" "src/board/eink4plus/light.c" ${panel})
    else()
        message(FATAL_ERROR "kiban: no board selected (CONFIG_KIBAN_BOARD_*)")
    endif()
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src" "src/board/${board}" "src/panel"
    REQUIRES esp_driver_i2c esp_driver_gpio esp_driver_sdmmc sdmmc fatfs
    PRIV_REQUIRES ${priv_req}
)

if(panel)
    # phase_line() fits the 11.76 ms phase period only with -O2 (design/004 §3.3).
    set_source_files_properties(${panel} PROPERTIES COMPILE_OPTIONS "-O2")
endif()
