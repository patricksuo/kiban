// Vibration motor on TCA9555 P03 (high = on) [measured] research/005: one-byte write of output port 0 under the
// expander's lock (ioexp_port.h), so it cannot race the panel power bits on the same port.
#include "kiban/haptic.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ioexp_port.h"
#include "pins.h"

esp_err_t kiban_haptic_pulse(uint32_t ms)
{
    if (ms > 1000) ms = 1000;
    esp_err_t err = kiban_ioexp_port_update(0, KIBAN_IOEXP_P0_MOTOR, KIBAN_IOEXP_P0_MOTOR);
    if (err != ESP_OK) {
        kiban_ioexp_port_update(0, KIBAN_IOEXP_P0_MOTOR, 0);
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(ms));
    return kiban_ioexp_port_update(0, KIBAN_IOEXP_P0_MOTOR, 0);
}
