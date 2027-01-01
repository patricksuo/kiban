// Internal: Metalio E-Ink 4 Plus (ESP32-S31) pins, expander bits and I2C addresses (design/005 §2.3, §3).
// [source] vendor board config (github.com/CloudZao/Metalio-E-INK4-Plus, MIT) VB/config.h; checked on the device
// where research/005 says [measured]. Panel bus pins: src/panel/plus_pins.h.
#pragma once

#define KIBAN_PIN_I2C_SDA     0
#define KIBAN_PIN_I2C_SCL     1
#define KIBAN_PIN_IOEXP_INT   2    // TCA9555 INT, open drain, low while an input changed and was not read
#define KIBAN_PIN_TOUCH_INT   5
#define KIBAN_PIN_LIGHT_COOL  6    // front light, YX6016N cool channel EN / PWM, high = on [source] config.h:100
#define KIBAN_PIN_LIGHT_WARM  7    // front light, YX6016N warm channel EN / PWM, high = on [source] config.h:101
#define KIBAN_PIN_USB_SW      36   // ANA_SW: high = USB-C on USB-Serial/JTAG, low = OTG/HS PHY (research/005)
#define KIBAN_PIN_TOP_KEY     61   // BOOT strap, low = pressed, no board pull-up: internal pull-up required [measured]

// Bluetooth audio module: I2S slave + AT UART [source] config.h:112-119, metalio_e_ink4_plus_board.cc:119 (UART1).
#define KIBAN_AUDIO_PIN_BCLK   42
#define KIBAN_AUDIO_PIN_WS     43
#define KIBAN_AUDIO_PIN_DOUT   44
#define KIBAN_AUDIO_PIN_DIN    45
#define KIBAN_AUDIO_UART_TX    39
#define KIBAN_AUDIO_UART_RX    38
#define KIBAN_AUDIO_UART_PORT  UART_NUM_1
#define KIBAN_AUDIO_MODE_TRIES 3
#define KIBAN_IOEXP_PA_EN      4    // pin number of KIBAN_IOEXP_P0_AMP_EN, for kiban_ioexp_set()

// TCA9555, port 0 (bit n = P0n). P00..P02 belong to the panel power (src/panel/plus_pins.h).
#define KIBAN_IOEXP_P0_MOTOR     (1u << 3)   // high = on
#define KIBAN_IOEXP_P0_AMP_EN    (1u << 4)   // high = amp on; set low only where it is still an input (cold boot)
#define KIBAN_IOEXP_P0_CAM_SCR   (1u << 5)   // camera / screen rail: on if off, never off (design/005 §4.2)
#define KIBAN_IOEXP_P0_PWR_GOOD  (1u << 7)   // input
// TCA9555, port 1 (bit n = P1n). Written: P13 at every boot (low) and by kiban_power_off(); P12 / P14 only at a
// cold boot, high, as the stock firmware (design/005 §4.2).
#define KIBAN_IOEXP_P1_VOL_UP    (1u << 0)   // low = pressed
#define KIBAN_IOEXP_P1_VOL_DOWN  (1u << 1)   // low = pressed
#define KIBAN_IOEXP_P1_SHARED_RST (1u << 2)  // P12 touch / modem / camera reset, high = released; never pulled low
#define KIBAN_IOEXP_P1_PWR_PULSE (1u << 3)   // power-off pulse line, idles LOW [source] VB/config.h:91
#define KIBAN_IOEXP_P1_SHARED_PWR (1u << 4)  // P14 modem + BT + amp rail, high = on; never switched off
#define KIBAN_IOEXP_P1_POWER     (1u << 7)   // low = pressed [measured] research/005

// FT6336U touch controller.
#define KIBAN_TOUCH_ADDR 0x38

// Vendor's rail settle time after a peripheral rail comes on (VB/config.h POWER_RAIL_SETTLE_MS).
#define KIBAN_RAIL_SETTLE_MS 80

// Cell "424860-2000", 2000 mAh [source] VB/config.h battery curve.
#define KIBAN_BOARD_BATTERY_MAH 2000
