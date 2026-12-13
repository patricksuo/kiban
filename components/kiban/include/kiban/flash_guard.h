// Internal-flash writes beside the E-Ink 4 Plus panel (design/004 §4.6).
//
// An erase or a write of the internal flash through ESP-IDF's spi_flash disables the cache that code in flash and
// PSRAM are reached through, and holds the other core, for the length of the operation (a 4 KB sector erase: tens
// of ms). The Plus panel has no timing controller: kiban computes every phase of a refresh from PSRAM and hands it
// to the glass each 11.8 ms slot, so a flash operation during a scan leaves phases late and the picture half-driven
// (grey, ghosts, streaks). The guard keeps the two apart: the panel holds it from the first check of the rails to
// the rails verified off (each run of a submit); a product wraps each internal-flash operation (an NVS write, an
// OTA or partition erase or write) in begin / end, a chunk at a time (no more than one 4 KB sector or one 4 KB
// write between begin and end), so that a refresh waits at most one chunk to start and a writer waits at most one
// refresh.
//
// On the E-Ink 4 (its controller drives the glass) both calls return at once.
// Any task may call them, nested on one task (a recursive lock); never around a kiban_panel_submit() of the same
// task (it would wait for itself: the submit takes the guard on its own).
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Blocks while a Plus refresh scans; then holds the guard until kiban_flash_write_end().
void kiban_flash_write_begin(void);
void kiban_flash_write_end(void);

#ifdef __cplusplus
}
#endif
