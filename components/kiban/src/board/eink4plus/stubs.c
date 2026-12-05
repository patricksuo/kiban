// E-Ink 4 Plus: headers whose round has not come yet (design/005 §3). The esp_err_t functions exist and return
// ESP_ERR_NOT_SUPPORTED, so a product builds unchanged and finds out at run time. Audio: the same BT-module scheme
// as the E-Ink 4 on other pins, amp enable P04, amp and BT on the shared rail P14 [source]. SD card: sdcard.c.
#include "kiban/audio.h"

esp_err_t kiban_audio_open(uint32_t wait_ms, kiban_audio_line_cb_t cb, void *ctx)
{
    (void)wait_ms;
    (void)cb;
    (void)ctx;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t kiban_audio_close(void) { return ESP_ERR_NOT_SUPPORTED; }

esp_err_t kiban_audio_at(const char *cmd, uint32_t wait_ms)
{
    (void)cmd;
    (void)wait_ms;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t kiban_audio_write(const int16_t *pcm, size_t frames, int volume, uint32_t timeout_ms, size_t *written)
{
    (void)pcm;
    (void)frames;
    (void)volume;
    (void)timeout_ms;
    if (written) *written = 0;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t kiban_audio_read(int32_t *stereo, size_t frames, uint32_t timeout_ms, size_t *got)
{
    (void)stereo;
    (void)frames;
    (void)timeout_ms;
    if (got) *got = 0;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t kiban_audio_amp(bool on)
{
    (void)on;
    return ESP_ERR_NOT_SUPPORTED;
}
