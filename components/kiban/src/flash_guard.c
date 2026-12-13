// Internal-flash writes beside the E-Ink 4 Plus panel (kiban/flash_guard.h, design/004 §4.6).
#include "kiban/flash_guard.h"

#include "sdkconfig.h"

#if CONFIG_KIBAN_BOARD_EINK4PLUS
#include "flash_guard_internal.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static StaticSemaphore_t s_buf;
static SemaphoreHandle_t s_mu;
static portMUX_TYPE s_init = portMUX_INITIALIZER_UNLOCKED;

// Created at the first use (an NVS write may come before kiban_board_init()).
static SemaphoreHandle_t mu(void)
{
    if (!s_mu) {
        taskENTER_CRITICAL(&s_init);
        if (!s_mu) s_mu = xSemaphoreCreateRecursiveMutexStatic(&s_buf);
        taskEXIT_CRITICAL(&s_init);
    }
    return s_mu;
}

void kiban_flash_guard_take(void) { xSemaphoreTakeRecursive(mu(), portMAX_DELAY); }
void kiban_flash_guard_give(void) { xSemaphoreGiveRecursive(mu()); }
void kiban_flash_write_begin(void) { kiban_flash_guard_take(); }
void kiban_flash_write_end(void) { kiban_flash_guard_give(); }
#else
void kiban_flash_write_begin(void) {}
void kiban_flash_write_end(void) {}
#endif
