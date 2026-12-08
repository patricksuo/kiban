// Internal: the Plus front light's board hooks (light.c; design/007).
#pragma once

#include "esp_err.h"

// End of kiban_board_init(), after the rail bring-up: LEDC's timer and both channels configured at duty 0 and stopped
// at idle level 0 (both pins low, never plain GPIO outputs first: light.c), the lock, the esp_restart() handler that
// forces them low.
esp_err_t plus_light_init(void);
// Both pins low now, without the lock (power-off, the restart handler): the PWM stopped at idle level 0. Nothing
// before plus_light_init() (the pins are not kiban's yet).
void plus_light_force_low(void);
// Light sleep: the light off before it (LEDC's default sleep mode gives no output while asleep, design/007), the last
// values restored after it.
void plus_light_suspend(void);
void plus_light_resume(void);
