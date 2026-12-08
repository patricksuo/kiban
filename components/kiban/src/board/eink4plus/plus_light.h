// Internal: the Plus front light's board hooks (light.c; design/007).
#pragma once

#include "esp_err.h"

// End of kiban_board_init(), after the rail bring-up: both pins low outputs, the lock, the esp_restart() handler
// that forces them low. LEDC is set up at the first kiban_light_set() with a brightness above 0.
esp_err_t plus_light_init(void);
// Both pins low now, without the lock (power-off, the restart handler): the PWM stopped at idle level 0.
void plus_light_force_low(void);
// Light sleep: the light off before it (LEDC's default sleep mode gives no output while asleep, design/007), the last
// values restored after it.
void plus_light_suspend(void);
void plus_light_resume(void);
