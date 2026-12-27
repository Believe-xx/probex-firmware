// SPDX-License-Identifier: BSD-3-Clause
#include "board_hal.h"
#include "board_pins.h"
#include "fsl_iocon.h"
#include "arm_jtag.h"
#include "jtag_gpio.h"
#include "debug_transport_stream.h"
#include "probex_pal.h"
#include "probex_watchdog.h"
#include "probex_usb.h"
#include "swd_wire.h"
#include <string.h>
#if PROBEX_PA6_EZH
#include "ezh.h"
#endif

#define SCAN_RAM __attribute__((section(".ramfunc.pa6"), noinline))
enum link { OFF, SWD, JTAG, ARM_JTAG };
static volatile enum link active;
static uint32_t rate, half_period;
static probex_usb_reset_guard_t reset_guard;

/* PA6 has no deferred USB IRQ. These are the same two live atomic flags
 * tested by probex_usb_protocol_reset_pending(), bound at acquisition. */
static inline __attribute__((always_inline)) bool cancelled(void)
{
    return *reset_guard.requested || *reset_guard.rx_overflow;
}

bool probex_board_jtag_clock_supported(uint32_t hz)
{
    if (!probex_board_debug_gpio_available()) return false;
#if PROBEX_PA6_EZH_50
    if (hz == 50000000U) return probex_board_info()->jtag_max_clock_hz == hz;
#endif
#if PROBEX_PA6_EZH_FAST
    if (hz == 2000000 || hz == 4000000) return true;
#endif
    return hz == 100000 || hz == 500000 || hz == 1000000;
}

bool probex_board_arm_jtag_rate_supported(uint32_t hz) { return probex_board_jtag_clock_supported(hz); }
bool probex_wire_jtag_prepare(uint32_t hz) { return probex_board_jtag_clock_supported(hz); }
bool probex_swd_rate_supported(uint32_t hz) { return probex_board_jtag_clock_supported(hz); }
bool probex_board_swd_prepare_clock(uint32_t hz) { return probex_swd_rate_supported(hz); }

void probex_board_jtag_get_supported_frequency_bitmap(uint32_t words[4])
{
    words[0] = probex_board_info()->arm_jtag_clock_bitmap_word0;
    words[1] = probex_board_info()->arm_jtag_clock_bitmap_word1;
    words[2] = 0;
    words[3] = probex_board_info()->arm_jtag_clock_bitmap_word3;
}

uint32_t probex_board_jtag_half_period_cycles(uint32_t hz)
{
    if (!probex_board_jtag_clock_supported(hz)) return 0;
    /* Never round a half period down (12.5 ticks at 4 MHz). */
    return (probex_pal_cycles_hz() + 2U * hz - 1U) / (2U * hz);
}

/* Change U4 DIR only while P0_2 is input. Allow at least 100 ns for
 * the old driver to turn off before enabling the new one or clocking. */
static inline bool data_direction(bool drive, bool first)
{
#if PROBEX_PA6_EZH
    unsigned dir = pa6_ezh_dir(), levels = pa6_ezh_levels();
    const unsigned dio = PA6_BIT(PA6_DIO);
    if (drive) levels = (levels & ~dio) | (first ? dio : 0U);
    if (!!(dir & dio) == drive)
        return !drive || levels == pa6_ezh_levels() || pa6_ezh_lines(levels, dir);
    if (!drive && !pa6_ezh_lines(levels, dir & ~dio)) return false;
#else
    if (drive) GPIO->B[0][PA6_DIO] = first;
    if (((GPIO->DIR[0] & PA6_BIT(PA6_DIO)) != 0) == drive) return true;
    if (!drive) GPIO->DIRCLR[0] = PA6_BIT(PA6_DIO);
#endif
    GPIO->B[0][PA6_DIO_TX] = drive;
    __DSB();
    uint32_t start = probex_pal_cycles32_now();
    while ((uint32_t)(probex_pal_cycles32_now() - start) < PA6_TURN_TICKS) {}
    if (((GPIO->PIN[0] & PA6_BIT(PA6_DIO_TX)) != 0) != drive) {
        probex_board_debug_pins_release();
        return false;
    }
#if PROBEX_PA6_EZH
    if (drive) return pa6_ezh_lines(levels, dir | dio);
#else
    if (drive) GPIO->DIRSET[0] = PA6_BIT(PA6_DIO);
#endif
    return true;
}

void probex_board_debug_pins_release(void)
{
    active = OFF;
#if PROBEX_PA6_EZH
    pa6_ezh_stop();
#endif
    /* A USB reset can interrupt the SRAM loop even between two edges.
     * Block any remaining MPIN writes before parking U3 and releasing U4. */
    GPIO->MASK[0] = UINT32_MAX;
    GPIO->CLR[0] = PA6_BIT(PA6_CLK);
    GPIO->DIRCLR[0] = PA6_SCAN_MASK;
    GPIO->CLR[0] = PA6_BIT(PA6_DIO_TX);
    pa6_wch_forget();
}

void probex_board_debug_pins_emergency_disable(void)
{
    probex_board_debug_pins_release();
    probex_board_target_reset_release();
}

void probex_wire_emergency_disable(void) { probex_board_debug_pins_emergency_disable(); }
void probex_board_debug_pins_park(void) { probex_board_debug_pins_release(); }
void probex_board_debug_pins_clear_park(void) {}

static volatile bool swo_held;
bool probex_swo_held(void) { return swo_held; }

/* CPU1 owns IOCON. Serialize changes with the mailbox park handler. */
bool pa6_swo_mux(bool enable)
{
    uint32_t irq = probex_pal_irq_lock();
    bool ok = !enable || ((active == OFF || active == SWD) && !probex_usb_protocol_reset_pending());
    if (ok) {
        unsigned func = enable ? IOCON_FUNC1 : IOCON_FUNC0;
#if PROBEX_PA6_EZH
        if (!enable && active == SWD) func = IOCON_FUNC15;
#endif
        volatile uint32_t *pad = &IOCON->PIO[0][PA6_TDO];
        *pad = (*pad & ~IOCON_PIO_FUNC_MASK) | func;
        __DSB();
        ok = (*pad & IOCON_PIO_FUNC_MASK) == func;
        swo_held = enable && ok;
    }
    probex_pal_irq_unlock(irq);
    return ok;
}

static bool acquire(enum link mode, uint32_t hz)
{
    if (mode != SWD && probex_swo_held()) return false;
    uint32_t half = probex_board_jtag_half_period_cycles(hz);
    uint32_t irq = probex_pal_irq_lock();
    bool ok = half && !probex_usb_protocol_reset_pending();
    if (ok) {
        probex_board_debug_pins_release();
        reset_guard = probex_usb_bind_reset_guard();
        rate = hz;
        half_period = half;
#if PROBEX_PA6_EZH
        ok = pa6_ezh_start(half);
        if (ok && mode != SWD)
            ok = pa6_ezh_lines(pa6_ezh_levels(), PA6_BIT(PA6_CLK) | PA6_BIT(PA6_TDI)) &&
                 data_direction(true, true);
        if (!ok) probex_board_debug_pins_release();
#else
        GPIO->MASK[0] = ~PA6_SCAN_MASK;
        GPIO->MPIN[0] = PA6_BIT(PA6_TDI) | PA6_BIT(PA6_DIO);
        GPIO->DIRSET[0] = PA6_BIT(PA6_CLK);
        if (mode != SWD) {
            GPIO->DIRSET[0] = PA6_BIT(PA6_TDI);
            ok = data_direction(true, true);
        }
#endif
        if (ok) active = mode;
    }
    probex_pal_irq_unlock(irq);
    return ok;
}

bool probex_board_debug_pins_acquire(uint32_t hz) { return acquire(JTAG, hz); }
bool probex_wire_arm_jtag_start(uint32_t hz) { return acquire(ARM_JTAG, hz); }
bool probex_wire_arm_jtag_active(void) { return active == ARM_JTAG; }
void probex_wire_arm_jtag_stop(void) { if (active == ARM_JTAG) probex_board_debug_pins_release(); }
bool probex_swd_start(uint32_t hz) { return acquire(SWD, hz); }
bool probex_swd_start_sequence(uint32_t hz) { return acquire(SWD, hz); }
void probex_swd_stop(void) { if (active == SWD) probex_board_debug_pins_release(); }

bool probex_board_swj_pins(bool jtag, uint8_t output, uint8_t select, uint8_t *sample)
{
    uint32_t irq = probex_pal_irq_lock();
    bool ok = sample && active != OFF && jtag == (active != SWD) && !probex_usb_protocol_reset_pending();
    if (ok && (select & 2U)) ok = data_direction(true, (output & 2U) != 0);
#if PROBEX_PA6_EZH
    if (ok && jtag && (select & 4U))
        ok = pa6_ezh_lines((pa6_ezh_levels() & ~2U) | ((output >> 1) & 2U), pa6_ezh_dir());
    if (ok && (select & 1U)) {
        probex_pal_delay_us(1);
        ok = pa6_ezh_lines((pa6_ezh_levels() & ~1U) | (output & 1U), pa6_ezh_dir());
    }
#else
    if (ok) {
        if (jtag && (select & 4U)) GPIO->B[0][PA6_TDI] = (output >> 2) & 1U;
        if (select & 1U) {
            probex_pal_delay_us(1);
            GPIO->B[0][PA6_CLK] = output & 1U;
        }
    }
#endif
    if (ok) {
        probex_pal_delay_us(1);
        uint32_t p = GPIO->PIN[0];
        *sample = (p & 1U) | ((p & 4U) >> 1);
        if (jtag) *sample |= ((p & 2U) << 1) | (p & 8U);
    }
    probex_pal_irq_unlock(irq);
    return ok;
}

static inline bool clock_low(void)
{
#if PROBEX_PA6_EZH
    return pa6_ezh_lines(pa6_ezh_levels() & ~1U, pa6_ezh_dir());
#else
    GPIO->B[0][PA6_CLK] = 0;
    return true;
#endif
}

#if !PROBEX_PA6_EZH
/* Each low-phase store sets the clock and both data bits atomically.
 * Time from the actual edge so an interrupt never shortens the next pulse. */
static inline __attribute__((always_inline)) void hold(uint32_t edge, unsigned half)
{
    while ((uint32_t)(probex_pal_cycles32_now() - edge) < half) {}
}

static inline __attribute__((always_inline)) unsigned rise(unsigned levels, uint32_t half, bool capture,
                                                          uint32_t *edge)
{
    GPIO->MPIN[0] = levels;
    hold(probex_pal_cycles32_now(), half);
    unsigned pins = capture ? GPIO->PIN[0] : 0;
    GPIO->MPIN[0] = levels | 1U;
    *edge = probex_pal_cycles32_now();
    return pins;
}

static inline __attribute__((always_inline)) unsigned clock_bit(unsigned levels, uint32_t half, bool capture)
{
    uint32_t edge;
    unsigned pins = rise(levels, half, capture, &edge);
    hold(edge, half);
    return pins;
}

#endif
#if !PROBEX_PA6_EZH
/* Bind both ends of the fold to the interval from the high edge timestamp
 * to the first timer poll. These compiler barriers emit no instructions. */
static inline __attribute__((always_inline)) unsigned parity_high(uint32_t value, uint32_t edge)
{
    __asm volatile ("" : "+r"(value) : "r"(edge) : "memory");
    unsigned parity = pa6_parity32(value);
    __asm volatile ("" : : "r"(parity) : "memory");
    return parity;
}
#endif

/* Always release SWDIO before the falling edge after Park. */
static SCAN_RAM bool swd_turn(bool drive, bool first)
{
    uint32_t irq = probex_pal_irq_lock();
    bool ok = active == SWD && !cancelled() && data_direction(drive, first);
    probex_pal_irq_unlock(irq);
    return ok;
}

SCAN_RAM bool swd_wire_phase(unsigned half, unsigned clocks, bool drive, uint32_t tx,
                             uint32_t *capture, uint32_t *prefix)
{
    if (!half || clocks == 0 || clocks > 64) return false;
    if (!swd_turn(drive, tx & 1U)) return false;

#if PROBEX_PA6_EZH
    /* Keep CLK high at the boundary. CPU1 must release SWDIO after Park
     * before the falling edge of turnaround, including on error recovery. */
    const unsigned flags = EZH_SWD | ((capture || prefix) ? EZH_CAPTURE : 0U);
    const unsigned tail = clocks > 32 ? clocks - 32 : 0;
    ezh_field_t f[] = {
        {clocks - tail, 0, tx, flags, 0},
        {tail, 0, drive && (flags & EZH_CAPTURE) ? pa6_parity32(tx) : tx,
         flags | ((drive && !(flags & EZH_CAPTURE)) ? EZH_PARITY : 0), 0},
    };
    if (!pa6_ezh_scan(f, 1U + !!tail, false)) return false;
    if (prefix && clocks >= 2) *prefix = f[0].rx & 3U;
    if (capture) {
        uint32_t rx = f[0].rx;
        if (tail) rx = tail == 32 ? f[1].rx : (rx >> tail) | (f[1].rx << (32 - tail));
        *capture = rx;
    }
    return active == SWD;
#else
    /* The common SWD packet engine sends 32 payload bits, parity and idle
     * in one phase. Raw sequences are split into chunks of at most 32. */
    uint32_t parity = drive && clocks > 32 ? pa6_parity32(tx) : 0;
    uint32_t rx = 0;
    for (unsigned i = 0; i < clocks; ++i) {
        if (active != SWD) return false;
        if (i == 32) tx = parity;
        uint32_t edge;
        unsigned pins = rise((tx & 1U) << PA6_DIO, half, capture || prefix, &edge);
        tx >>= 1;
        rx = (rx >> 1) | (((pins >> PA6_DIO) & 1U) << 31);
        if (prefix && i == 1) *prefix = rx >> 30;
        hold(edge, half);
    }
    if (capture) *capture = clocks < 32 ? rx >> (32 - clocks) : rx;
    return active == SWD && !probex_usb_protocol_reset_pending();
#endif
}

bool probex_swd_sequence(unsigned bits, bool drive, uint64_t tx, uint64_t *rx)
{
#if PROBEX_PA6_EZH_50
    if (half_period == EZH_BURST_HALF && bits > 32 && bits <= 64) {
        /* A raw sequence has no parity or turnaround between its halves. */
        if (active != SWD || !swd_turn(drive, tx & 1U)) return false;
        unsigned flags = EZH_SWD | (!drive && rx ? EZH_CAPTURE : 0);
        ezh_field_t f[] = {
            {32, 0, (uint32_t)tx, flags, 0},
            {bits - 32, 0, tx >> 32, flags, 0},
        };
        if (!pa6_ezh_scan(f, 2, false) || active != SWD) return false;
        if (!drive && rx) *rx = f[0].rx | ((uint64_t)f[1].rx << 32);
        return true;
    }
#endif
    return swd_wire_sequence(half_period, bits, drive, tx, rx);
}

/* The successful packet stays in SRAM from Start through Idle. The SWD
 * header and its parity are invariant for an entire DRW run. Only an
 * exceptional ACK needs the shared WAIT/FAULT/ORUN recovery path. */
static inline unsigned swd_header(unsigned request)
{
    unsigned nibble = request & 15U;
    return 0x81U | (nibble << 1) | (((0x6996U >> nibble) & 1U) << 5);
}

#if PROBEX_PA6_EZH
/* Consecutive same-direction DRWs have a known successor within this
 * window. Append its header to the last host-driven phase. CPU1 still
 * owns U4, the ACK decision, parity failure and retry limits. */
static SCAN_RAM bool ezh_packet(unsigned request, unsigned header, uint32_t *word,
                               uint8_t *ack, unsigned idle, bool header_sent, bool more)
{
    const unsigned half = half_period;
    const bool read = request & SWD_REQ_READ;
    for (unsigned attempt = 0; attempt < SWD_MAX_ATTEMPTS; ++attempt) {
        *ack = SWD_NO_ACK;
        if ((!header_sent || attempt) && !swd_wire_phase(half, 8, true, header, NULL, NULL))
            return false;
        if (!swd_turn(false, false)) return false;
        /* On read, only OK can advance into DATA. On write, leave the
         * return turnaround in the ACK field, before CPU1 changes U4. */
        ezh_field_t f[] = {
            {read ? 4U : 5U, 0, 0, EZH_SWD | EZH_CAPTURE | (read ? EZH_SWD_ACK : 0), 0},
            {32, 0, 0, EZH_SWD | EZH_CAPTURE, 0},
            {1, 0, 0, EZH_SWD | EZH_CAPTURE | EZH_PARITY, 0},
            {1, 0, 0, EZH_SWD, 0},
        };
        if (!pa6_ezh_scan(f, read ? 4 : 1, false)) return false;
        *ack = (f[0].rx >> 1) & 7U;
        if (*ack != SWD_ACK_OK) {
            if (!swd_wire_finish(half, request, word, *ack, idle)) return false;
            if (*ack == SWD_ACK_WAIT && !(request & SWD_REQ_ORUN) &&
                attempt + 1U < SWD_MAX_ATTEMPTS) continue;
            return true;
        }
        if (!read) {
            if (!more) return swd_wire_phase(half, 33U + idle, true, *word, NULL, NULL);
            if (!swd_turn(true, *word & 1U)) return false;
            ezh_field_t out[] = {
                {32, 0, *word, EZH_SWD, 0},
                {1 + idle, 0, *word, EZH_SWD | EZH_PARITY, 0},
                {8, 0, header, EZH_SWD, 0},
            };
            return pa6_ezh_scan(out, 3, false);
        }
        bool valid = f[2].rx == 0;
        unsigned next = valid && more ? header << idle : 0;
        unsigned clocks = valid ? idle + (more ? 8 : 0) : 8;
        if (!swd_wire_phase(half, clocks, true, next, NULL, NULL) || !valid) return false;
        *word = f[1].rx;
        return true;
    }
    return false;
}

static SCAN_RAM bool swd_packet(unsigned request, unsigned header, uint32_t *word,
                               uint8_t *ack, unsigned idle)
{
    return ezh_packet(request, header, word, ack, idle, false, false);
}
#else
static inline __attribute__((always_inline)) bool swd_out(unsigned half, uint32_t value, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        if (active != SWD) return false;
        uint32_t edge;
        rise((value & 1U) << PA6_DIO, half, false, &edge);
        value >>= 1;
        hold(edge, half);
    }
    return true;
}

static SCAN_RAM bool swd_packet(unsigned request, unsigned header, uint32_t *word,
                                 uint8_t *ack, unsigned idle)
{
    const unsigned half = half_period;
    const bool read = request & SWD_REQ_READ;
    const uint32_t tx = read ? 0 : *word;
    for (unsigned attempt = 0; attempt < SWD_MAX_ATTEMPTS; ++attempt) {
        *ack = SWD_NO_ACK;
        if (!swd_turn(true, true) || !swd_out(half, header, 8) || !swd_turn(false, false))
            return false;
        clock_bit(0, half, false);  /* host to target */
        unsigned status = 0;
        uint32_t edge;
        for (unsigned i = 0; i < 3; ++i) {
            status |= ((rise(0, half, true, &edge) >> PA6_DIO) & 1U) << i;
            hold(edge, half);
        }
        unsigned tx_parity = 0;
        if (!read) {
            rise(0, half, false, &edge);
            tx_parity = parity_high(tx, edge);
            hold(edge, half);
        }
        if (active != SWD) return false;
        *ack = status;
        if (status != SWD_ACK_OK) {
            if (!swd_wire_finish(half, request, word, status, idle)) return false;
            if (status == SWD_ACK_WAIT && !(request & SWD_REQ_ORUN) &&
                attempt + 1U < SWD_MAX_ATTEMPTS) continue;
            return true;
        }

        if (!read) {
            /* The parity bit is followed by zeros in the same shift. */
            return swd_turn(true, tx & 1U) && swd_out(half, tx, 32) &&
                   swd_out(half, tx_parity, 1U + idle) && active == SWD;
        }
        uint32_t value = 0;
        for (unsigned i = 0; i < 32; ++i) {
            if (active != SWD) return false;
            unsigned sample = rise(0, half, true, &edge);
            value |= ((sample >> PA6_DIO) & 1U) << i;
            hold(edge, half);
        }
        unsigned parity = (rise(0, half, true, &edge) >> PA6_DIO) & 1U;
        bool valid = parity == parity_high(value, edge);
        hold(edge, half);
        clock_bit(0, half, false);  /* target to host */
        if (!swd_turn(true, false) || !swd_out(half, 0, valid ? idle : 8U) ||
            !valid || active != SWD) return false;
        *word = value;
        return true;
    }
    return false;
}
#endif

bool probex_swd_exchange(uint8_t request, uint32_t *data, uint8_t *ack)
{
    uint32_t discard = 0;
    if (!ack || active != SWD) return false;
    bool ok = swd_packet(request, swd_header(request), data ? data : &discard, ack, 8);
    return clock_low() && ok && !probex_usb_protocol_reset_pending();
}

bool probex_swd_transfer(uint32_t hz, bool select, uint8_t request, uint32_t *data, uint8_t *ack)
{
    if (!ack) return false;
    *ack = SWD_NO_ACK;
    if (!probex_swd_start(hz)) return false;
    bool ok = (!select || swd_wire_select_sequence(half_period)) && probex_swd_exchange(request, data, ack);
    probex_swd_stop();
    return ok;
}

/* One idle clock per accepted request in an ordered program. Only WAIT
 * retries the current packet. Never replay an accepted prefix. */
enum {
    SELECT_W = 8, CTRL_R = 6, RDBUFF_R = 14, CSW_R = 3, TAR_W = 5, DRW_W = 13, DRW_R = 15,
    BD1_W = 5, BD0_R = 3
};

static inline __attribute__((always_inline)) bool swd_checked(unsigned request, uint32_t *value)
{
    uint8_t ack;
    return swd_packet(request, swd_header(request), value, &ack, 1) && ack == SWD_ACK_OK;
}

static inline bool swd_end(bool ok)
{
    return clock_low() && ok && active == SWD && !probex_usb_protocol_reset_pending();
}

static SCAN_RAM bool swd_drw(unsigned words, const uint8_t *write, uint8_t *read)
{
    const unsigned request = write ? DRW_W : DRW_R;
    const unsigned header = swd_header(request);
    for (unsigned i = 0; i < words; ++i) {
        uint32_t word = write ? probex_load_le32(write + 4U * i) : 0;
        uint8_t ack;
#if PROBEX_PA6_EZH
        if (!ezh_packet(request, header, &word, &ack, 1, i != 0, i + 1 < words) ||
            ack != SWD_ACK_OK) return false;
#else
        if (!swd_packet(request, header, &word, &ack, 1) || ack != SWD_ACK_OK) return false;
#endif
        if (!write) probex_store_le32(read + 4U * i, word);
    }
    return true;
}

bool probex_swd_mem_ap_burst(unsigned words, const uint8_t *write, uint8_t *read)
{
    if (!words) return true;
    if (active != SWD || (!write && !read)) return false;
    return swd_end(swd_drw(words, write, read));
}

bool probex_swd_mem_sequence_ready(void)
{
    return active == SWD && !probex_usb_protocol_reset_pending();
}

SCAN_RAM bool probex_swd_mem_sequence(uint8_t first, uint8_t last, uint32_t *a, uint32_t *b)
{
    if (!a || !b || active != SWD) return false;
    uint32_t ignored;
    if ((first & 3U) == 3U && last == CTRL_R)
        return swd_end(swd_checked(first, &ignored) && swd_checked(RDBUFF_R, a) && swd_checked(CTRL_R, b));
    return swd_end(swd_checked(first, a) && swd_checked(last, b));
}

static bool valid_window(uint32_t address, unsigned words)
{
    return active == SWD && !(address & 3U) && words && words <= (1024U - (address & 1023U)) / 4U;
}

/* The first AP response is stale. Collect the preceding word during each
 * subsequent DRW, and drain the final word exactly once through RDBUFF. */
static SCAN_RAM bool swd_read_window(uint32_t address, unsigned words, uint8_t *read)
{
    uint32_t value;
    if (!swd_checked(TAR_W, &address) || !swd_checked(DRW_R, &value) ||
        !swd_drw(words - 1U, NULL, read) || !swd_checked(RDBUFF_R, &value)) return false;
    probex_store_le32(read + 4U * (words - 1U), value);
    return true;
}

bool probex_swd_rtt_read_burst(uint32_t address, unsigned words, uint8_t *read)
{
    if (!read || !valid_window(address, words)) return false;
    return swd_end(swd_read_window(address, words, read));
}

bool probex_swd_write_window(uint32_t address, unsigned words, const uint8_t *write)
{
    if (!write || !valid_window(address, words)) return false;
    /* The caller drains the last write after all TAR windows. */
    return swd_end(swd_checked(TAR_W, &address) && swd_drw(words, write, NULL));
}

SCAN_RAM bool probex_swd_transaction(probex_swd_transaction_t op, uint32_t prefix, unsigned words,
                                     const uint8_t *src, probex_swd_result_t *result)
{
    static uint32_t staged[PROBEX_SWD_TRANSACTION_WORDS];
    if (!result || !words || words > PROBEX_SWD_TRANSACTION_WORDS || active != SWD) return false;
    uint32_t discard, status = 0;
    bool ok;
    switch (op) {
    case PROBEX_SWD_SELECT_CSW:
        if (src || words != 1) return false;
        ok = swd_checked(SELECT_W, &prefix) && swd_checked(CSW_R, &discard) && swd_checked(RDBUFF_R, staged);
        break;
    case PROBEX_SWD_REG_POLL:
        if (src || words != 1) return false;
        ok = swd_checked(BD1_W, &prefix) && swd_checked(BD0_R, &discard) &&
             swd_checked(RDBUFF_R, staged) && swd_checked(CTRL_R, &status);
        break;
    case PROBEX_SWD_MEMORY:
        if (!valid_window(prefix, words)) return false;
        ok = src ? swd_checked(TAR_W, &prefix) && swd_drw(words, src, NULL) && swd_checked(RDBUFF_R, &discard)
                 : swd_read_window(prefix, words, (uint8_t *)staged);
        ok = ok && swd_checked(CTRL_R, &status);
        break;
    default: return false;
    }
    if (!swd_end(ok)) return false;
    result->data = src ? NULL : staged;
    result->status = status;
    return true;
}

static SCAN_RAM bool jtag_ready(uint32_t hz)
{
    return (active == JTAG || active == ARM_JTAG) && hz == rate && !cancelled();
}

#if PROBEX_PA6_EZH
/* Raw packets supply 2 bits per clock, Sequence supplies a packed TDI
 * lane and a fixed TMS. Load exact byte counts even on the last field. */
static SCAN_RAM bool ezh_shift(const uint8_t *src, unsigned fill, uint8_t *tdo,
                                 size_t bits, uint32_t hz, bool raw)
{
    if (!bits || !jtag_ready(hz)) return false;
#if PROBEX_PA6_EZH_50
    while (hz == 50000000U && bits > 64U) {
        unsigned n = bits > EZH_STREAM_BITS ? EZH_STREAM_BITS : bits;
        if (!pa6_ezh_jtag_stream(src, fill, tdo, n, raw, n == bits) || !jtag_ready(hz))
            return false;
        bits -= n;
        if (!bits) return true;
        if (src) src += raw ? n / 4U : n / 8U;
        if (tdo) tdo += n / 8U;
    }
#endif
    unsigned limit = raw ? 16U : 32U;
    unsigned flags = (raw ? EZH_RAW : 0U) | (tdo ? EZH_CAPTURE : 0U);
    while (bits) {
        ezh_field_t f[EZH_FIELDS];
        unsigned count = 0;
        do {
            unsigned n = bits > limit ? limit : bits;
            unsigned tx = 0;
            if (src) {
                unsigned bytes = (n * (raw ? 2U : 1U) + 7U) / 8U;
                memcpy(&tx, src, bytes);
                src += bytes;
            } else if (fill & 1U) {
                tx = UINT32_MAX;
            }
            f[count++] = (ezh_field_t){n, tx, (fill & 2U) ? UINT32_MAX : 0U, flags, 0};
            bits -= n;
        } while (bits && count < EZH_FIELDS);
        if (!pa6_ezh_scan(f, count, !bits)) return false;
        if (tdo) {
            for (unsigned i = 0; i < count; i++) {
                unsigned bytes = (f[i].bits + 7U) / 8U;
                memcpy(tdo, &f[i].rx, bytes);
                tdo += bytes;
            }
        }
    }
    return jtag_ready(hz);
}
#endif

/* ProbeX packs TDI first, TMS second. A single left shift maps the
 * two-bit symbol directly onto P0_1 and P0_2. */
static SCAN_RAM bool shift(const uint8_t *cycles, unsigned fill, uint8_t *tdo, size_t bits, uint32_t hz)
{
#if PROBEX_PA6_EZH
    return ezh_shift(cycles, fill, tdo, bits, hz, cycles != NULL);
#else
    if (!bits || !jtag_ready(hz)) return false;
    uint32_t half = half_period;
    unsigned symbols = fill, samples = 0;
    for (size_t i = 0; i < bits; ++i) {
        if (active == OFF) return false;
        if (cycles && !(i & 3U)) symbols = *cycles++;
        uint32_t edge;
        unsigned pins = rise((symbols & 3U) << 1, half, tdo != NULL, &edge);
        if (cycles) symbols >>= 2;
        samples |= ((pins >> PA6_TDO) & 1U) << (i & 7U);
        if ((i & 7U) == 7U || i + 1 == bits) {
            if (tdo) *tdo++ = (uint8_t)samples;
            samples = 0;
        }
        hold(edge, half);
    }
    GPIO->B[0][PA6_CLK] = 0;
    return jtag_ready(hz);
#endif
}

bool probex_board_jtag_execute(const uint8_t *cycles, uint8_t *tdo, size_t bits, uint32_t half, uint32_t hz)
{
    (void)half;
    return cycles && shift(cycles, 0, tdo, bits, hz);
}

bool probex_board_jtag_repeat(bool tms, bool tdi, size_t count, uint32_t half, uint32_t hz)
{
    (void)half;
    return shift(NULL, (tms << 1) | tdi, NULL, count, hz);
}

bool probex_board_jtag_clock_sample(bool tms, bool tdi, uint32_t half, uint32_t hz, bool *tdo)
{
    (void)half;
    uint8_t bit;
    if (!shift(NULL, (tms << 1) | tdi, &bit, 1, hz)) return false;
    if (tdo) *tdo = bit != 0;
    return true;
}

/* A sequence record supplies one TMS level and already-packed TDI.
 * Write TDO bytes directly to the reply, including a zero-padded tail. */
SCAN_RAM bool probex_board_jtag_sequence(const uint8_t *tdi, uint8_t *tdo, size_t bits, bool tms, uint32_t hz)
{
#if PROBEX_PA6_EZH
    return ezh_shift(tdi, tms << 1, tdo, bits, hz, false);
#else
    if (!bits || !jtag_ready(hz)) return false;
    const unsigned half = half_period;
    const unsigned level = (unsigned)tms << PA6_DIO;
    while (bits) {
        unsigned n = bits > 8 ? 8 : bits;
        unsigned tx = tdi ? *tdi++ : 0, rx = 0;
        for (unsigned i = 0; i < n; ++i) {
            if (active == OFF) return false;
            uint32_t edge;
            unsigned pins = rise(level | ((tx & 1U) << PA6_TDI), half, tdo != NULL, &edge);
            tx >>= 1;
            rx |= ((pins >> PA6_TDO) & 1U) << i;
            hold(edge, half);
        }
        if (tdo) *tdo++ = (uint8_t)rx;
        bits -= n;
    }
    GPIO->B[0][PA6_CLK] = 0;
    return jtag_ready(hz);
#endif
}

#if !PROBEX_PA6_EZH
/* Shift a single field, LSB first. No 64-bit shifts inside the bit loop.
 * The final bit of the last field enters Exit1 on the same rising edge. */
static inline __attribute__((always_inline)) uint32_t jtag_field(unsigned half, uint32_t tx,
    unsigned bits, bool last, bool capture)
{
    uint32_t rx = 0;
    for (unsigned i = 0; i < bits; ++i) {
        if (active == OFF) break;
        unsigned levels = ((tx & 1U) << PA6_TDI) | ((last && i + 1 == bits) ? PA6_BIT(PA6_DIO) : 0U);
        uint32_t edge;
        unsigned pins = rise(levels, half, capture, &edge);
        tx >>= 1;
        rx |= ((pins >> PA6_TDO) & 1U) << i;
        hold(edge, half);
    }
    return rx;
}

static inline __attribute__((always_inline)) bool tap_finish(unsigned half, unsigned idle)
{
    /* Exit1 -> Update -> RTI. GPIO MASK blocks writes after emergency stop. */
    clock_bit(4, half, false);
    clock_bit(0, half, false);
    while (idle--) {
        if (active == OFF) return false;
        clock_bit(0, half, false);
    }
    GPIO->B[0][PA6_CLK] = 0;
    return jtag_ready(rate);
}
#endif

bool probex_arm_jtag_fast_ir_available(void) { return active == ARM_JTAG; }

SCAN_RAM bool probex_arm_jtag_fast_ir(unsigned ir)
{
    if (active != ARM_JTAG || !jtag_ready(rate) || (ir != 0xa && ir != 0xb)) return false;
    /* Match the generic leading idle, then Select-DR, Select-IR, Capture-IR,
     * Shift-IR. This geometry has a four-bit DP followed by five BYPASS bits. */
#if PROBEX_PA6_EZH
    ezh_field_t f = {16, (ir | 0x1f0U) << 5, 6U | (3U << 13), 0, 0};
    return pa6_ezh_scan(&f, 1, true) && jtag_ready(rate);
#else
    unsigned half = half_period;
    clock_bit(0, half, false);
    clock_bit(4, half, false);
    clock_bit(4, half, false);
    clock_bit(0, half, false);
    clock_bit(0, half, false);
    jtag_field(half, ir | 0x1f0U, 9, true, false);
    return tap_finish(half, 0);
#endif
}

enum capture { STATUS_ONLY, STATUS_DATA, FULL_DR };

enum { DR_BATCH = 8 };

#if PROBEX_PA6_EZH
_Static_assert(5 * DR_BATCH <= EZH_FIELDS, "DMI job exceeds descriptor array");

/* The ACK field is at index 1. On a non-final frame mark the idle
 * field for the engine to check that ACK before issuing another frame. */
static inline unsigned build_dr(ezh_field_t *f, unsigned width, uint64_t request,
                                unsigned idle, enum capture capture, bool guard)
{
    unsigned prefix = width == 41 ? 2U : 3U;
    unsigned suffix = width - prefix - 32U;
    unsigned check = width == 41 ? EZH_DMI_END : suffix ? EZH_DP_BYPASS_END : EZH_DP_END;
    f[0] = (ezh_field_t){3, 0, 1, 0, 0};
    f[1] = (ezh_field_t){prefix, request, 0, EZH_CAPTURE, 0};
    f[2] = (ezh_field_t){32, request >> prefix, suffix ? 0U : (1U << 31),
                         capture != STATUS_ONLY ? EZH_CAPTURE : 0, 0};
    unsigned n = 3;
    if (suffix)
        f[n++] = (ezh_field_t){suffix, request >> (prefix + 32U), 1U << (suffix - 1U),
                               capture == FULL_DR ? EZH_CAPTURE : 0, 0};
    f[n++] = (ezh_field_t){2U + idle, 0, 1, guard ? check : 0, 0};
    return n;
}
#endif

/* RTI -> Shift-DR. Arm uses ACK[3], DATA[32], optional BYPASS.
 * DMI uses OP[2], DATA[32], ADDRESS[7]. Status-only transfers still drive
 * every TDI bit but never read GPIO for the unused payload or suffix. */
static SCAN_RAM bool scan_dr(unsigned width, uint64_t request, unsigned idle,
                             enum capture capture, uint64_t *response)
{
    if (!jtag_ready(rate)) return false;
    const unsigned prefix = width == 41 ? 2U : 3U;
    const unsigned suffix = width - prefix - 32U;
#if PROBEX_PA6_EZH
    /* One submission from RTI through Update-DR, with TMS rising on
     * the last bit of the data or BYPASS/address field. */
    unsigned extra = idle > 30 ? idle - 30 : 0;
    ezh_field_t f[5];
    unsigned n = build_dr(f, width, request, idle - extra, capture, false);
    if (!pa6_ezh_scan(f, n, !extra) || (extra && !shift(NULL, 0, NULL, extra, rate)) ||
        !jtag_ready(rate)) return false;
    unsigned status = f[1].rx, word = f[2].rx, tail = suffix ? f[3].rx : 0;
#else
    const unsigned half = half_period;
    clock_bit(4, half, false);
    clock_bit(0, half, false);
    clock_bit(0, half, false);
    unsigned status = jtag_field(half, request, prefix, false, true);
    uint32_t word = jtag_field(half, request >> prefix, 32, !suffix, capture != STATUS_ONLY);
    unsigned tail = jtag_field(half, request >> (prefix + 32U), suffix, true, capture == FULL_DR);
    if (!tap_finish(half, idle)) return false;
#endif
    *response = status | ((uint64_t)word << prefix) | ((uint64_t)tail << (prefix + 32U));
    return true;
}

/* In-place requests and responses. Return only the acknowledged prefix.
 * Incomplete transport has a distinct code from any successful response.
 * The first failed scan is fully shifted, subsequent scans stay unissued. */
static SCAN_RAM unsigned scan_frames(unsigned width, uint64_t *frames, unsigned count,
                                      unsigned capture_mask, bool full, unsigned idle, uint8_t *ack)
{
    const bool dmi = width == 41;
    const bool dp_v1 = !dmi && arm_jtag_uses_protocol_v1();
    const unsigned success = dmi ? 0U : dp_v1 ? 4U : 2U;
    const unsigned failure = dmi ? 4U : 0U;
    *ack = failure;
    if (!count || count > DR_BATCH || active != (dmi ? JTAG : ARM_JTAG) || !jtag_ready(rate))
        return 0;
#if PROBEX_PA6_EZH
    if (idle <= 30 && count > 1) {
        ezh_field_t f[5 * DR_BATCH];
        unsigned n = 0;
        for (unsigned i = 0; i < count; ++i) {
            enum capture mode = !(capture_mask & (1U << i)) ? STATUS_ONLY : full ? FULL_DR : STATUS_DATA;
            n += build_dr(f + n, width, frames[i], idle, mode, i + 1 < count);
            if (dp_v1 && i + 1 < count) f[n - 1].flags |= EZH_DP_V1;
        }
        if (!pa6_ezh_scan(f, n, true) || !jtag_ready(rate)) return 0;
        const unsigned stride = width == 35 ? 4 : 5;
        for (unsigned i = 0; i < count; ++i) {
            const ezh_field_t *frame = f + i * stride;
            *ack = frame[1].rx;
            if (*ack != success) return i;
            frames[i] = *ack | ((uint64_t)frame[2].rx << (dmi ? 2 : 3));
            if (full && dmi) frames[i] |= (uint64_t)frame[3].rx << 34;
        }
        return count;
    }
#endif
    for (unsigned i = 0; i < count; ++i) {
        enum capture mode = !(capture_mask & (1U << i)) ? STATUS_ONLY : full ? FULL_DR : STATUS_DATA;
        if (!scan_dr(width, frames[i], idle, mode, &frames[i])) {
            *ack = failure;
            return i;
        }
        *ack = frames[i] & (dmi ? 3U : 7U);
        if (*ack != success) return i;
    }
    return count;
}

static inline uint64_t dmi_frame(unsigned address, unsigned op, uint32_t data)
{
    return (uint64_t)address << 34 | (uint64_t)data << 2 | op;
}

bool probex_board_jtag_scan_dr_41_idle(const uint8_t tdi[6], uint8_t tdo[6], uint32_t idle,
                                      uint32_t half, uint32_t hz)
{
    (void)half;
    if (!tdi || !tdo || active != JTAG || hz != rate) return false;
    uint64_t req = 0, rx;
    memcpy(&req, tdi, 6);
    if (!scan_dr(41, req, idle, FULL_DR, &rx)) return false;
    memcpy(tdo, &rx, 6);
    return true;
}

static SCAN_RAM uint64_t scan_dmi_data(uint32_t low, uint32_t high, uint32_t idle)
{
    uint64_t rx;
    if (active != JTAG || !scan_dr(41, (uint64_t)high << 32 | low, idle, STATUS_DATA, &rx)) return 0;
    return jtag_dmi_pack_data(rx);
}

static SCAN_RAM uint32_t scan_dmi_status(uint32_t low, uint32_t high, uint32_t idle)
{
    uint64_t rx;
    if (active != JTAG || !scan_dr(41, (uint64_t)high << 32 | low, idle, STATUS_ONLY, &rx)) return 0;
    return 4U | (unsigned)rx;
}

static bool dmi_status_bytes(const uint8_t tdi[6], uint8_t *status, uint32_t idle)
{
    if (!tdi || !status) return false;
    uint32_t result = scan_dmi_status(probex_load_le32(tdi), probex_load_le16(tdi + 4), idle);
    *status = result & 3U;
    return result != 0;
}

SCAN_RAM uint32_t probex_wire_jtag_dmi_status_word(const uint8_t *data, uint32_t high, uint32_t idle)
{
    uint32_t value = probex_load_le32(data);
    return scan_dmi_status((value << 2) | 2U, high | (value >> 30), idle);
}

/* DTM owns priming and draining. Return the accepted prefix even on a
 * failed scan, so no caller needs to replay an ambiguous write. */
SCAN_RAM uint64_t probex_wire_jtag_sba_burst(const uint8_t *write, uint8_t *read, size_t count,
    uint32_t high, uint32_t idle, const debug_transport_dmi_stream_t *stream,
    const _Atomic uint32_t *generation, uint32_t epoch)
{
    if (!stream || (!write && !read)) return 4ULL << 32;
    for (size_t i = 0; i < count;) {
        /* A caller-owned generation can change without an IRQ. Keep its
         * per-frame guard. USB reset always interrupts the engine itself. */
        if (!debug_transport_dmi_stream_bound_guard_fast_inline(stream) ||
            (generation && atomic_load_explicit(generation, memory_order_acquire) != epoch))
            return (4ULL << 32) | i;
        unsigned n = generation ? 1U : (count - i > DR_BATCH ? DR_BATCH : count - i);
        uint64_t frames[DR_BATCH];
        for (unsigned j = 0; j < n; ++j) {
            uint64_t op = write ? ((uint64_t)probex_load_le32(write + 4U * (i + j)) << 2) | 2U : 1U;
            frames[j] = ((uint64_t)high << 32) | op;
        }
        uint8_t ack;
        unsigned ok = scan_frames(41, frames, n, write ? 0 : UINT32_MAX, false, idle, &ack);
        if (!write)
            for (unsigned j = 0; j < ok; ++j)
                probex_store_le32(read + 4U * (i + j), frames[j] >> 2);
        i += ok;
        if (ok != n) return ((uint64_t)ack << 32) | i;
        if ((i & 63U) == 0) probex_watchdog_progress();
    }
    return count;
}

/* A priming response does not belong to this job. A failed prime or
 * interrupted scan invalidates the stream. After issue, return the first
 * failing request's status and never expose an unexecuted response. */
static SCAN_RAM bool dmi_job(const debug_transport_dmi_stream_t *stream,
    const uint32_t *low, const uint32_t *high, unsigned count, uint32_t idle, uint64_t *responses)
{
    if (!count || count > 4 || !debug_transport_dmi_stream_bound_guard_fast_inline(stream))
        return false;
    uint64_t frames[DR_BATCH];
    for (unsigned i = 0; i < count; ++i)
        frames[i] = (uint64_t)high[i] << 32 | low[i];
    frames[count] = 0; /* NOP drains the last request */
    uint8_t ack;
    unsigned ok = scan_frames(41, frames, count + 1, ~1U, true, idle, &ack);
    if (!ok || ack > 3U) return false;
    for (unsigned i = 1; i < ok; ++i) responses[i - 1] = frames[i];
    if (ack) responses[ok - 1] = ack;
    return true;
}

/* DATA0 or DATA3 triggers autoexec. The first ABSTRACTCS request
 * captures the last DATA word. A NOP obtains its status without issuing
 * another trigger. Only a checked group may reach the caller's buffer. */
SCAN_RAM bool probex_board_jtag_progbuf_batch(const uint8_t *write, uint8_t *read, unsigned count,
    unsigned group_words, unsigned idle, unsigned limit, unsigned *completed, uint8_t *dmi_status,
    uint32_t *abstractcs, unsigned *polls)
{
    if (!!write == !!read || !count || (group_words != 1 && group_words != 4) ||
        count % group_words || !limit || !completed || !dmi_status || !abstractcs || !polls)
        return false;
    *completed = *abstractcs = *polls = *dmi_status = 0;
    uint64_t frames[DR_BATCH];
    const unsigned n = group_words + 2;
    const unsigned capture = read ? ~1U : 1U << (n - 1);
    while (*completed < count) {
        for (unsigned i = 0; i < group_words; ++i) {
            uint32_t data = write ? probex_load_le32(write + 4U * (*completed + i)) : 0;
            frames[i] = dmi_frame(4U + i, write ? 2 : 1, data);
        }
        frames[group_words] = dmi_frame(0x16, 1, 0);
        frames[group_words + 1] = 0;
        if (scan_frames(41, frames, n, capture, false, idle, dmi_status) != n)
            return *dmi_status <= 3U;
        ++*polls;
        *abstractcs = frames[n - 1] >> 2;
        for (unsigned remaining = limit; *abstractcs & (1U << 12); --remaining) {
            if (remaining == 1) return true;
            probex_watchdog_progress();
            uint64_t poll[] = {dmi_frame(0x16, 1, 0), 0};
            if (scan_frames(41, poll, 2, 2U, false, idle, dmi_status) != 2)
                return *dmi_status <= 3U;
            ++*polls;
            *abstractcs = poll[1] >> 2;
        }
        if (*abstractcs & (7U << 8)) return true;
        if (read)
            for (unsigned i = 0; i < group_words; ++i)
                probex_store_le32(read + 4U * (*completed + i), frames[i + 1] >> 2);
        *completed += group_words;
        if (!(*completed & 63U)) probex_watchdog_progress();
    }
    return true;
}

bool probex_board_jtag_bind_dmi_stream_backend(uint32_t hz, jtag_dmi_stream_backend_t *backend)
{
    if (!backend || active != JTAG || !jtag_ready(hz)) return false;
    *backend = (jtag_dmi_stream_backend_t){
        .scan_data = jtag_gpio_scan_dr_41_idle,
        .scan_status = dmi_status_bytes,
        .scan_data_packed = scan_dmi_data,
        .scan_status_packed = scan_dmi_status,
        .scan_status_packed_word = probex_wire_jtag_dmi_status_word,
        .burst = probex_wire_jtag_sba_burst,
        .small_job = dmi_job,
        .periodic_batch = probex_wire_jtag_periodic_batch,
    };
    return true;
}

bool probex_arm_jtag_scan(uint64_t request, bool bypass, bool capture, uint64_t *response)
{
    return response && active == ARM_JTAG &&
           scan_dr(35 + bypass, request, 0, capture ? STATUS_DATA : STATUS_ONLY, response);
}

SCAN_RAM unsigned probex_wire_arm_jtag_mem_batch(bool bypass, unsigned words, const uint8_t *write,
                                                uint8_t *read, unsigned idle, uint8_t *ack)
{
    if (!ack) return 0;
    *ack = 0;
    for (unsigned i = 0; i < words;) {
        uint64_t frames[DR_BATCH];
        unsigned n = words - i > DR_BATCH ? DR_BATCH : words - i;
        for (unsigned j = 0; j < n; ++j)
            frames[j] = write ? ((uint64_t)probex_load_le32(write + 4U * (i + j)) << 3) | 6U : 7U;
        /* Only the first response of the whole run belongs to TAR. */
        unsigned capture = !write && read ? (UINT32_MAX << (i == 0)) : 0;
        unsigned ok = scan_frames(35 + bypass, frames, n, capture, false, idle, ack);
        if (capture)
            for (unsigned j = (i == 0); j < ok; ++j)
                probex_store_le32(read + 4U * (i + j - 1U), frames[j] >> 3);
        i += ok;
        if (ok != n) return i;
    }
    return words;
}

/* Preserve the fixed-address API's completion timestamps. After the
 * initial trigger each READ + next trigger captures one complete word.
 * Only READ remains at the end, no extra bus access beyond count. */
static SCAN_RAM uint32_t sample_fixed(const debug_transport_dmi_stream_t *stream, uint32_t address,
    uint8_t width, uint8_t *records, uint32_t stride, uint16_t count, unsigned idle)
{
    const uint64_t trigger = dmi_frame(0x39, 2, address);
    uint64_t prime = trigger;
    uint8_t ack;
    if (!debug_transport_dmi_stream_bound_guard_fast_inline(stream)) return 1U << 16;
    if (!scan_frames(41, &prime, 1, 0, false, idle, &ack))
        return ack > 3 ? 1U << 16 : (uint32_t)ack << 18;
    for (unsigned i = 0; i < count; ++i, records += stride) {
        if (!debug_transport_dmi_stream_bound_guard_fast_inline(stream))
            return (1U << 16) | i;
        uint64_t pair[] = {dmi_frame(0x3c, 1, 0), trigger};
        unsigned n = i + 1U == count ? 1 : 2;
        unsigned ok = scan_frames(41, pair, n, 2, false, idle, &ack);
        if (ok != n) {
            if (ack > 3) return (1U << 16) | i;
            return ((uint32_t)ack << 18) | (ok ? i + 1U : (1U << 17) | i);
        }
        if (n == 2) {
            probex_store_le64(records, probex_pal_cycles_now());
            debug_dmi_sample_store(records + 8, width, pair[1] >> 2);
        }
        if ((i & 63U) == 63U) probex_watchdog_progress();
    }
    return count;
}

/* One common access width per plan. Never combine frames across a
 * timestamp. Each address returns the preceding SBDATA0, including at
 * record boundaries. Leave the final response for the DTM drain. */
SCAN_RAM uint32_t probex_wire_jtag_periodic_batch(const debug_transport_dmi_stream_t *stream,
    const debug_dmi_sample_region_t *regions, uint8_t region_count, uint16_t words, uint8_t width,
    uint8_t *records, uint32_t stride, uint16_t count, uint32_t idle, uint32_t period, bool *late)
{
    if (!stream || !regions || !records || !count || !words ||
        (width != 1 && width != 2 && width != 4) || stride < 8U + words * width ||
        (uint32_t)count * words > UINT16_MAX) return UINT32_MAX;
    unsigned total = 0;
    for (unsigned r = 0; r < region_count; ++r) {
        if (!regions[r].words || (regions[r].address & (width - 1U)) ||
            regions[r].address > UINT32_MAX - (regions[r].words * width - 1U))
            return UINT32_MAX;
        total += regions[r].words;
    }
    if (total != words) return UINT32_MAX;
    if (stream->pacing && stream->pacing->stamp_on_completion) {
        if (period || words != 1) return UINT32_MAX;
        return sample_fixed(stream, regions[0].address, width, records, stride, count, idle);
    }
    uint64_t due = 0;
    debug_dmi_pacing_t local = {.next_due = &due, .sample_count = &count, .late = late, .period = period};
    const debug_dmi_pacing_t *pacing = period ? (stream->pacing ? stream->pacing : &local) : NULL;
    /* Rewinding saves words-1 scans per set, but mode changes and
     * readbacks cost seven plus at most three upper-address writes. */
    if (region_count == 1 && width == 4 && (words - 1U) * count > 10U && pacing != &local) {
        uint32_t result = debug_dmi_sample_contiguous(stream, regions[0].address, words, records,
                                                      stride, count, idle, NULL);
        if (result != UINT32_MAX) return result;
    }
    unsigned done = 0;
    uint8_t *previous = NULL;
    for (unsigned i = 0; i < count; ++i, records += stride) {
        int start = debug_dmi_sample_start(pacing, i, records);
        if (start < 0) return (1U << 16) | done;
        if (!start) break;
        uint8_t *out = records + 8;
        unsigned r = 0, offset = 0;
        for (unsigned left = words; left;) {
            unsigned n = left > DR_BATCH / 2 ? DR_BATCH / 2 : left;
            uint64_t frames[DR_BATCH];
            for (unsigned j = 0; j < n; ++j) {
                uint32_t address = regions[r].address + offset * width;
                frames[2 * j] = dmi_frame(0x39, 2, address);
                frames[2 * j + 1] = dmi_frame(0x3c, 1, 0);
                if (++offset == regions[r].words) {
                    ++r;
                    offset = 0;
                }
            }
            if (!debug_transport_dmi_stream_bound_guard_fast_inline(stream))
                return (1U << 16) | done;
            uint8_t ack;
            unsigned ok = scan_frames(41, frames, 2 * n, previous ? 0x55U : 0x54U, false, idle, &ack);
            for (unsigned j = 0; j < ok / 2; ++j) {
                if (previous) debug_dmi_sample_store(previous, width, frames[2 * j] >> 2);
                previous = out;
                out += width;
                if ((++done & 63U) == 0) probex_watchdog_progress();
            }
            if (ok != 2 * n) {
                if (ack > 3) return (1U << 16) | done;
                return ((ok & 1U) << 17) | ((unsigned)ack << 18) | done;
            }
            left -= n;
        }
    }
    return done;
}
