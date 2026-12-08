# 007 · Front light (E-Ink 4 Plus)

Status: the API and its board code are in use by bunko (its menus, bunko design/005 §3). On the device (E-Ink 4 Plus,
2026-12-08) the light comes on, the channels are as the vendor's source says (by eye), the set-up logs no warning
(§3) and the 10 % cap is kept by the user's decision (§1); every other device-side statement is `[to-verify]`.

## 1. Facts

| Fact | Evidence |
|---|---|
| Two LED channels through a YX6016N driver: cool on GPIO6, warm on GPIO7, each pin the channel's EN / PWM input, active high | `[source]` vendor board config (github.com/CloudZao/Metalio-E-INK4-Plus @ 4b607a1, MIT) `config.h:100-102` |
| The light comes on; brightness 100 with warmth 0 looks cool, with warmth 100 yellow (so GPIO6 = cool, GPIO7 = warm); off puts it out | `[measured]` by eye, 2026-12-08, the Plus, bunko's console `light` |
| The vendor's 10 % cap stays (user's decision, 2026-12-08) | decision |
| The vendor drives them with LEDC: low-speed mode, timer 0, channels 0 / 1, 20 kHz, 10-bit, `LEDC_AUTO_CLK`, output not inverted | `[source]` `frontlight.cc:20-25`, `:257-277`; `frontlight.h:45` (20 kHz default) |
| The vendor caps each channel's duty at 10 % (`BOARD_FRONTLIGHT_MAX_OUTPUT_PERCENT 10`): duty = 1023 × brightness × 10 / 10000; the warmth (0..100) mixes it: cool min(100, 2 × (100 − warmth)) %, warm min(100, 2 × warmth) % | `[source]` `config.h:103`, `frontlight.cc:328-334` |
| Why the cap is 10 %: not stated | `[source]` (absence); unknown |
| The vendor forces both pins low before cutting its standby rails and before the power-off pulse | `[source]` `eink4_plus_power_hw.cc:171-176`, `:290-292` |
| The vendor holds its first output back at boot until its audio UART is set up | `[source]` `metalio_e_ink4_plus_board.cc:122`; reason not stated: unknown, not done here |
| GPIO6 and GPIO7 are LP (RTC) pads on the S31 (`RTCIO_GPIO6_CHANNEL`, `RTCIO_GPIO7_CHANNEL`; GPIO0..7 are the LP pads); ESP-IDF's S31 headers name no strapping role for them, but the strap register has 16 bits and its pins are not listed there | `[source]` ESP-IDF v6.1 `soc/esp32s31/include/soc/rtc_io_channel.h`, `soc_caps.h` (`SOC_RTCIO_PIN_COUNT` 8), `register/soc/gpio_reg.h` (`GPIO_STRAPPING`); not a strapping pin `[to-verify]` |
| `LEDC_AUTO_CLK` on the S31 tries XTAL (40 MHz) first, then REF_F80M, then RC_FAST; 20 kHz at 10 bits needs a divider of ≈ 1.95 from XTAL, which is valid, so XTAL is taken | `[source]` ESP-IDF v6.1 `soc_caps`/`clk_tree_defs.h` `SOC_LEDC_CLKS`, `esp_hal_ledc/esp32s31/.../ledc_ll.h` `LEDC_LL_GLOBAL_CLOCKS`, `esp_driver_ledc/src/ledc.c` `ledc_auto_global_clk_divisor`; the choice on the chip `[to-verify]` (the driver logs it at debug level) |
| In light sleep the default channel sleep mode (`LEDC_SLEEP_MODE_NO_ALIVE_NO_PD`) gives no LEDC output; only `LEDC_SLEEP_MODE_KEEP_ALIVE` keeps it, by keeping the clock powered | `[source]` ESP-IDF v6.1 `driver/ledc.h` `ledc_sleep_mode_t`, `ledc.c` `ledc_glb_clk_set_sleep_mode`; the pins' level while asleep `[to-verify]` |

## 2. API (`kiban/light.h`)

- `kiban_light_present()`: true on the Plus, false on the E-Ink 4.
- `kiban_light_set(brightness, warmth)`, both 0..100 (above counts as 100); brightness 0 = both pins low, the PWM
  stopped (channels at idle level 0, timer paused). Thread-safe; `ESP_ERR_INVALID_STATE` before
  `kiban_board_init()`.
- `kiban_light_get(&brightness, &warmth)`: the last values set (brightness 0 after `kiban_light_off()`).
- `kiban_light_off()`.
- E-Ink 4: every function but `kiban_light_present()` returns `ESP_ERR_NOT_SUPPORTED` (005 §3 "later" rule; the
  E-Ink 4 has no front light).
- The cap: `KIBAN_LIGHT_MAX_DUTY_PERCENT` 10 in `src/light_duty.h`, with its `[source]`; the mixing is
  `kiban_light_duties()` (pure C, host test `light_duty`). Not to be raised without a measurement on the device.

## 3. Board code (Plus, `src/board/eink4plus/light.c`)

- `kiban_board_init()` ends (after the rails and the expander: nothing drives the pins before that) with LEDC's timer 0
  and channels 0 / 1 configured at duty 0, both stopped at idle level 0 and the timer paused, so the pins are low and
  LEDC's from then on; then the lock and an `esp_restart()` handler that forces them low. kiban uses no other LEDC
  timer or channel. The vendor's boot deferral is not copied.
- The pins are never set up as plain GPIO outputs first. `gpio_config()` with an output reserves the pin
  (`esp_gpio_reserve`), and LEDC's channel set-up reserves it again and then logs `GPIO n is not usable, maybe
  conflict with others` (the output still works) `[source]` ESP-IDF v6.1 `esp_driver_gpio/src/gpio.c:388-392`,
  `esp_driver_ledc/src/ledc.c:822-829`; seen on the device with the earlier set-up, and gone with this one (no
  warning at boot or at the first light) `[measured]` 2026-12-08.
- Paths that leave both pins low:
  - `kiban_power_prepare()` (so `kiban_power_off()` too, which calls it before the P13 pulses);
  - the `esp_restart()` shutdown handler;
  - `kiban_power_light_sleep()`: the light off before `esp_light_sleep_start()` and the last setting back after it
    (the default sleep mode gives no output anyway; this makes the level while asleep ours: low).
  - Not covered: a panic or a watchdog reset (kiban has no hook there); at the reset the pins go back to their
    default and the next `kiban_board_init()` holds them low. Whether the YX6016N inputs have a pull-down that keeps
    the light off while the pins float is `[to-verify]`.
- A product that enables automatic light sleep (tickless idle) would see the light go out during idle; that needs
  `LEDC_SLEEP_MODE_KEEP_ALIVE` and a measurement, not done.

## 4. To verify on the device

- Warmth 25 / 50 / 75 and low brightness levels by eye; the evenness of the light.
- No flicker at 20 kHz on the glass; no audible whine.
- The pins low and the light off after `kiban_power_off()`, a restart, a light sleep, a panic.
- LEDC's clock source as chosen on the chip.
