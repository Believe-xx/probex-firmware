/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * 0-LUT IEEE 1149.7 cJTAG (2-Wire Star-2, Class T4 / OScan1) bit-bang backend
 * for AGM AG32 (`ports/ag32` + `boards/ag32_fpga`).
 *
 * Dual-path pin control (zero FPGA LUTs, zero bitstream rebuild):
 *   - FPGA mode (`ag32_board_fpga_ctx() != NULL`): drives TCKC (SWCLK) and
 *     TMSC (SWDIO) atomically via `AGPX_REG_PINS` (`RAW_EN`), honoring all
 *     16-pad `AG32PINS` crossbar pin remappings automatically.
 *   - 0-LUT `gpio-allpins` mode: drives PL061 `GPIOx` `swclk_bit`/`swdio_bit`
 *     directly (following the AG32 PL061 rule: DIR output before DATA write).
 *
 * Timing matches upstream `src/jtag/cjtag_gpio.c` / `boards/pico1/cjtag.c`:
 *   - Long-form control-level OScan1 activation sequence (variant 5)
 *   - Sample TDO at the end of TCKC low phase (CJTAG_SAMPLE_POINT = 2)
 */
#include "cjtag_gpio.h"

#include "ag32_dbg_fpga.h"
#include "ag32_dbg_gpio.h"
#include "board_hal.h"
#include "board_pins.h"
#include "probex_pal.h"
#include "probex_usb.h"

#include <string.h>

#if PROBEX_ENABLE_CJTAG

#define AG32_CJTAG_MHZ_BITMAP     0x1EU                 /* 1, 2, 3, 4 MHz */
#define AG32_CJTAG_SUB_MHZ_BITMAP ((1U << 5) | (1U << 11)) /* 100 kHz, 500 kHz */

extern ag32_dbg_fpga_t *ag32_board_fpga_ctx(void);
extern ag32_dbg_gpio_t *ag32_board_gpio_ctx(void);

typedef struct {
    ag32_dbg_fpga_t *fpga;
    ag32_dbg_gpio_t *gpio;
    uint32_t         rate_hz;
    uint32_t         half_cyc;
    bool             use_fpga;
    bool             online;
} ag32_cjtag_state_t;

static ag32_cjtag_state_t s_cj;

#ifdef PROBEX_AG32_HOST_TEST
/* Optional wire-level hook for deterministic host unit tests. */
typedef bool (*ag32_cjtag_mock_pin_fn_t)(bool tck, bool tmsc_oe, bool tmsc_out);
static ag32_cjtag_mock_pin_fn_t s_mock_pin_fn;

void ag32_cjtag_test_set_mock(ag32_cjtag_mock_pin_fn_t fn)
{
    s_mock_pin_fn = fn;
}
#endif

static inline void cj_delay_cyc(uint32_t cyc)
{
#ifndef PROBEX_AG32_HOST_TEST
    if (cyc <= 8U) {
        return;
    }
    const uint32_t t0   = probex_pal_cycles32_now();
    const uint32_t wait = cyc - 6U;
    while ((uint32_t)(probex_pal_cycles32_now() - t0) < wait) {
    }
#else
    (void)cyc;
#endif
}

static inline void cj_delay_us(uint32_t us)
{
#ifndef PROBEX_AG32_HOST_TEST
    probex_pal_delay_us(us);
#else
    (void)us;
#endif
}

static inline bool cj_pins_write_read(bool tck, bool tmsc_oe, bool tmsc_out)
{
#ifdef PROBEX_AG32_HOST_TEST
    if (s_mock_pin_fn != NULL) {
        return s_mock_pin_fn(tck, tmsc_oe, tmsc_out);
    }
    return false;
#else
    if (s_cj.use_fpga && s_cj.fpga != NULL && s_cj.fpga->regs != NULL) {
        uint32_t v = AGPX_PIN_RAW_EN | AGPX_PIN_SWCLK_OE;
        if (s_cj.fpga->nrst_lo) {
            v |= AGPX_PIN_NRST_LO;
        }
        if (tck) {
            v |= AGPX_PIN_SWCLK_OUT;
        }
        if (tmsc_oe) {
            v |= AGPX_PIN_SWDIO_OE;
            if (tmsc_out) {
                v |= AGPX_PIN_SWDIO_OUT;
            }
        }
        s_cj.fpga->regs->PINS = v;
        return ((s_cj.fpga->regs->PINS & AGPX_PIN_IN_SWDIO) != 0U);
    }
    if (s_cj.gpio != NULL && s_cj.gpio->gpio_base != 0U) {
        volatile uint32_t *dir = (volatile uint32_t *)(s_cj.gpio->gpio_base + 0x400U);
        const uint8_t ck = s_cj.gpio->swclk_bit;
        const uint8_t io = s_cj.gpio->swdio_bit;
        volatile uint32_t *ck_reg = (volatile uint32_t *)(s_cj.gpio->gpio_base + ((uint32_t)ck << 2));
        volatile uint32_t *io_reg = (volatile uint32_t *)(s_cj.gpio->gpio_base + ((uint32_t)io << 2));
        if (tmsc_oe) {
            *dir |= (uint32_t)(ck | io);
            *io_reg = tmsc_out ? io : 0U;
        } else {
            *dir = (*dir | ck) & ~(uint32_t)io;
        }
        *ck_reg = tck ? ck : 0U;
        return (*io_reg != 0U);
    }
    return false;
#endif
}

static inline void cj_drive_slot(bool level, uint32_t half_cyc)
{
    (void)cj_pins_write_read(false, true, level);
    cj_delay_cyc(half_cyc);
    (void)cj_pins_write_read(true, true, level);
    cj_delay_cyc(half_cyc);
}

static inline bool cj_sample_slot(uint32_t half_cyc)
{
    /* Release TMSC before/with TCKC falling edge so target owns the line,
     * sample at the end of the TCKC low phase (CJTAG_SAMPLE_POINT = 2). */
    (void)cj_pins_write_read(false, false, false);
    cj_delay_cyc(half_cyc);
    const bool tdo = cj_pins_write_read(false, false, false);
    (void)cj_pins_write_read(true, false, false);
    cj_delay_cyc(half_cyc);
    return tdo;
}

static inline bool cj_oscan1_bit(bool tms, bool tdi)
{
    const uint32_t hc = s_cj.half_cyc;
    cj_drive_slot(!tdi, hc);
    cj_drive_slot(tms, hc);
    return cj_sample_slot(hc);
}

/* Slow entry-sequence bit slot (~100 kHz, 5 us low + 5 us high). */
static void cj_entry_slot(bool value, bool drive)
{
    if (!drive) {
        (void)cj_pins_write_read(true, false, false);
    }
    (void)cj_pins_write_read(false, drive, value);
    cj_delay_us(5U);
    (void)cj_pins_write_read(true, drive, value);
    cj_delay_us(5U);
}

static void cj_entry_bits(uint32_t data, unsigned count, bool oscan)
{
    while (count-- > 0U) {
        if (oscan) {
            cj_entry_slot(true, true); /* nTDI = 1 -> logical TDI = 0 */
        }
        cj_entry_slot((data & 1U) != 0U, true);
        if (oscan) {
            cj_entry_slot(false, false);
        }
        data >>= 1;
    }
}

static void cj_escape_raw(uint8_t edges, bool start_tck_high)
{
    (void)cj_pins_write_read(start_tck_high, true, false);
    cj_delay_us(5U);
    (void)cj_pins_write_read(true, true, false);
    cj_delay_us(5U);
    for (uint8_t i = 0U; i < edges; ++i) {
        (void)cj_pins_write_read(true, true, (i & 1U) == 0U);
        cj_delay_us(10U);
    }
    (void)cj_pins_write_read(false, true, false);
    cj_delay_us(5U);
}

static void cj_entry_command(unsigned op, unsigned arg, bool oscan)
{
    /* Select-DR, Capture-DR, N shifts, Exit1-DR, Update-DR, Idle. */
    cj_entry_bits(1U | (3U << (op + 2U)), op + 5U, oscan);
    cj_entry_bits(1U | (3U << (arg + 2U)), arg + 5U, oscan);
}

static bool cj_rate_supported(uint32_t hz)
{
    if (hz == 100000U || hz == 500000U) {
        return true;
    }
    if (hz == 0U || hz > AG32_BOARD_CJTAG_MAX || (hz % 1000000U) != 0U) {
        return false;
    }
    return (AG32_CJTAG_MHZ_BITMAP & (1U << (hz / 1000000U))) != 0U;
}

void ag32_cjtag_disconnect(void)
{
    if (s_cj.use_fpga && s_cj.fpga != NULL && s_cj.fpga->regs != NULL) {
#ifndef PROBEX_AG32_HOST_TEST
        uint32_t v = s_cj.fpga->nrst_lo ? AGPX_PIN_NRST_LO : 0U;
        s_cj.fpga->regs->PINS = v;
#endif
    }
    s_cj.rate_hz = 0U;
    s_cj.online  = false;
}

bool cjtag_gpio_is_available(void)
{
    return true;
}

bool cjtag_gpio_is_acquired(void)
{
    return s_cj.rate_hz != 0U;
}

uint32_t cjtag_gpio_get_clock_hz(void)
{
    return s_cj.rate_hz;
}

void cjtag_gpio_get_supported_frequency_bitmap(uint32_t words[4])
{
    if (words == NULL) {
        return;
    }
    words[0] = AG32_CJTAG_MHZ_BITMAP;
    words[1] = 0U;
    words[2] = 0U;
    words[3] = AG32_CJTAG_SUB_MHZ_BITMAP;
}

bool cjtag_gpio_acquire(uint32_t clock_hz)
{
    if (!cj_rate_supported(clock_hz) || probex_usb_protocol_reset_pending()) {
        return false;
    }
    probex_board_debug_pins_release();

    s_cj.fpga     = ag32_board_fpga_ctx();
    s_cj.gpio     = ag32_board_gpio_ctx();
    s_cj.use_fpga = (s_cj.fpga != NULL);
    s_cj.online   = false;

    const uint32_t sys_hz = probex_pal_cycles_hz();
    uint32_t half_cyc = (clock_hz != 0U) ? (sys_hz / (clock_hz * 2U)) : 80U;
    /* Account for AHB/GPIO write overhead (~12 cycles per half-period). */
    s_cj.half_cyc = (half_cyc > 12U) ? (half_cyc - 12U) : 0U;
    s_cj.rate_hz  = clock_hz;

    /* Park TCKC low, TMSC Hi-Z until cjtag_gpio_reenter() activates OScan1. */
    (void)cj_pins_write_read(false, false, false);
    return true;
}

void cjtag_gpio_release(void)
{
    ag32_cjtag_disconnect();
    probex_board_debug_pins_release();
}

void cjtag_gpio_emergency_disable(void)
{
    ag32_cjtag_disconnect();
    probex_board_debug_pins_emergency_disable();
}

bool cjtag_gpio_escape_sequence(uint8_t edges)
{
    if (s_cj.rate_hz == 0U || edges == 0U || probex_usb_protocol_reset_pending()) {
        return false;
    }
    s_cj.online = false;
    cj_escape_raw(edges, false);
    return s_cj.rate_hz != 0U;
}

bool cjtag_gpio_reenter(void)
{
    /* Long-form control-level OScan1 activation sequence (variant 5). */
    if (!cjtag_gpio_escape_sequence(10U)) {
        return false;
    }
    cj_entry_bits(0x3FFFFFUL, 24U, false);
    cj_escape_raw(7U, true);
    cj_entry_bits(0U, 36U, false);
    cj_entry_bits(0x0DU, 5U, false);
    cj_entry_bits(0x0DU, 5U, false);
    cj_entry_bits(0x19U, 6U, false);
    cj_entry_command(1U, 1U, false); /* STC1.SREDGE */
    cj_entry_command(3U, 9U, false); /* STFMT = OScan1 */
    cj_entry_bits(0U, 4U, false);
    cj_entry_command(7U, 0U, true);  /* MSC */
    cj_entry_bits(0U, 1U, true);
    cj_entry_bits(0U, 4U, false);
    cj_entry_bits(0x1BU, 6U, true);
    (void)cj_pins_write_read(false, false, false);

    if (s_cj.rate_hz == 0U || probex_usb_protocol_reset_pending()) {
        return false;
    }
    s_cj.online = true;
    return true;
}

static inline bool cj_running(void)
{
    return s_cj.online && (s_cj.rate_hz != 0U) && !probex_usb_protocol_reset_pending();
}

bool cjtag_gpio_execute(const uint8_t *cycles, uint8_t *tdo, size_t bit_count)
{
    if (!cj_running() || cycles == NULL || tdo == NULL || bit_count == 0U) {
        return false;
    }
    memset(tdo, 0, (bit_count + 7U) / 8U);
    for (size_t i = 0U; i < bit_count; ++i) {
        const uint8_t sym = (uint8_t)((cycles[i >> 2] >> ((i & 3U) * 2U)) & 3U);
        const bool tdi = (sym & 1U) != 0U;
        const bool tms = (sym & 2U) != 0U;
        if (cj_oscan1_bit(tms, tdi)) {
            tdo[i >> 3] |= (uint8_t)(1U << (i & 7U));
        }
    }
    (void)cj_pins_write_read(false, false, false);
    return true;
}

bool cjtag_gpio_zero_bit_scans(uint16_t count)
{
    if (!cj_running()) {
        return false;
    }
    /* TMS = 1, 0, 1, 1, 0 in wire order (Select-DR, Capture-DR, Exit1-DR, Update-DR, Idle). */
    static const uint8_t k_zbs_tms[5] = { 1U, 0U, 1U, 1U, 0U };
    while (count-- > 0U) {
        for (size_t i = 0U; i < 5U; ++i) {
            (void)cj_oscan1_bit(k_zbs_tms[i] != 0U, false);
        }
        if (!cj_running()) {
            return false;
        }
    }
    (void)cj_pins_write_read(false, false, false);
    return true;
}

static bool cj_clock_bit(bool tms, bool tdi, bool *tdo)
{
    if (!cj_running()) {
        return false;
    }
    const bool bit = cj_oscan1_bit(tms, tdi);
    (void)cj_pins_write_read(false, false, false);
    if (tdo != NULL) {
        *tdo = bit;
    }
    return true;
}

static bool cj_shift(const uint8_t *tdi, uint8_t *tdo, size_t bit_count, bool exit_on_last)
{
    if (!cj_running() || bit_count == 0U) {
        return false;
    }
    if (tdo != NULL) {
        memset(tdo, 0, (bit_count + 7U) / 8U);
    }
    for (size_t i = 0U; i < bit_count; ++i) {
        const bool in_bit = (tdi != NULL) ? (((tdi[i >> 3] >> (i & 7U)) & 1U) != 0U) : false;
        const bool tms    = exit_on_last && (i + 1U == bit_count);
        const bool out    = cj_oscan1_bit(tms, in_bit);
        if (tdo != NULL && out) {
            tdo[i >> 3] |= (uint8_t)(1U << (i & 7U));
        }
    }
    (void)cj_pins_write_read(false, false, false);
    return true;
}

static bool cj_scan_dr_41_idle(const uint8_t tdi[6], uint8_t tdo[6], uint32_t additional_idle_cycles)
{
    if (!cj_running() || tdi == NULL || tdo == NULL) {
        return false;
    }
    /* Run-Test/Idle -> Select-DR (1) -> Capture-DR (0) -> Shift-DR (0) */
    (void)cj_oscan1_bit(true,  false);
    (void)cj_oscan1_bit(false, false);
    (void)cj_oscan1_bit(false, false);

    memset(tdo, 0, 6U);
    for (unsigned i = 0U; i < 41U; ++i) {
        const bool in_bit = ((tdi[i >> 3] >> (i & 7U)) & 1U) != 0U;
        const bool tms    = (i == 40U); /* Exit1-DR on last bit */
        if (cj_oscan1_bit(tms, in_bit)) {
            tdo[i >> 3] |= (uint8_t)(1U << (i & 7U));
        }
    }

    /* Exit1-DR -> Update-DR (1) -> Run-Test/Idle (0) + extra idle clocks */
    (void)cj_oscan1_bit(true,  false);
    (void)cj_oscan1_bit(false, false);
    for (uint32_t i = 0U; i < additional_idle_cycles; ++i) {
        (void)cj_oscan1_bit(false, false);
    }
    (void)cj_pins_write_read(false, false, false);
    return true;
}

const jtag_tap_backend_t *cjtag_gpio_tap_backend(void)
{
    static const jtag_tap_backend_t backend = {
        .reset           = cjtag_gpio_reenter,
        .clock           = cj_clock_bit,
        .shift           = cj_shift,
        .scan_dr_41_idle = cj_scan_dr_41_idle,
    };
    return &backend;
}

bool cjtag_gpio_bind_dmi_stream_backend(jtag_dmi_stream_backend_t *backend)
{
    if (backend == NULL || !cj_running()) {
        return false;
    }
    memset(backend, 0, sizeof(*backend));
    backend->scan_data   = jtag_tap_scan_dr_41_idle;
    backend->scan_status = jtag_tap_scan_dr_41_idle_status;
    return true;
}

void cjtag_gpio_bind_continuous_scanner(jtag_dmi_stream_backend_t *backend, bool periodic)
{
    (void)backend;
    (void)periodic;
}

#endif /* PROBEX_ENABLE_CJTAG */
