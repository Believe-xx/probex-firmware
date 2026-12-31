/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "board_hal.h"
#include "board_pins.h"
#include "esp_gpio_fast.h"
#include "esp_log.h"
#include "probex_build_info.h"
#include "probex_pal.h"
#include "probex_pin_arbiter.h"
#include "status_led.h"
#include "wch_clocks.h"

extern void esp_arm_park(void);
extern bool esp_arm_pins_active(void);
extern void esp_cjtag_emergency_disable(void);
extern void esp_wch_emergency_disable(void);
extern void esp_jtag_release(void);
extern bool esp_jtag_pins_active(void);

static const char *TAG = "probex_board";
static bool s_target_reset_asserted;

static probex_board_info_t s_board_info = {
    .jtag_max_clock_hz = ESP_JTAG_MAX_HZ,
    .dmi_41_variable_idle = true,
    .arm_jtag_max_clock_hz = ESP_SWD_MAX_HZ,
#if ESP_PIN_DATA_NOE < 0
    .swd_max_clock_hz = ESP_SWD_MAX_HZ,
    .swd_clock_bitmap_word0 = ESP_FREQ_BM_W0,
    .swd_clock_bitmap_word3 = ESP_FREQ_BM_W3,
    .cjtag_max_clock_hz = ESP_CJTAG_MAX_HZ,
    .cjtag_supported = true,
    .wch_transports_supported = true,
#endif
    .swd_packet_idle_cycles = 2U,
    .arm_core_banked_reads = true,
    .arm_mem_burst_all_rates = true,
    .swd_burst_irq_safe = true,
    .arm_jtag_clock_bitmap_word0 = ESP_FREQ_BM_W0,
    .arm_jtag_clock_bitmap_word3 = ESP_FREQ_BM_W3,
    .vtref_default_preset = PROBEX_VOLTAGE_3V3,
    .vtref_preset_mask = 1U << PROBEX_VOLTAGE_3V3,
    .target_reset_supported = true,
    .jtag_trst_supported = false,
    .usb_product = "ProbeX ESP32-S3 Wi-Fi",
    .usb_serial_prefix = "PXESP-",
    .profile_id = 15U,
#if CONFIG_PROBEX_STATUS_LED_GPIO >= 0
    .status_led_supported = true,
    .get_status_led_brightness = probex_esp_status_led_get_brightness,
    .set_status_led_brightness = probex_esp_status_led_set_brightness,
    .get_status_led_state = probex_esp_status_led_get_state,
#else
    .status_led_supported = false,
#endif
};

const probex_board_info_t *probex_board_info(void)
{
    return &s_board_info;
}

void probex_board_debug_log(const char *text)
{
    if (text) {
        ESP_LOGI(TAG, "%s", text);
    }
}

void probex_board_init(void)
{
    s_board_info.cpu_clock_hz = probex_pal_cycles_hz();
    esp_fast_gpio_setup_input(ESP_PIN_TCK);
    esp_fast_gpio_setup_input(ESP_PIN_TMS);
    esp_fast_gpio_setup_input(ESP_PIN_TDI);
    esp_fast_gpio_setup_input(ESP_PIN_TDO);
    esp_fast_gpio_setup_input(ESP_PIN_NRST);
    esp_fast_gpio_setup_input(ESP_PIN_NTRST);
    s_target_reset_asserted = false;
#if ESP_PIN_DATA_NOE >= 0
    esp_fast_gpio_setup_bidir(ESP_PIN_DATA_NOE, true, true);
#endif
    ESP_LOGI(TAG, "Debug pins: TCK=%d TMS/SWDIO=%d TDI/CS#=%d TDO=%d nOE=%d nRST=%d nTRST=%d",
             ESP_PIN_TCK, ESP_PIN_TMS, ESP_PIN_TDI, ESP_PIN_TDO, ESP_PIN_DATA_NOE, ESP_PIN_NRST, ESP_PIN_NTRST);
    ESP_LOGI(TAG, "Target rates: JTAG %u MHz (SPI2+GPIO), SWD %u MHz (SPI2 3-wire), cJTAG %u MHz, SDI %u MHz (RMT), RVSWD %u MHz",
             ESP_JTAG_MAX_HZ / 1000000U, ESP_SWD_MAX_HZ / 1000000U,
             ESP_CJTAG_MAX_HZ / 1000000U, ESP_WCH_SDI_MAX_HZ / 1000000U,
             WCH_RVSWD_MAX_CLOCK_HZ / 1000000U);
}

void probex_board_mark_boot_success(void) {}

bool probex_board_poll(bool cdc_open)
{
    (void)cdc_open;
    return false;
}

probex_status_t probex_board_bootloader_status(probex_bootloader_t destination)
{
    (void)destination;
    return PROBER_STATUS_UNAVAILABLE;
}

probex_status_t probex_board_enter_bootloader(probex_bootloader_t destination)
{
    (void)destination;
    return PROBER_STATUS_UNAVAILABLE;
}

bool probex_board_cdc_tx_ready(bool cdc_open)
{
    (void)cdc_open;
    return false;
}

bool probex_board_get_voltage_status(probex_board_voltage_status_t *out)
{
    (void)out;
    return false;
}

probex_voltage_preset_t probex_board_get_voltage_preset(void)
{
    return PROBEX_VOLTAGE_3V3;
}

probex_status_t probex_board_set_voltage_preset(probex_voltage_preset_t preset, bool *reconnect)
{
    if (reconnect) {
        *reconnect = false;
    }
    return preset == PROBEX_VOLTAGE_3V3 ? PROBER_STATUS_OK : PROBER_STATUS_UNAVAILABLE;
}

bool probex_board_voltage_matched_for_debug(void)
{
    return true;
}

bool probex_board_target_reset(uint8_t operation, bool *asserted)
{
    if (operation == 1U) {
        esp_fast_gpio_setup_bidir(ESP_PIN_NRST, true, false);
        s_target_reset_asserted = true;
    } else if (operation == 2U) {
        esp_fast_gpio_setup_input(ESP_PIN_NRST);
        s_target_reset_asserted = false;
    } else if (operation != 0U) {
        return false;
    }
    if (asserted) {
        *asserted = s_target_reset_asserted;
    }
    return true;
}

void probex_board_target_reset_release(void)
{
    esp_fast_gpio_setup_input(ESP_PIN_NRST);
    s_target_reset_asserted = false;
}

bool probex_board_status_led_init(void)
{
    return probex_esp_status_led_init();
}

void probex_board_status_led_poll(probex_status_led_state_t state)
{
    (void)state;
}

void probex_status_led_init(void) { (void)probex_esp_status_led_init(); }
void probex_status_led_poll(void) { probex_esp_status_led_poll(); }
bool probex_board_debug_gpio_available(void) { return true; }

void probex_board_debug_pins_park(void)
{
    probex_board_debug_pins_release();
}

void probex_board_debug_pins_clear_park(void) {}

void probex_board_debug_pins_release(void)
{
    esp_arm_park();
    esp_jtag_release();
#if ESP_PIN_DATA_NOE >= 0
    esp_fast_gpio_set(ESP_PIN_DATA_NOE, true);
#endif
}

void probex_board_debug_pins_emergency_disable(void)
{
    esp_arm_park();
    esp_jtag_release();
    esp_cjtag_emergency_disable();
    esp_wch_emergency_disable();
    probex_board_target_reset_release();
    esp_fast_gpio_output(ESP_PIN_TCK, false);
    esp_fast_gpio_output(ESP_PIN_TMS, false);
    esp_fast_gpio_output(ESP_PIN_TDI, false);
    esp_fast_gpio_output(ESP_PIN_TDO, false);
#if ESP_PIN_DATA_NOE >= 0
    esp_fast_gpio_set(ESP_PIN_DATA_NOE, true);
#endif
}

void probex_wire_emergency_disable(void)
{
    probex_board_debug_pins_emergency_disable();
}
