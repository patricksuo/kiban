// Internal: raw key sampling, one implementation per board (src/board/<board>/keys_hw.c). keys.c does the
// debouncing, long presses and the cover keys (through touch.h).
#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "kiban/keys.h"

// Configure the key GPIOs. Called by kiban_keys_init().
esp_err_t kiban_keys_hw_init(void);

// Fill raw[] for POWER, AI, VOL_UP and VOL_DOWN (true = pressed). On an isolated read failure of an expander
// key, its value from prev[] is kept.
void kiban_keys_hw_sample(bool raw[KIBAN_KEY_COUNT], const bool prev[KIBAN_KEY_COUNT]);

// True while this board keeps other I2C off the bus (the Plus while its panel refreshes, design/005 §8).
// kiban_keys_hw_sample() then makes no transfer, and keys.c does not read the touch controller.
bool kiban_keys_hw_bus_quiet(void);
