// E-Ink 4 Plus parallel bus on the ESP32-S31 (design/004 §1). See plus_bus.h.
// Peripheral programming follows ESP-IDF's own LCD/GDMA/RMT LL usage; signal shape and polarities are facts from
// the vendor driver (design/004 §1.3, [source] VD/output_lcd/lcd_driver.c), re-checked on the glass in S4/S5.
#include "plus_bus.h"

#include <string.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_clk_tree.h"
#include "esp_private/esp_clk_tree_common.h"
#include "esp_heap_caps.h"
#include "esp_intr_alloc.h"
#include "esp_private/gdma.h"
#include "esp_private/gdma_link.h"
#include "esp_private/gpio.h"
#include "esp_private/periph_ctrl.h"
#include "esp_rom_gpio.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "hal/gpio_ll.h"
#include "hal/hal_utils.h"
#include "hal/lcd_hal.h"
#include "hal/lcd_ll.h"
#include "hal/lcd_periph.h"
#include "hal/rmt_ll.h"
#include "hal/rmt_periph.h"
#include "soc/gpio_sig_map.h"

#include "plus_pins.h"

#define CKV_CH          0
#define DESC_MAX        4095u      // DMA descriptor length field limit
#define ITEM_ALIGN      8          // AXI-GDMA descriptor alignment (as IDF's RGB driver)
#define CKV_TICK_HZ     10000000u  // 0.1 us ticks ([source] VD/output_lcd/lcd_driver.c:1136-1150)

extern volatile uint32_t RMTMEM[];  // RMT symbol RAM (linker symbol), channel 0 = words 0..47

static struct {
    plus_bus_cfg_t cfg;
    plus_bus_info_t info;
    lcd_hal_context_t hal;
    gdma_channel_handle_t dma;
    gdma_link_list_handle_t link[3];
    uintptr_t head[3];
    uint8_t *zero;
    intr_handle_t intr;
    portMUX_TYPE lock;
    volatile bool busy;
    volatile plus_bus_stats_t st;
    void (*end_cb)(void *);
    void *end_arg;
    uint32_t line_us_ceil, ckv_high_us_ceil;
    bool inited;
} s = {.lock = portMUX_INITIALIZER_UNLOCKED};

size_t plus_bus_ext_align(void) { return s.info.ext_align ? s.info.ext_align : 64; }
const plus_bus_info_t *plus_bus_info(void) { return &s.info; }

static IRAM_ATTR void lcd_isr(void *arg)
{
    (void)arg;
    lcd_cam_dev_t *dev = s.hal.dev;
    uint32_t st = lcd_ll_get_interrupt_status(dev);
    lcd_ll_clear_interrupt_status(dev, st);
    if (st & LCD_LL_EVENT_UNDERRUN) s.st.underruns++;
    if (st & LCD_LL_EVENT_VSYNC_END) {
        s.st.frames++;
        s.st.last_end_us = esp_timer_get_time();
        s.busy = false;
        if (s.end_cb) s.end_cb(s.end_arg);
    }
}

IRAM_ATTR bool plus_bus_start(int chain)
{
    lcd_cam_dev_t *dev = s.hal.dev;
    portENTER_CRITICAL_SAFE(&s.lock);
    if (s.busy) {
        s.st.refused++;
        portEXIT_CRITICAL_SAFE(&s.lock);
        return false;
    }
    s.busy = true;
    int64_t t0 = esp_timer_get_time();
    // Fresh LCD and DMA state, DMA started before the LCD (as IDF's RGB driver).
    lcd_ll_stop(dev);
    lcd_ll_reset(dev);
    lcd_ll_fifo_reset(dev);
    gdma_reset(s.dma);
    gdma_start(s.dma, s.head[chain]);

    // SPV low, CKV burst started, one line later SPV high, then the LCD after CKV's high part
    // (shape: [source] VD/output_lcd/lcd_driver.c:1323-1349).
    s.st.last_start_us = esp_timer_get_time();
    if (s.cfg.route_pads) gpio_ll_set_level(&GPIO, PLUS_PIN_SPV, 0);
    rmt_ll_tx_stop(&RMT, CKV_CH);
    rmt_ll_tx_reset_pointer(&RMT, CKV_CH);
    rmt_ll_tx_reset_loop_count(&RMT, CKV_CH);
    rmt_ll_tx_set_loop_count(&RMT, CKV_CH, s.cfg.lines + s.cfg.ckv_extra_lines);
    rmt_ll_tx_enable_loop_count(&RMT, CKV_CH, true);
    rmt_ll_tx_enable_loop_autostop(&RMT, CKV_CH, true);
    rmt_ll_tx_start(&RMT, CKV_CH);
    esp_rom_delay_us(s.line_us_ceil);
    if (s.cfg.route_pads) gpio_ll_set_level(&GPIO, PLUS_PIN_SPV, 1);
    esp_rom_delay_us(s.ckv_high_us_ceil);
    lcd_ll_clear_interrupt_status(dev, UINT32_MAX);
    lcd_ll_start(dev);
    s.info.start_us = (uint32_t)(esp_timer_get_time() - t0);
    portEXIT_CRITICAL_SAFE(&s.lock);
    return true;
}

IRAM_ATTR bool plus_bus_busy(void) { return s.busy; }   // also called from the slot ISR
IRAM_ATTR int64_t plus_bus_last_start_us(void) { return s.st.last_start_us; }

void plus_bus_set_end_cb(void (*on_end)(void *arg), void *arg)
{
    s.end_cb = on_end;
    s.end_arg = arg;
}

void plus_bus_get_stats(plus_bus_stats_t *out)
{
    portENTER_CRITICAL(&s.lock);
    memcpy(out, (const void *)&s.st, sizeof *out);
    portEXIT_CRITICAL(&s.lock);
}

void plus_bus_reset_stats(void)
{
    portENTER_CRITICAL(&s.lock);
    memset((void *)&s.st, 0, sizeof s.st);
    portEXIT_CRITICAL(&s.lock);
}

static esp_err_t lcd_setup(void)
{
    PERIPH_RCC_ACQUIRE_ATOMIC(soc_lcd_rgb_signals[0].module, ref) {
        if (ref == 0) {
            lcd_ll_enable_bus_clock(0, true);
            lcd_ll_reset_register(0);
            lcd_ll_select_core_clk_src(0, LCD_CORE_CLK_SRC_DEFAULT);
            lcd_ll_set_core_clock_divider(0, 2, 0, 0);
        }
    }
    lcd_hal_init(&s.hal, 0);
    lcd_cam_dev_t *dev = s.hal.dev;
    esp_err_t err = esp_clk_tree_enable_src((soc_module_clk_t)LCD_CORE_CLK_SRC_DEFAULT, true);
    if (err) return err;
    PERIPH_RCC_ATOMIC() {
        lcd_ll_enable_clock(dev, true);
    }
    lcd_ll_mem_power_by_pmu(dev);
    lcd_ll_enable_trans_buffer(dev, true);

    uint32_t src_hz = 0;
    err = esp_clk_tree_enable_src((soc_module_clk_t)LCD_CLK_SRC_DEFAULT, true);
    if (!err) err = esp_clk_tree_src_get_freq_hz((soc_module_clk_t)LCD_CLK_SRC_DEFAULT, ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, &src_hz);
    if (err) return err;
    PERIPH_RCC_ATOMIC() {
        lcd_ll_select_clk_src(0, LCD_CLK_SRC_DEFAULT);
    }
    lcd_ll_reset(dev);
    lcd_ll_fifo_reset(dev);

    hal_utils_clk_div_t div = {0};
    s.info.xcl_hz_actual = lcd_hal_cal_pclk_freq(&s.hal, src_hz, s.cfg.xcl_hz, &div);
    PERIPH_RCC_ATOMIC() {
        lcd_ll_set_group_clock_coeff(0, (int)div.integer, (int)div.denominator, (int)div.numerator);
    }
    lcd_ll_set_clock_idle_level(dev, false);
    lcd_ll_set_pixel_clock_edge(dev, false);
    lcd_ll_enable_rgb_mode(dev, true);
    lcd_ll_set_dma_read_stride(dev, 8);
    lcd_ll_set_data_wire_width(dev, 8);
    lcd_ll_enable_color_convert(dev, false);
    lcd_ll_set_phase_cycles(dev, 0, 0, 1);
    lcd_ll_enable_output_always_on(dev, true);
    // Idle levels: XLE low, (VSYNC unused) high, XSTL high ([source] VD/output_lcd/lcd_driver.c:955).
    lcd_ll_set_idle_level(dev, false, true, true);
    lcd_ll_set_blank_cycles(dev, 1, 1);
    lcd_ll_set_horizontal_timing(dev, s.cfg.xle_clocks, s.cfg.front_porch, s.cfg.line_bytes, s.cfg.tail_clocks);
    lcd_ll_set_vertical_timing(dev, 1, 0, s.cfg.lines, 1);
    lcd_ll_enable_output_hsync_in_porch_region(dev, false);
    lcd_ll_set_hsync_position(dev, 1);
    lcd_ll_enable_auto_next_frame(dev, false);

    err = esp_intr_alloc_intrstatus(soc_lcd_rgb_signals[0].irq_id, ESP_INTR_FLAG_IRAM | ESP_INTR_FLAG_LOWMED | ESP_INTR_FLAG_SHARED,
                                    (uint32_t)lcd_ll_get_interrupt_status_reg(dev),
                                    LCD_LL_EVENT_VSYNC_END | LCD_LL_EVENT_UNDERRUN, lcd_isr, NULL, &s.intr);
    if (err) return err;
    lcd_ll_clear_interrupt_status(dev, UINT32_MAX);
    PERIPH_RCC_ATOMIC() {
        lcd_ll_enable_interrupt(dev, LCD_LL_EVENT_VSYNC_END | LCD_LL_EVENT_UNDERRUN, true);
    }
    return ESP_OK;
}

static esp_err_t dma_setup(uint8_t *const buf[2])
{
    gdma_channel_alloc_config_t ac = {.flags.isr_cache_safe = 1};
    esp_err_t err = gdma_new_axi_channel(&ac, &s.dma, NULL);
    if (err) return err;
    err = gdma_connect(s.dma, GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_LCD, 0));
    if (err) return err;
    gdma_strategy_config_t sc = {.owner_check = false, .auto_update_desc = false, .eof_till_data_popped = false};
    gdma_apply_strategy(s.dma, &sc);
    gdma_transfer_config_t tc = {.max_data_burst_size = 64, .access_ext_mem = true};
    err = gdma_config_transfer(s.dma, &tc);
    if (err) return err;
    gdma_channel_alignment_info_t al;
    gdma_get_channel_alignment_constraints(s.dma, &al);
    s.info.ext_align = al.ext_enc_mem_alignment ? al.ext_enc_mem_alignment : 64;
    s.info.int_align = al.int_mem_alignment ? al.int_mem_alignment : 4;
    // Every chain uses nodes of the same size; the zero block is one node long.
    size_t node = DESC_MAX & ~(s.info.ext_align - 1);
    size_t frame = (size_t)s.cfg.lines * s.cfg.line_bytes;
    size_t n = (frame + node - 1) / node;
    s.info.dma_nodes_per_chain = n;
    gdma_link_list_config_t lc = {.num_items = n, .item_alignment = ITEM_ALIGN};
    for (int i = 0; i < 2; i++) {
        err = gdma_new_link_list(&lc, &s.link[i]);
        if (err) return err;
        gdma_buffer_mount_config_t m = {.buffer = buf[i], .buffer_alignment = s.info.ext_align, .length = frame,
                                        .flags = {.mark_eof = 1, .mark_final = GDMA_FINAL_LINK_TO_NULL}};
        err = gdma_link_mount_buffers(s.link[i], 0, &m, 1, NULL);
        if (err) return err;
    }
    s.zero = heap_caps_aligned_calloc(s.info.int_align, 1, node, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s.zero) return ESP_ERR_NO_MEM;
    err = gdma_new_link_list(&lc, &s.link[PLUS_BUS_ZERO]);
    if (err) return err;
    gdma_buffer_mount_config_t *ms = calloc(n, sizeof *ms);
    if (!ms) return ESP_ERR_NO_MEM;
    for (size_t i = 0; i < n; i++) {
        size_t len = (i + 1 < n) ? node : frame - node * (n - 1);
        ms[i] = (gdma_buffer_mount_config_t){.buffer = s.zero, .buffer_alignment = s.info.int_align, .length = len};
        if (i + 1 == n) { ms[i].flags.mark_eof = 1; ms[i].flags.mark_final = GDMA_FINAL_LINK_TO_NULL; }
    }
    err = gdma_link_mount_buffers(s.link[PLUS_BUS_ZERO], 0, ms, n, NULL);
    free(ms);
    if (err) return err;
    for (int i = 0; i < 3; i++) s.head[i] = gdma_link_get_head_addr(s.link[i]);
    // Internal RAM of the bus: 3 chains of n descriptors (16 B each on AXI), the zero block, this state.
    s.info.internal_bytes = 3 * n * 16 + node + sizeof s;
    return ESP_OK;
}

static esp_err_t rmt_setup(void)
{
    PERIPH_RCC_ATOMIC() {
        rmt_ll_enable_bus_clock(0, true);
        rmt_ll_reset_register(0);
    }
    rmt_ll_mem_force_power_on(&RMT);
    rmt_ll_enable_mem_access_nonfifo(&RMT, true);
    uint32_t src_hz = 0;
    esp_err_t err = esp_clk_tree_enable_src((soc_module_clk_t)RMT_CLK_SRC_DEFAULT, true);
    if (!err) err = esp_clk_tree_src_get_freq_hz((soc_module_clk_t)RMT_CLK_SRC_DEFAULT, ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, &src_hz);
    if (err) return err;
    PERIPH_RCC_ATOMIC() {
        rmt_ll_set_group_clock_src(&RMT, CKV_CH, RMT_CLK_SRC_DEFAULT, 1, 0, 0);
        rmt_ll_enable_group_clock(&RMT, true);
    }
    uint32_t div = (src_hz + CKV_TICK_HZ / 2) / CKV_TICK_HZ;
    if (div < 1) div = 1;
    if (div > 255) div = 255;
    rmt_ll_tx_set_channel_clock_div(&RMT, CKV_CH, div);
    s.info.ckv_tick_hz = src_hz / div;
    rmt_ll_tx_set_mem_blocks(&RMT, CKV_CH, 1);
    rmt_ll_tx_fix_idle_level(&RMT, CKV_CH, 0, true);
    rmt_ll_tx_enable_carrier_modulation(&RMT, CKV_CH, false);
    rmt_ll_tx_enable_loop(&RMT, CKV_CH, true);

    // One CKV period per line: high over XLE + porch + data, low >= 1 us (E0470A14-AF per vendor comment,
    // [source] VD/output_lcd/lcd_driver.c:365).
    uint32_t line_clk = s.cfg.xle_clocks + s.cfg.front_porch + s.cfg.line_bytes + s.cfg.tail_clocks;
    uint32_t data_clk = s.cfg.xle_clocks + s.cfg.front_porch + s.cfg.line_bytes;
    uint64_t t = s.info.ckv_tick_hz;
    uint32_t period = (uint32_t)((line_clk * t + s.info.xcl_hz_actual / 2) / s.info.xcl_hz_actual);
    uint32_t high = (uint32_t)((data_clk * t + s.info.xcl_hz_actual - 1) / s.info.xcl_hz_actual);
    uint32_t min_low = (uint32_t)(t / 1000000);
    if (high + min_low > period) return ESP_ERR_INVALID_ARG;
    s.info.ckv_period_ticks = period;
    s.info.ckv_high_ticks = high;
    rmt_symbol_word_t sym = {.duration0 = high, .level0 = 1, .duration1 = period - high, .level1 = 0};
    RMTMEM[0] = sym.val;
    RMTMEM[1] = 0;   // end marker
    s.info.line_ns = (uint32_t)((uint64_t)line_clk * 1000000000ull / s.info.xcl_hz_actual);
    s.line_us_ceil = (s.info.line_ns + 999) / 1000;
    s.ckv_high_us_ceil = (uint32_t)(((uint64_t)high * 1000000 + t - 1) / t);
    return ESP_OK;
}

static void route_pads(void)
{
    for (int i = 0; i < 8; i++)
        gpio_iomux_output(PLUS_PIN_D0 + i, soc_lcd_rgb_iomux_descs[0].data_pins[i].func);
    esp_rom_gpio_connect_out_signal(PLUS_PIN_XCL, soc_lcd_rgb_signals[0].pclk_sig, false, false);
    esp_rom_gpio_connect_out_signal(PLUS_PIN_XLE, soc_lcd_rgb_signals[0].hsync_sig, false, false);
    esp_rom_gpio_connect_out_signal(PLUS_PIN_XSTL, soc_lcd_rgb_signals[0].de_sig, false, false);
    esp_rom_gpio_connect_out_signal(PLUS_PIN_CKV, soc_rmt_signals[0].channels[CKV_CH].tx_sig, false, false);
    gpio_set_level(PLUS_PIN_SPV, 1);   // SPV idles high while scanning; pulsed low per scan
}

static void pins_low(void)
{
    static const int ctl[] = {PLUS_PIN_XCL, PLUS_PIN_XLE, PLUS_PIN_XSTL, PLUS_PIN_CKV, PLUS_PIN_SPV};
    for (int i = 0; i < 8; i++) {
        gpio_set_level(PLUS_PIN_D0 + i, 0);
        gpio_func_sel(PLUS_PIN_D0 + i, PIN_FUNC_GPIO);
        esp_rom_gpio_connect_out_signal(PLUS_PIN_D0 + i, SIG_GPIO_OUT_IDX, false, false);
    }
    for (size_t i = 0; i < sizeof ctl / sizeof ctl[0]; i++) {
        gpio_set_level(ctl[i], 0);
        esp_rom_gpio_connect_out_signal(ctl[i], SIG_GPIO_OUT_IDX, false, false);
    }
}

esp_err_t plus_bus_init(const plus_bus_cfg_t *cfg, uint8_t *const buf[2])
{
    if (s.inited) return ESP_ERR_INVALID_STATE;
    portMUX_TYPE lk = portMUX_INITIALIZER_UNLOCKED;
    memset(&s, 0, sizeof s);
    s.lock = lk;
    s.cfg = *cfg;
    esp_err_t err = lcd_setup();
    if (!err) err = dma_setup(buf);
    if (!err) err = rmt_setup();
    if (err) {
        s.inited = true;
        plus_bus_deinit();
        return err;
    }
    if (cfg->route_pads) route_pads();
    s.inited = true;
    return ESP_OK;
}

void plus_bus_deinit(void)
{
    if (!s.inited) return;
    if (s.hal.dev) {
        lcd_ll_stop(s.hal.dev);
        PERIPH_RCC_ATOMIC() {
            lcd_ll_enable_interrupt(s.hal.dev, LCD_LL_EVENT_VSYNC_END | LCD_LL_EVENT_UNDERRUN, false);
        }
    }
    rmt_ll_tx_stop(&RMT, CKV_CH);
    pins_low();
    if (s.intr) esp_intr_free(s.intr);
    if (s.dma) {
        gdma_reset(s.dma);
        gdma_disconnect(s.dma);
        gdma_del_channel(s.dma);
    }
    for (int i = 0; i < 3; i++)
        if (s.link[i]) gdma_del_link_list(s.link[i]);
    heap_caps_free(s.zero);
    if (s.hal.dev) {
        lcd_ll_enable_trans_buffer(s.hal.dev, false);
        PERIPH_RCC_ATOMIC() {
            lcd_ll_enable_clock(s.hal.dev, false);
        }
        PERIPH_RCC_RELEASE_ATOMIC(soc_lcd_rgb_signals[0].module, ref) {
            if (ref == 0) lcd_ll_enable_bus_clock(0, false);
        }
    }
    PERIPH_RCC_ATOMIC() {
        rmt_ll_enable_group_clock(&RMT, false);
        rmt_ll_enable_bus_clock(0, false);
    }
    portMUX_TYPE lk = portMUX_INITIALIZER_UNLOCKED;
    memset(&s, 0, sizeof s);
    s.lock = lk;
}
