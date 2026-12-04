// Internal: E-Ink 4 Plus panel pins and expander bits (design/004 §1.1, §4.1).
// Pin numbers are facts from the vendor's board config ([source] VB/config.h:23-42).
#pragma once

// Parallel bus (ESP32-S31 GPIOs). D0..D7 are the LCD_DATA0..7 IOMUX pads (GPIO8..15).
#define PLUS_PIN_D0      8
#define PLUS_PIN_XCL     16   // source shift clock = LCD PCLK (GPIO matrix)
#define PLUS_PIN_XLE     17   // source latch = LCD HSYNC
#define PLUS_PIN_XOE     18   // source output enable, GPIO
#define PLUS_PIN_MODE    19   // gate driver mode, GPIO
#define PLUS_PIN_XSTL    4    // source start pulse = LCD DE
#define PLUS_PIN_SPV     35   // gate start pulse, GPIO
#define PLUS_PIN_BORDER  37   // border bias, GPIO held low
#define PLUS_PIN_CKV     40   // gate clock = RMT

// Shared I2C devices.
#define PLUS_I2C_TCA     0x20   // TCA9555
#define PLUS_I2C_TPS     0x68   // TPS65185

// TCA9555 port 0 bits used by the panel driver. Only these three are ever written by it.
#define PLUS_TCA_VCOM_CTRL  (1u << 0)   // P00
#define PLUS_TCA_PWRUP      (1u << 1)   // P01
#define PLUS_TCA_WAKEUP     (1u << 2)   // P02
#define PLUS_TCA_MOTOR      (1u << 3)   // P03, vibration motor (high = on)
#define PLUS_TCA_PWR_GOOD   (1u << 7)   // P07, input (open drain, pulled up: reads 1 while the TPS sleeps [measured])
#define PLUS_TCA_CTRL_MASK  (PLUS_TCA_VCOM_CTRL | PLUS_TCA_PWRUP | PLUS_TCA_WAKEUP)
