// SPDX-License-Identifier: BSD-3-Clause
// Long-form TAP.7 activation as in boards/pico2/cjtag.c, derived from
// CherryDAP, Copyright (c) 2025 runcheng,lu.
#include "board_hal.h"
#include "board_pins.h"
#include "cjtag_gpio.h"
#include "debug_transport_stream.h"
#include "probex_pal.h"
#include "probex_usb.h"
#include "probex_watchdog.h"
#include <string.h>

#define CLK PA6_BIT(PA6_CLK)
#define IO PA6_BIT(PA6_DIO)
#define TX PA6_BIT(PA6_DIO_TX)
#define RAM __attribute__((section(".ramfunc.pa6"), noinline))
static volatile unsigned cj_rate;
static unsigned half;
static volatile bool online;
static probex_usb_reset_guard_t guard;

bool cjtag_gpio_is_available(void) { return probex_board_info()->cjtag_supported; }
bool cjtag_gpio_is_acquired(void) { return cj_rate != 0; }
uint32_t cjtag_gpio_get_clock_hz(void) { return cj_rate; }
void pa6_cjtag_forget(void) { cj_rate = 0; online = false; }

void cjtag_gpio_get_supported_frequency_bitmap(uint32_t words[4])
{
    if (!words) return;
    words[0] = cjtag_gpio_is_available() ? 0x17U : 0;
    words[1] = words[2] = 0;
    words[3] = words[0] ? PA6_CLOCKS_SUB_MHZ | (1U << 7) : 0;
}

void cjtag_gpio_release(void)
{
    if (cj_rate) probex_board_debug_pins_release();
}

void cjtag_gpio_emergency_disable(void)
{
    if (cj_rate) probex_board_debug_pins_emergency_disable();
}

bool cjtag_gpio_acquire(uint32_t hz)
{
    if (!cjtag_gpio_is_available() || probex_swo_held() ||
        (hz != 100000 && hz != 200000 && hz != 500000 && hz != 1000000 &&
         hz != 2000000 && hz != 4000000)) return false;
    uint32_t irq = probex_pal_irq_lock();
    if (probex_usb_protocol_reset_pending()) {
        probex_pal_irq_unlock(irq);
        return false;
    }
    probex_board_debug_pins_release();
    guard = probex_usb_bind_reset_guard();
    GPIO->MASK[0] = ~(CLK | IO);
    GPIO->MPIN[0] = 0;
    GPIO->DIRSET[0] = CLK;
    cj_rate = hz;
    probex_pal_irq_unlock(irq);
    return cj_rate == hz;
}

static inline bool live(void)
{
    return cj_rate && !*guard.requested && !*guard.rx_overflow;
}

static inline __attribute__((always_inline)) void wait_ticks(unsigned ticks)
{
    uint32_t start = probex_pal_cycles32_now();
    while ((uint32_t)(probex_pal_cycles32_now() - start) < ticks) {}
}

/* Only this short section can re-enable TMSC. An emergency park masks
 * MPIN and clears cj_rate, including during a long raw transfer. */
static inline __attribute__((always_inline)) bool drive(unsigned level)
{
    GPIO->MPIN[0] = level;
    if (GPIO->DIR[0] & IO) return live();
    uint32_t irq = probex_pal_irq_lock();
    bool ok = live();
    if (ok) {
        GPIO->B[0][PA6_DIO] = level != 0;
        GPIO->SET[0] = TX;
        __DSB();
        wait_ticks(PA6_TURN_TICKS);
        ok = (GPIO->PIN[0] & TX) != 0;
        if (ok) GPIO->DIRSET[0] = IO;
        else probex_board_debug_pins_release();
    }
    probex_pal_irq_unlock(irq);
    return ok;
}

/* Keep TCKC high between logical clocks. Release U4 before the falling
 * edge of the TDO slot and sample late in its low phase. */
static RAM int cj_symbol(unsigned tms, unsigned tdi)
{
    unsigned ntdi = tdi ? 0 : IO;
    if (!drive(ntdi)) return -1;
    wait_ticks(half);
    GPIO->MPIN[0] = CLK | ntdi;
    wait_ticks(half);
    GPIO->MPIN[0] = tms ? IO : 0;
    wait_ticks(half);
    GPIO->MPIN[0] = CLK | (tms ? IO : 0);
    uint32_t rise = probex_pal_cycles32_now();
    GPIO->DIRCLR[0] = IO;
    GPIO->CLR[0] = TX;
    __DSB();
    wait_ticks(PA6_TURN_TICKS);
    if (GPIO->PIN[0] & TX) {
        probex_board_debug_pins_release();
        return -1;
    }
    while ((uint32_t)(probex_pal_cycles32_now() - rise) < half) {}
    GPIO->MPIN[0] = 0;
    wait_ticks(half);
    unsigned bit = (GPIO->PIN[0] >> PA6_DIO) & 1U;
    GPIO->MPIN[0] = CLK;
    wait_ticks(half);
    return live() ? (int)bit : -1;
}

static bool escape(unsigned edges, bool high)
{
    if (!high && !drive(0)) return false;
    wait_ticks(half);
    GPIO->MPIN[0] = CLK;
    wait_ticks(half);
    for (unsigned i = 0; i < edges && live(); ++i) {
        GPIO->MPIN[0] = CLK | ((i & 1U) ? 0 : IO);
        wait_ticks(2 * half);
    }
    GPIO->MPIN[0] = 0;
    wait_ticks(half);
    return live();
}

bool cjtag_gpio_escape_sequence(uint8_t edges)
{
    if (!edges || !live()) return false;
    online = false;
    half = probex_pal_cycles_hz() / 200000U;
    return escape(edges, false);
}

static bool entry(unsigned value, unsigned count, bool oscan)
{
    while (count--) {
        unsigned bit = value & 1U;
        if (oscan) {
            if (cj_symbol(bit, 0) < 0) return false;
        } else {
            if (!drive(bit * IO)) return false;
            wait_ticks(half);
            GPIO->MPIN[0] = CLK | (bit * IO);
            wait_ticks(half);
        }
        value >>= 1;
    }
    return live();
}

static bool command(unsigned op, unsigned arg, bool oscan)
{
    return entry(1U | (3U << (op + 2)), op + 5, oscan) &&
           entry(1U | (3U << (arg + 2)), arg + 5, oscan);
}

bool cjtag_gpio_reenter(void)
{
    unsigned hz = cj_rate;
    if (!hz || !cjtag_gpio_escape_sequence(10) || !entry(0x3fffff, 24, false) ||
        !escape(7, true) || !entry(0, 36, false) || !entry(13, 5, false) ||
        !entry(13, 5, false) || !entry(25, 6, false) || !command(1, 1, false) ||
        !command(3, 9, false) || !entry(0, 4, false) || !command(7, 0, true) ||
        !entry(0, 1, true) || !entry(0, 4, false) || !entry(27, 6, true)) return false;
    half = (probex_pal_cycles_hz() + 2 * hz - 1) / (2 * hz);
    online = true;
    return live();
}

bool cjtag_gpio_zero_bit_scans(uint16_t count)
{
    if (!count || !online) return false;
    while (count--) {
        if (!entry(13, 5, true)) return false;
        if (!(count & 63U)) probex_watchdog_progress();
    }
    return true;
}

static bool clock_bit(bool tms, bool tdi, bool *tdo)
{
    if (!online) return false;
    int bit = cj_symbol(tms, tdi);
    if (bit < 0) return false;
    if (tdo) *tdo = bit != 0;
    return true;
}

static RAM bool cj_scan(const uint8_t *src, uint8_t *dst, size_t bits, bool raw, bool exit_last)
{
    if (!online || !bits) return false;
    unsigned data = 0;
    for (size_t i = 0; i < bits; ++i) {
        unsigned pos = raw ? 2 * i : i;
        unsigned v = src ? src[pos / 8] >> (pos % 8) : 0;
        int bit = cj_symbol(raw ? v & 2U : exit_last && i + 1 == bits, v & 1U);
        if (bit < 0) return false;
        data |= (unsigned)bit << (i % 8);
        if ((i & 7U) == 7U || i + 1 == bits) {
            if (dst) dst[i / 8] = data;
            data = 0;
        }
        if ((i & 255U) == 255U) probex_watchdog_progress();
    }
    return true;
}

bool cjtag_gpio_execute(const uint8_t *cycles, uint8_t *tdo, size_t bits)
{
    return cycles && tdo && cj_scan(cycles, tdo, bits, true, false);
}

static bool cj_shift(const uint8_t *tdi, uint8_t *tdo, size_t bits, bool exit_last)
{
    return cj_scan(tdi, tdo, bits, false, exit_last);
}

/* RTI -> Shift-DR -> Update-DR -> RTI, plus the shared TAP's two recovery clocks. */
static RAM bool scan41(uint64_t tx, uint64_t *rx, unsigned idle)
{
    if (!online || cj_symbol(1, 1) < 0 || cj_symbol(0, 1) < 0 || cj_symbol(0, 1) < 0) return false;
    uint64_t value = 0;
    for (unsigned i = 0; i < 41; ++i) {
        int bit = cj_symbol(i == 40, tx & 1U);
        if (bit < 0) return false;
        value |= (uint64_t)bit << i;
        tx >>= 1;
    }
    if (cj_symbol(1, 1) < 0 || cj_symbol(0, 1) < 0 || cj_symbol(0, 1) < 0 || cj_symbol(0, 1) < 0) return false;
    while (idle--) if (cj_symbol(0, 1) < 0) return false;
    *rx = value;
    return true;
}

static bool scan_bytes(const uint8_t *tdi, uint8_t *tdo, uint32_t idle)
{
    if (!tdi || !tdo) return false;
    uint64_t tx = 0, rx;
    memcpy(&tx, tdi, 6);
    if (!scan41(tx, &rx, idle)) return false;
    memcpy(tdo, &rx, 6);
    return true;
}

static uint64_t cj_packed(uint32_t lo, uint32_t hi, uint32_t idle)
{
    uint64_t rx;
    return scan41(((uint64_t)hi << 32) | lo, &rx, idle) ? jtag_dmi_pack_data(rx) : 0;
}

static uint32_t cj_status(uint32_t lo, uint32_t hi, uint32_t idle)
{
    uint64_t result = cj_packed(lo, hi, idle);
    return result ? 4U | (result & 3U) : 0;
}

/* Keep SBA batches on CPU1. Only commit a word after the target returned
 * success, and never clock a subsequent request after BUSY or cancellation. */
static RAM uint64_t cj_burst(const uint8_t *write, uint8_t *read, size_t count,
    uint32_t high, uint32_t idle, const debug_transport_dmi_stream_t *stream,
    const _Atomic uint32_t *generation, uint32_t epoch)
{
    if (!stream || (!write && !read)) return 4ULL << 32;
    for (size_t i = 0; i < count; ++i) {
        if (!debug_transport_dmi_stream_bound_guard_fast_inline(stream) ||
            (generation && atomic_load_explicit(generation, memory_order_acquire) != epoch))
            return (4ULL << 32) | i;
        uint64_t op = write ? ((uint64_t)probex_load_le32(write + 4*i) << 2) | 2U : 1U;
        uint64_t rx;
        if (!scan41(((uint64_t)high << 32) | op, &rx, idle)) return (4ULL << 32) | i;
        if (rx & 3U) return ((rx & 3U) << 32) | i;
        if (!write) probex_store_le32(read + 4*i, rx >> 2);
        if ((i & 15U) == 15U) probex_watchdog_progress();
    }
    return count;
}

const jtag_tap_backend_t *cjtag_gpio_tap_backend(void)
{
    static const jtag_tap_backend_t backend = {
        .reset = cjtag_gpio_reenter, .clock = clock_bit, .shift = cj_shift, .scan_dr_41_idle = scan_bytes,
    };
    return &backend;
}

bool cjtag_gpio_bind_dmi_stream_backend(jtag_dmi_stream_backend_t *backend)
{
    if (!backend || !online || !live()) return false;
    *backend = (jtag_dmi_stream_backend_t){
        .scan_data = jtag_tap_scan_dr_41_idle, .scan_status = jtag_tap_scan_dr_41_idle_status,
        .scan_data_packed = cj_packed, .scan_status_packed = cj_status, .burst = cj_burst,
    };
    return true;
}

void cjtag_gpio_bind_continuous_scanner(jtag_dmi_stream_backend_t *backend, bool periodic)
{
    (void)backend;
    (void)periodic;
}
