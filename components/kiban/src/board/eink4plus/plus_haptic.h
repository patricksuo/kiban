// Internal: the Plus motor and the panel share the expander's output port 0 (design/005 §8, the quiet window).
#pragma once

#include <stdint.h>

// Called by a submit before its quiet window: waits while a pulse started before the submit still holds the motor,
// up to max_ms, then asks it to end at once and waits for its off write (≤ 100 ms more). Returns the ms waited.
uint32_t plus_haptic_settle(uint32_t max_ms);
