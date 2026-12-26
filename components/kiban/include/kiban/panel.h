// Product-facing e-paper interface (design/004 §5). Today implemented on the E-Ink 4 Plus only: the bare
// E0470A14-AF glass driven by kiban over the parallel bus with the TPS65185 (design/004). The E-Ink 4 keeps
// kiban/epd.h until a third board comes (design/004 §5.0).
//
// Not thread-safe: one owner task calls every function. kiban_panel_init() creates a phase worker and a refresh
// coordinator, one on each core, and the frame conversion's task (design/004 Q1, 002 §2 exception).
#pragma once

#if defined(ESP_PLATFORM)
#include "sdkconfig.h"
#if !CONFIG_KIBAN_BOARD_EINK4PLUS
#error "kiban/panel.h is for the E-Ink 4 Plus; the E-Ink 4 uses kiban/epd.h (design/004 §5.0)"
#endif
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Refreshes named by purpose (design/004 §3.2).
typedef enum {
    KIBAN_PANEL_CLEAN = 0,   // flashing full clear to any image (GC16 on the Plus)
    KIBAN_PANEL_GRAY,        // gray content; unchanged white stays still (GL16)
    KIBAN_PANEL_FAST,        // mono page turns and UI; the image is thresholded to paper / full ink (DU)
    KIBAN_PANEL_MODE_COUNT
} kiban_panel_mode_t;

// Portrait pixels. w == 0 or h == 0 means the whole screen.
typedef struct {
    int16_t x, y, w, h;
} kiban_rect_t;

typedef struct {
    uint16_t width, height;     // portrait; Plus 684 x 1216
    uint16_t ppi;               // Plus ~297 [inference: 4.7" diagonal]
    uint8_t fb_bpp;             // frame format of kiban_panel_submit(); Plus 4
    uint8_t levels;             // distinct gray levels with the current level map; Plus 16 (design/004 §6, S7)
    uint8_t modes;              // bit (1 << kiban_panel_mode_t) per supported mode
    uint8_t region_modes;       // modes that honour a region; the others refresh the whole screen
    uint8_t align_x, align_y;   // region alignment in portrait pixels; kiban widens a region to it
    uint16_t typ_ms[KIBAN_PANEL_MODE_COUNT];   // typical duration, power-up to rails off, at room temperature
} kiban_panel_caps_t;

// Zero fields take the defaults.
typedef struct {
    uint16_t vcom_mv;           // |VCOM| in mV; default 1200 (the vendor's value, used in S1-S9)
    uint32_t period_us;         // phase period; default and minimum 11765 (85 Hz): only slower is allowed
    bool worker_on_core0;       // the phase worker on core 0 instead of core 1 (default); a second kiban task
                                // (the refresh coordinator) runs on the other core
    bool glass_settled;         // the glass holds a whole image, its last refresh completed (a start after an orderly
                                // power-off): the first submit clears it with one GC16 (every pixel to black, then
                                // to white) instead of the recovery's push frames. After a crash, a watchdog or any
                                // doubt leave it false. A later abort always gets the full recovery
    uint8_t worker_prio;        // default configMAX_PRIORITIES - 2 (the coordinator runs at configMAX_PRIORITIES - 1)
} kiban_panel_config_t;

typedef struct {
    kiban_panel_mode_t mode;
    kiban_rect_t region;        // after widening to the alignment
    bool recovered;             // the glass state was unknown: recovery ran, then the whole frame with CLEAN
    int8_t temp_c;              // TPS65185 thermistor at power-up
    bool temp_out_of_range;     // outside 0-50 °C (the tables' range); the refresh ran anyway (design/004 Q7)
    uint16_t power_up_ms, scan_ms, power_down_ms;
    uint16_t phases;            // phases scanned
    uint16_t late;              // slots that scanned a no-drive frame because the phase was not ready
    uint16_t refused;           // bus starts refused (previous frame still running)
    uint16_t underruns;         // DMA underruns
    bool aborted;               // stopped by a fault or by timeout_ms; the glass state is now unknown
    esp_err_t err;
    // Phase timing over every waveform run of the submit (a recovery runs three), µs; the slot period is 11765.
    // ready = slot -> next phase generated and written back (above the period, a later slot is late);
    // gen = line generation per core ([0] coordinator, [1] worker); check = the per-slot PWR_GOOD read (I2C).
    uint16_t ready_us_max, ready_us_mean;
    uint16_t gen_us_max[2], gen_us_mean[2];
    uint16_t sync_us_max[2];
    uint16_t lut_us_max, check_us_max;
    uint16_t flash_wait_ms;     // waited for an internal-flash write to end before the runs (flash_guard.h)
    uint16_t haptic_wait_ms;    // waited for a motor pulse to end before the runs (haptic.h)
} kiban_panel_stats_t;

// Requires kiban_board_init(). Allocates everything the driver uses, once (PSRAM about 1.25 MB, internal about
// 77 KB: design/004 §2): call it early in boot. The glass state starts unknown, so the first submit runs the
// recovery sequence (design/004 §4.4). The rails stay off.
esp_err_t kiban_panel_init(const kiban_panel_config_t *cfg);

// Stops the worker task and frees everything. The rails are off after every refresh already.
esp_err_t kiban_panel_deinit(void);

const kiban_panel_caps_t *kiban_panel_caps(void);

// Product ink level 0..15 -> waveform level (0 = black .. 15 = white), for CLEAN and GRAY. Default: ink i ->
// level 15 - i, every waveform level once in order (S7's identity ramp, design/004 §6).
esp_err_t kiban_panel_set_level_map(const uint8_t map[16]);

// FAST: ink >= level is drawn full ink, below it paper. Default 8.
esp_err_t kiban_panel_set_mono_threshold(uint8_t level);

// Shows `region` of `fb` and blocks until the glass is done and the rails are off.
// fb: the whole portrait frame, fb_bpp bits per pixel, row-major, `stride` bytes per row; on the Plus 2 px per
// byte, first pixel in the high nibble, value = ink level 0 (paper) .. 15 (full ink). kiban reads only the region,
// except when the glass state is unknown (after init or an abort): then it runs the recovery sequence and shows the
// whole frame with CLEAN, whatever mode and region were asked (stats.recovered).
// timeout_ms: a guard against a hang, not a deadline: a refresh cannot be cancelled except by the abort path
// (design/004 §4.4). It bounds each refresh (a recovery runs three), never below the refresh's own length + 1 s.
// Past it the rails are forced down, the glass state becomes unknown and ESP_ERR_TIMEOUT is returned; if the
// engine itself does not return, every later submit fails until deinit + init. 0 = 3000 ms.
esp_err_t kiban_panel_submit(const uint8_t *fb, size_t stride, kiban_rect_t region, kiban_panel_mode_t mode,
                             uint32_t timeout_ms);

// True while kiban_panel_submit() runs (any task may ask). A motor pulse asked for meanwhile is dropped (haptic.h).
// kiban_keys_poll() may still be called: in the quiet window it takes POWER and the volume keys from the panel's own
// read and makes no transfer.
bool kiban_panel_busy(void);

// True for the part of a submit in which the panel drives its rails and scans (it then reads the expander itself,
// every 11.8 ms slot and in its power waits). The rest of a submit only computes: other I2C may run there.
// kiban's public I2C calls (charger, gauge, RTC, IMU, expander) wait for this to end before they transfer,
// bounded at 3.5 s (design/005 §8; kiban_i2c_stats_t.quiet_waits): a product's call may block that long; a touch
// read is refused instead (touch.h).
bool kiban_panel_bus_quiet(void);

// fn (NULL: none) is called on the submitting task each time a run's last phase has been scanned: the image is on the
// glass and only the power-down (~235 ms of waiting) remains. For work that would compete with a submit's conversion
// and scan for memory and CPU, such as preparing the next frame. fn must not block, submit or use I2C.
void kiban_panel_on_scanned(void (*fn)(void));

// Statistics of the last submit.
kiban_panel_stats_t kiban_panel_last_stats(void);

#ifdef __cplusplus
}
#endif
