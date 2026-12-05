// Key escapes and boot evidence for probe_s31 (guard.c).
#pragma once
void guard_record_boot(void);    // call once, right after kiban_board_init()
void guard_print(void);          // the boot ring
void guard_note_poweroff(void);  // count a kiban_power_off() call
void guard_start(void);          // the key-watching task
