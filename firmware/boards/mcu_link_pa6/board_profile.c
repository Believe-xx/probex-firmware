// SPDX-License-Identifier: BSD-3-Clause
#include "scan_profile.h"
#include "board_hal.h"
#if PROBEX_PA6_FAST_GPIO
#include "fast_gpio.h"
#endif
#ifdef PA6_UF2_APP
#include "uf2/update.h"
#if PROBEX_PA6_EZH_PROFILE
#include "ezh.h"
#endif
#include "usbd_core.h"
#include <string.h>

/* The loader validated these 16 bytes against the running image. */
int pa6_image_info(uint8_t bus, struct usb_setup_packet *s, uint8_t **data, uint32_t *len)
{
    (void)bus;
#if PROBEX_PA6_EZH_PROFILE
    if (s->bmRequestType == 0xc0 && s->bRequest == 0x55 && s->wValue == 0x5041 &&
        s->wIndex == 6 && s->wLength == sizeof(pa6_path_t)) {
        pa6_path_t path = pa6_path;
        memcpy(*data, &path, sizeof(path));
        *len = sizeof(path);
        return 0;
    }
    if (s->bmRequestType == 0xc0 && s->bRequest == 0x54 && s->wValue == 0x5041 &&
        s->wIndex == 6 && s->wLength == sizeof(pa6_scan_time_t)) {
        pa6_scan_time_t sample;
        if (!pa6_profile_read(&sample)) return -1;
        memcpy(*data, &sample, sizeof(sample));
        *len = sizeof(sample);
        return 0;
    }
#endif
#if PROBEX_PA6_FAST_GPIO
    if (s->bmRequestType == 0xc0 && s->bRequest == 0x5a && s->wValue == 0x5041 &&
        s->wIndex == 6 && s->wLength == sizeof(pa6_rv_ticks)) {
        memcpy(*data, pa6_rv_ticks, sizeof(pa6_rv_ticks));
        *len = sizeof(pa6_rv_ticks);
        return 0;
    }
    if (s->bmRequestType == 0xc0 && s->bRequest == 0x59 && s->wValue == 0x5041 &&
        s->wIndex == 6 && s->wLength == sizeof(pa6_periods)) {
        memcpy(*data, pa6_periods, sizeof(pa6_periods));
        *len = sizeof(pa6_periods);
        return 0;
    }
    /* Diagnostic only, lengths in bytes, CPU0 then CPU1. */
    if (s->bmRequestType == 0xc0 && s->bRequest == 0x58 && s->wValue == 0x5041 &&
        s->wIndex == 6 && s->wLength == 8) {
        uint32_t unused[2];
        pa6_stack_reserve(unused);
        memcpy(*data, unused, sizeof(unused));
        *len = sizeof(unused);
        return 0;
    }
    /* Read cumulative CPU1 counters between batches, while idle. */
    if (s->bmRequestType == 0xc0 && s->bRequest == 0x57 && s->wValue == 0x5041 &&
        s->wIndex == 6 && s->wLength == sizeof(pa6_drw_stats)) {
        uint32_t stats[6];
        for (unsigned i = 0; i < 6; ++i) stats[i] = pa6_drw_stats[i];
        memcpy(*data, stats, sizeof(stats));
        *len = sizeof(stats);
        return 0;
    }
    if (s->bmRequestType == 0xc0 && s->bRequest == 0x56 && s->wValue == 0x5041 &&
        s->wIndex == 6 && s->wLength == sizeof(pa6_gpio_ticks)) {
        memcpy(*data, pa6_gpio_ticks, sizeof(pa6_gpio_ticks));
        *len = sizeof(pa6_gpio_ticks);
        return 0;
    }
#endif
    if (s->bmRequestType != 0xc0 || s->bRequest != 0x53 || s->wValue != 0x5041 ||
        s->wIndex != 6 || s->wLength != sizeof(image_t)) return -1;
    memcpy(*data, (const void *)ACTIVE_META, sizeof(image_t));
    *len = sizeof(image_t);
    return 0;
}
#endif
#include "board_pins.h"
#include "probex_build_info.h"
#include "probex_pal.h"
#include "probex_usb.h"
#include "clock_config.h"
#include "fsl_clock.h"
#include "fsl_iocon.h"
#include "fsl_reset.h"
#if PROBEX_PA6_EZH
#include "ezh.h"
#endif

static probex_board_info_t info = {
    .cpu_clock_hz = BOARD_BOOTCLOCKPLL100M_CORE_CLOCK,
    .jtag_max_clock_hz = PROBER_FIRMWARE_JTAG_MAX_HZ,
    .arm_jtag_max_clock_hz = PROBER_FIRMWARE_JTAG_MAX_HZ,
    .swd_max_clock_hz = PROBER_FIRMWARE_JTAG_MAX_HZ,
    .swd_clock_bitmap_word0 = PA6_CLOCKS_MHZ,
    .arm_jtag_clock_bitmap_word0 = PA6_CLOCKS_MHZ,
    .swd_clock_bitmap_word3 = PA6_CLOCKS_SUB_MHZ,
    .arm_jtag_clock_bitmap_word3 = PA6_CLOCKS_SUB_MHZ,
    .vtref_default_preset = PROBEX_VOLTAGE_AUTO,
    .vtref_preset_mask = 1U << PROBEX_VOLTAGE_AUTO,
    .vtref_min_mv = 1200,
    .vtref_max_mv = 5000,
    .target_reset_supported = true,
    .dmi_41_variable_idle = true,
    .cjtag_dmi_41_variable_idle = true,
    .swd_burst_irq_safe = true,
    .arm_mem_burst_all_rates = true,
    .arm_core_banked_reads = true,
};
static bool debug_enabled, vcom_enabled;

const probex_board_info_t *probex_board_info(void) { return &info; }

static void pin(unsigned n, unsigned mode)
{
    IOCON_PinMuxSet(IOCON, 0, n, IOCON_FUNC0 | IOCON_DIGITAL_EN | mode);
}

void probex_board_init(void)
{
    lpc55_init();
    /* Both FC0 and FC3 use 48 MHz, even with VCOM disabled by J4. */
    CLOCK_SetClkDiv(kCLOCK_DivFrohfClk, 2, false);
    CLOCK_EnableClock(kCLOCK_Iocon);
    CLOCK_EnableClock(kCLOCK_Gpio0);
    RESET_PeripheralReset(kGPIO0_RST_SHIFT_RSTn);
    pin(PA6_DEBUG_DISABLE, IOCON_MODE_PULLUP);
    pin(PA6_VCOM_DISABLE, IOCON_MODE_PULLUP | IOCON_PIO_ASW(1U));
    /* U10 always drives J7-2. Keep the UART at mark with J4 fitted. */
    pin(PA6_TX, IOCON_MODE_PULLUP);
    pin(PA6_DETECT, IOCON_MODE_PULLUP);
    /* P0_13/14 default to I2C electrical mode even with FUNC0 selected.
     * R21 pulls U7 DIR low. U8 is a non-inverting open-drain buffer. */
    pin(PA6_RESET_TX, IOCON_GPIO_MODE | IOCON_MODE_PULLDOWN);
    pin(PA6_ISP_CTRL, IOCON_GPIO_MODE | IOCON_MODE_PULLUP);
    pin(PA6_DIO_TX, IOCON_MODE_PULLDOWN);
    GPIO->SET[0] = PA6_BIT(PA6_ISP_CTRL);
    GPIO->CLR[0] = PA6_BIT(PA6_DIO_TX) | PA6_BIT(PA6_RESET_TX) | PA6_BIT(PA6_RESET);
    GPIO->DIRSET[0] = PA6_BIT(PA6_DIO_TX) | PA6_BIT(PA6_RESET_TX) | PA6_BIT(PA6_ISP_CTRL);
    pin(PA6_RESET, IOCON_MODE_PULLDOWN);
    pin(PA6_DIO, IOCON_MODE_PULLUP);
    pin(PA6_TDO, 0);
    /* U3 has a fixed direction and no OE. Keep its inputs defined at idle. */
    pin(PA6_CLK, IOCON_MODE_PULLDOWN);
    pin(PA6_TDI, IOCON_MODE_PULLUP);
    probex_pal_delay_us(10);
    vcom_enabled = GPIO->B[0][PA6_VCOM_DISABLE] != 0;
    debug_enabled = GPIO->B[0][PA6_DEBUG_DISABLE] != 0;
#if PROBEX_PA6_EZH
    if (debug_enabled) pa6_ezh_init();
#endif
#if PROBEX_PA6_EZH_BURST || PROBEX_PA6_FAST_GPIO
    info.cpu_clock_hz = probex_pal_cycles_hz();
    if (debug_enabled && info.cpu_clock_hz == BOARD_BOOTCLOCKPLL150M_CORE_CLOCK) {
#if PROBEX_PA6_FAST_GPIO
        info.swd_clock_bitmap_word0 = info.arm_jtag_clock_bitmap_word0 = PA6_GPIO_MHZ;
        /* Protocol bit 103 is 200 kHz. */
        info.swd_clock_bitmap_word3 |= 1U << 7;
        info.arm_jtag_clock_bitmap_word3 |= 1U << 7;
#elif PROBEX_PA6_EZH_30
        info.swd_clock_bitmap_word0 |= 1U << 30;
        info.arm_jtag_clock_bitmap_word0 |= 1U << 30;
#else
        info.swd_clock_bitmap_word1 = info.arm_jtag_clock_bitmap_word1 = 1U << (50 - 32);
#endif
    } else {
        info.swd_max_clock_hz = info.arm_jtag_max_clock_hz = info.jtag_max_clock_hz = 4000000U;
    }
#endif
    info.cjtag_supported = debug_enabled;
    info.cjtag_max_clock_hz = debug_enabled ? PROBER_FIRMWARE_CJTAG_MAX_HZ : 0;
    if (!debug_enabled) {
        info.target_reset_supported = false;
        info.swd_max_clock_hz = info.arm_jtag_max_clock_hz = info.jtag_max_clock_hz = 0;
        info.swd_clock_bitmap_word0 = info.arm_jtag_clock_bitmap_word0 = 0;
        info.swd_clock_bitmap_word3 = info.arm_jtag_clock_bitmap_word3 = 0;
    }
    probex_board_debug_pins_release();
}

bool probex_board_target_reset(uint8_t op, bool *asserted)
{
    if (!asserted || op > 2 || !debug_enabled) return false;
    uint32_t irq = probex_pal_irq_lock();
    bool ok = op != 1 || !probex_usb_protocol_reset_pending();
    if (op == 1 && ok) {
        /* Verify the pad after U7 changes direction, before enabling P0_19. */
        GPIO->CLR[0] = PA6_BIT(PA6_RESET);
        GPIO->SET[0] = PA6_BIT(PA6_RESET_TX);
        probex_pal_delay_us(1);
        ok = (GPIO->PIN[0] & PA6_BIT(PA6_RESET_TX)) != 0;
        if (ok) GPIO->DIRSET[0] = PA6_BIT(PA6_RESET);
        else probex_board_target_reset_release();
    } else if (op == 2) {
        probex_board_target_reset_release();
    }
    *asserted = (GPIO->DIR[0] & PA6_BIT(PA6_RESET)) != 0;
    probex_pal_irq_unlock(irq);
    return ok;
}

void probex_board_target_reset_release(void)
{
    GPIO->DIRCLR[0] = PA6_BIT(PA6_RESET);
    GPIO->CLR[0] = PA6_BIT(PA6_RESET_TX);
}

void probex_status_led_init(void)
{
    /* LED1 shares J3, so never drive the ISP strap high. */
    pin(PA6_LED_ISP, IOCON_MODE_PULLUP);
    GPIO->CLR[0] = PA6_BIT(PA6_LED_ISP);
}

void probex_status_led_poll(void)
{
    /* Avoid competing with CPU1 for GPIO0 on every USB service pass. */
    static bool on;
    bool configured = probex_usb_is_configured();
    if (configured == on) return;
    on = configured;
    if (on) GPIO->DIRSET[0] = PA6_BIT(PA6_LED_ISP);
    else GPIO->DIRCLR[0] = PA6_BIT(PA6_LED_ISP);
}

bool pa6_vcom_enabled(void) { return vcom_enabled; }
bool probex_board_cdc_tx_ready(bool open) { return vcom_enabled && open; }
bool probex_board_debug_gpio_available(void) { return debug_enabled; }
bool probex_board_voltage_matched_for_debug(void) { return debug_enabled; }
bool probex_board_get_voltage_status(probex_board_voltage_status_t *out) { (void)out; return false; }
probex_voltage_preset_t probex_board_get_voltage_preset(void) { return PROBEX_VOLTAGE_AUTO; }
probex_status_t probex_board_set_voltage_preset(probex_voltage_preset_t preset, bool *reconnect)
{
    (void)preset;
    if (reconnect) *reconnect = false;
    return PROBER_STATUS_UNAVAILABLE;
}
probex_status_t probex_board_bootloader_status(probex_bootloader_t dest)
{
#ifdef PA6_UF2_APP
    if (dest == PROBEX_BOOTLOADER_UF2) return PROBER_STATUS_OK;
#else
    (void)dest;
#endif
    return PROBER_STATUS_UNAVAILABLE;
}
probex_status_t probex_board_enter_bootloader(probex_bootloader_t dest)
{
#ifdef PA6_UF2_APP
    if (dest == PROBEX_BOOTLOADER_UF2) {
        __disable_irq();
        usb_dc_deinit(PROBER_USB_BUS_ID);
        probex_pal_delay_us(50000);
        PA6_REQUEST[1] = ~REQUEST_UF2;
        PA6_REQUEST[0] = REQUEST_UF2;
        __DSB();
        NVIC_SystemReset();
    }
#endif
    return probex_board_bootloader_status(dest);
}
void probex_board_debug_log(const char *text) { (void)text; }
void probex_board_mark_boot_success(void) {}
bool probex_board_poll(bool open) { (void)open; return false; }
