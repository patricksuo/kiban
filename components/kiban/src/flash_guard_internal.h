// The panel's side of the flash guard (kiban/flash_guard.h): the same lock the writers take.
#pragma once

void kiban_flash_guard_take(void);
void kiban_flash_guard_give(void);
