// Internal: Metalio E-Ink 4 (ESP32-S3) pins, expander bits and I2C addresses (design/005 §2.3).
// Each board has its own pins.h; the component adds src/board/<board>/ to the private include path.
#pragma once

// ESP32-S3 pins [source] vendor firmware config.h, FreeInk MetalioEInk4Board.h.
#define KIBAN_PIN_I2C_SDA     41
#define KIBAN_PIN_I2C_SCL     42
#define KIBAN_PIN_BOOT_KEY    0
#define KIBAN_PIN_POWER_KEY   3
#define KIBAN_PIN_TOUCH_INT   1
#define KIBAN_PIN_IOEXP_INT   2
#define KIBAN_PIN_MOTOR       44
#define KIBAN_PIN_SD_DAT3     46   // input-only; must read high before SD init

// SSD1677 panel. DC/RST follow the vendor's runnable config.h (DC13/RST18), which FreeInk also uses;
// the vendor pin spreadsheet has them swapped.
#define KIBAN_EPD_PIN_SCLK  14
#define KIBAN_EPD_PIN_MOSI  8
#define KIBAN_EPD_PIN_CS    45
#define KIBAN_EPD_PIN_DC    13
#define KIBAN_EPD_PIN_RST   18
#define KIBAN_EPD_PIN_BUSY  9   // high = busy

// TCA9555 pin map [source] vendor firmware IOExpander.hpp:46-57, FreeInk MetalioEInk4Board.h:12-20.
// Pin numbers 0..15: 0..7 = P0.0..P0.7, 8..15 = P1.0..P1.7.
#define KIBAN_IOEXP_USB_MUX_SEL   0   // high = ESP USB (flash/debug), low = camera
#define KIBAN_IOEXP_PA_SWITCH     1   // 0 = ESP audio, 1 = 4G voice
#define KIBAN_IOEXP_MODEM_RST     3
#define KIBAN_IOEXP_PA_EN         4   // amplifier enable
#define KIBAN_IOEXP_PANEL_SD_PWR  5   // panel socket + SD card rail
#define KIBAN_IOEXP_MAIN_PWR      6   // main peripheral rail (BT audio module, modem)
#define KIBAN_IOEXP_VOL_DOWN      7   // input, active low
#define KIBAN_IOEXP_VOL_UP        8   // input, active low
#define KIBAN_IOEXP_TOUCH_RST     9   // active low
#define KIBAN_IOEXP_PWR_KEY_PULSE 11  // idle high; pulse train = power-off request to the PMIC
#define KIBAN_IOEXP_ACCEL_INT     12  // input

// SD card over SDMMC 1-bit, DAT3 = GPIO46 held high.
#define KIBAN_SD_PIN_CLK  38
#define KIBAN_SD_PIN_CMD  40
#define KIBAN_SD_PIN_D0   39
#define KIBAN_SD_PIN_DAT3 46

// Bluetooth audio module: I2S slave + AT UART.
#define KIBAN_AUDIO_PIN_BCLK   6
#define KIBAN_AUDIO_PIN_WS     43
#define KIBAN_AUDIO_PIN_DOUT   7
#define KIBAN_AUDIO_PIN_DIN    17
#define KIBAN_AUDIO_UART_TX    48
#define KIBAN_AUDIO_UART_RX    47
#define KIBAN_AUDIO_UART_PORT  UART_NUM_2
#define KIBAN_AUDIO_MODE_TRIES 1

// CST816S touch controller.
#define KIBAN_TOUCH_ADDR 0x15

// Cell capacity: ~1000 mAh [community] (comparisontabl.es), unverified on the device.
#define KIBAN_BOARD_BATTERY_MAH 1000
