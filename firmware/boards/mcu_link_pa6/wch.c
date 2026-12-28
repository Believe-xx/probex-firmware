// SPDX-License-Identifier: BSD-3-Clause
/* PA6 J6. U4 DIR lives on P0_28, outside the EZH byte. Both builds run
 * the WCH wire loops on CPU1 from SRAM with the pads in GPIO mode. */
#include "board_hal.h"
#include "board_pins.h"
#include "fsl_iocon.h"
#include "probex_layout.h"
#include "probex_pal.h"
#include "probex_usb.h"
#include "probex_watchdog.h"
#include "wch_rvswd.h"
#include "wch_sdi.h"

#define WCH_RAM __attribute__((section(".ramfunc.pa6"), noinline))
#define INLINE static inline __attribute__((always_inline))
#define CLK PA6_BIT(PA6_CLK)
#define IO  PA6_BIT(PA6_DIO)
#define TX  PA6_BIT(PA6_DIO_TX)
enum mode { NONE, SDI, RVSWD };
static volatile enum mode owner;
static unsigned tick, sdi_reset_ticks;
#if PROBEX_PA6_EZH_BURST || PROBEX_PA6_FAST_GPIO
static unsigned turn_ticks;
#else
#define turn_ticks 10U
#endif
static bool narrow;
static probex_usb_reset_guard_t guard;

INLINE bool live(enum mode mode)
{
    return owner == mode && !*guard.requested && !*guard.rx_overflow;
}

INLINE uint32_t now(void) { return probex_pal_cycles32_now(); }
INLINE void wait_until(uint32_t end)
{
    while ((int32_t)(now() - end) < 0) {}
}

INLINE unsigned sample(void) { return (GPIO->PIN[0] >> PA6_DIO) & 1U; }

static void bias(unsigned pull)
{
    volatile uint32_t *pad = &IOCON->PIO[0][PA6_DIO];
    *pad = (*pad & ~IOCON_PIO_MODE_MASK) | pull;
}

/* The common emergency path already masked MPIN, made P0_2 an input and
 * cleared TX. Do not leave the keeper selected for SWD or JTAG. */
void pa6_wch_forget(void)
{
    if (owner != NONE) bias(IOCON_MODE_PULLUP);
    owner = NONE;
}

static probex_status_t acquire(enum mode mode, uint32_t hz)
{
    if (!probex_board_debug_gpio_available()) return PROBER_STATUS_UNAVAILABLE;
    if (probex_swo_held()) return PROBER_STATUS_RESOURCE_CONFLICT;
    if (!(mode == SDI ? wch_sdi_clock_supported(hz) : wch_rvswd_clock_supported(hz)))
        return PROBER_STATUS_INVALID_ARGUMENT;
    uint32_t irq = probex_pal_irq_lock();
    if (probex_usb_protocol_reset_pending()) {
        probex_pal_irq_unlock(irq);
        return PROBER_STATUS_CANCELLED;
    }
    probex_board_debug_pins_release();
    guard = probex_usb_bind_reset_guard();
    owner = mode;
#if PROBEX_PA6_EZH_BURST || PROBEX_PA6_FAST_GPIO
    turn_ticks = probex_pal_cycles_hz() / 10000000U;
#endif
    /* SDI uses 2T units. Round up 37.5 ticks at 150 MHz / 8 MHz. */
    uint32_t clock = probex_pal_cycles_hz();
    tick = mode == SDI ? (2U * clock + hz - 1U) / hz : clock / (2U * hz);
    if (mode == SDI) sdi_reset_ticks = (uint64_t)clock * 512U / hz;
    /* Hold the last A-side level between DIRCLR and U4 release. A pull-up
     * can shorten an SDI low pulse or look like RVSWD STOP while CLK is
     * still high. R12 is on the B side only. */
    bias(IOCON_MODE_REPEATER);
    if (mode == SDI) {
        GPIO->CLR[0] = IO;
    } else {
        GPIO->MASK[0] = ~(CLK | IO);
        GPIO->SET[0] = CLK | IO;
    }
    probex_pal_irq_unlock(irq);
    return PROBER_STATUS_OK;
}

/* Only this small section can enable a driver. A mailbox interrupt may
 * mask subsequent MPIN writes at any point outside this section. */
INLINE probex_status_t take_io(enum mode mode, bool high, uint32_t *edge)
{
    uint32_t irq = probex_pal_irq_lock();
    probex_status_t result = PROBER_STATUS_CANCELLED;
    if (live(mode)) {
        /* Enabling U4 repeats the last A-side level until DIRSET. Only
         * take over an idle high bus, even after waiting between slots. */
        if (mode == SDI && !sample()) {
            probex_pal_irq_unlock(irq);
            return PROBER_STATUS_IO_FAULT;
        }
        /* SDI preloads the low latch once in acquire(). */
        if (mode != SDI) GPIO->B[0][PA6_DIO] = high;
        GPIO->SET[0] = TX;
        __DSB();
        wait_until(now() + turn_ticks);
        if (GPIO->PIN[0] & TX) {
            /* Anchor an SDI slot at the GPIO enable, before restoring
             * PRIMASK. Include the return path in the pulse budget. */
            if (edge) *edge = now();
            GPIO->DIRSET[0] = IO;
            result = PROBER_STATUS_OK;
        } else {
            probex_board_debug_pins_release();
            result = PROBER_STATUS_IO_FAULT;
        }
    }
    probex_pal_irq_unlock(irq);
    return result;
}

INLINE void release_io(void)
{
    GPIO->DIRCLR[0] = IO;
    GPIO->CLR[0] = TX;
}

probex_status_t probex_wch_sdi_start(uint32_t hz) { return acquire(SDI, hz); }
void probex_wch_sdi_stop(void) { if (owner == SDI) probex_board_debug_pins_release(); }

/* A read zero stretches the initiator's low pulse. Never start another
 * pulse until the target has let go. No push-pull high assist on U4. */
INLINE probex_status_t wait_high(uint32_t end)
{
    while (!sample()) {
        if (!live(SDI)) return PROBER_STATUS_CANCELLED;
        if ((int32_t)(now() - end) >= 0) return PROBER_STATUS_TIMEOUT;
    }
    /* The next take_io() checks live under the IRQ lock. The final
     * slot checks it after STOP before publishing any read data. */
    return PROBER_STATUS_OK;
}

WCH_RAM probex_status_t probex_wch_sdi_reset(void)
{
    if (owner != SDI) return PROBER_STATUS_NOT_CONFIGURED;
    const unsigned t2 = tick;
    wait_until(now() + 2U * t2);
    if (!sample()) return PROBER_STATUS_IO_FAULT;
    probex_status_t status = take_io(SDI, false, NULL);
    if (status != PROBER_STATUS_OK) return status;
    uint32_t start = now();
    /* Keep the full 512T pulse exact even with a fractional 2T. */
    while (now() - start < sdi_reset_ticks) {
        if (!live(SDI)) {
            release_io();
            return PROBER_STATUS_CANCELLED;
        }
    }
    release_io();
    /* At 8 MHz the GPIO handoff consumes much of the read-one rise
     * budget. Check at ~1T after release instead of the usual ~3T. */
    const uint32_t released = now();
    wait_until(released + (t2 <= 38U ? (t2 + 1U) / 2U : (3U * t2 + 1U) / 2U));
    const bool risen = sample();
    wait_until(released + 18U * t2);
    if (!live(SDI)) return PROBER_STATUS_CANCELLED;
    return risen && sample() ? PROBER_STATUS_OK : PROBER_STATUS_TIMEOUT;
}

static WCH_RAM probex_status_t sdi_frame(uint8_t address, uint32_t value, uint32_t *read, bool bypass)
{
    if (owner != SDI) return PROBER_STATUS_NOT_CONFIGURED;
    if (address >= 128U) return PROBER_STATUS_INVALID_ARGUMENT;
    const unsigned t2 = tick;
    const unsigned short_low = 9U * t2 / 16U;
    const unsigned long_low = (7U * t2 + 1U) / 2U;
    /* V003 can release a zero about 800 ns after the falling edge.
     * At 8 MHz sample at 4T plus the GPIO read latency. */
    const unsigned sense = t2 <= 38U ? 2U * t2 : 5U * t2 / 2U;
    const unsigned prefix = bypass ? 1U : WCH_SDI_HEADER_SLOTS;
    /* Normal header is 1, A6..A0, W. Bypass starts with one long low.
     * On reads all 32 request pulses are short, regardless of reply. */
    uint32_t header = bypass ? 0 : (0x100U | ((unsigned)address << 1) | !read) << 23;
    uint32_t data = read ? UINT32_MAX : value;
    uint32_t rx = 0;
    if (!sample()) return PROBER_STATUS_IO_FAULT;
    uint32_t next = now();
    for (unsigned i = 0; i < prefix + 32U; ++i) {
        const bool receiving = read && i >= prefix;
        const bool one = (i < prefix ? header : data) >> 31;
        if (i < prefix) header <<= 1;
        else data <<= 1;
        const unsigned width = one ? short_low : long_low;
        uint32_t edge;
        wait_until(next);
        probex_status_t status = take_io(SDI, false, &edge);
        if (status != PROBER_STATUS_OK) return status;
        wait_until(edge + width);
        release_io();
        unsigned high = 0;
        if (receiving) {
            wait_until(edge + sense);
            high = sample();
            rx = (rx << 1) | high;
        }
        /* On release the A-side keeper holds low until U4 reports high.
         * A sampled one already establishes that the line has risen. */
        if (!high) {
            status = wait_high(edge + 32U * t2);
            if (status != PROBER_STATUS_OK) return status;
        }
        /* Prepare the next bit during the high interval. Reserve the
         * last 2T of a nominal 12T slot for the protected U4 handoff. */
        next = edge + 5U * t2;
        const uint32_t recovery = now() + t2;
        if ((int32_t)(recovery - next) > 0) next = recovery;
    }
    wait_until(now() + 10U * t2);
    if (!live(SDI)) return PROBER_STATUS_CANCELLED;
    if (read) *read = rx;
    return PROBER_STATUS_OK;
}

probex_status_t probex_wch_sdi_frame(uint8_t address, uint32_t data, uint32_t *read, uint32_t *cs)
{
    probex_status_t status = sdi_frame(address, data, read, false);
    if (status != PROBER_STATUS_OK || !cs) return status;
    return sdi_frame(WCH_RVSWD_DMI_ABSTRACTCS, 0, cs, false);
}

probex_status_t probex_wch_sdi_bypass_read(uint32_t *read)
{
    return read ? sdi_frame(0, 0, read, true) : PROBER_STATUS_INVALID_ARGUMENT;
}

probex_status_t probex_wch_sdi_bypass_write(uint32_t data) { return sdi_frame(0, data, NULL, true); }

probex_status_t probex_wch_sdi_data0_batch(uint32_t *read, const uint8_t *write, size_t words, uint32_t *cs)
{
    if (words && (!!read == !!write || words > WCH_SDI_BATCH_WORDS)) return PROBER_STATUS_INVALID_ARGUMENT;
    const bool repeat = write ? wch_sdi_can_bypass_write() : wch_sdi_can_bypass_read();
    for (size_t i = 0; i < words; ++i) {
        const uint32_t data = write ? probex_load_le32(write + i * 4U) : 0;
        probex_status_t status = sdi_frame(4, data, read ? read + i : NULL, i && repeat);
        if (status != PROBER_STATUS_OK) return status;
    }
    return cs ? sdi_frame(WCH_RVSWD_DMI_ABSTRACTCS, 0, cs, false) : PROBER_STATUS_OK;
}

probex_status_t probex_wch_rvswd_start(uint32_t hz, bool narrow_reply)
{
    probex_status_t status = acquire(RVSWD, hz);
    if (status != PROBER_STATUS_OK) return status;
    narrow = narrow_reply;
    status = take_io(RVSWD, true, NULL);
    if (status != PROBER_STATUS_OK) {
        probex_wch_rvswd_stop();
        return status;
    }
    uint32_t irq = probex_pal_irq_lock();
    if (live(RVSWD)) GPIO->DIRSET[0] = CLK;
    else status = PROBER_STATUS_CANCELLED;
    probex_pal_irq_unlock(irq);
    if (status != PROBER_STATUS_OK) probex_wch_rvswd_stop();
    return status;
}

void probex_wch_rvswd_stop(void) { if (owner == RVSWD) probex_board_debug_pins_release(); }

INLINE unsigned parity(unsigned x)
{
    x ^= x >> 16;
    x ^= x >> 8;
    x ^= x >> 4;
    x ^= x >> 2;
    return (x ^ (x >> 1)) & 1U;
}

/* The shared PIO API supplies packed MSB-first words. Use MPIN for all
 * clock/data edges, even for START and STOP, so reset masks them too. */
WCH_RAM probex_status_t probex_wch_rvswd_pio_short(uint8_t header, uint32_t data, bool early,
                                                   wch_rvswd_capture_t *capture)
{
    if (!capture) return PROBER_STATUS_INVALID_ARGUMENT;
    if (owner != RVSWD) return PROBER_STATUS_NOT_CONFIGURED;
    const unsigned half = tick;
    const bool write = header & 1U;
    const unsigned release = write ? 47U : early ? 13U : 14U;
    /* Some short-frame targets change SWIO up to 300 ns into high.
     * At 1 MHz leave 380 ns before sampling a normal reply. */
    const unsigned sample_delay = narrow ? half / 8U : half - half / 4U;
    const unsigned prefix = ((unsigned)header << 1U) | parity(header);
    const unsigned check = parity(data);
    uint32_t rx = 0;
    unsigned tail = 0;
    if (!live(RVSWD)) return PROBER_STATUS_CANCELLED;
    wait_until(now() + 2U * half);
    GPIO->MPIN[0] = CLK; /* START */
    wait_until(now() + 4U * half);
    for (unsigned i = 0; i <= WCH_RVSWD_SHORT_FRAME_SLOTS; ++i) {
        if (!live(RVSWD)) return PROBER_STATUS_CANCELLED;
        const bool input = (i >= 9U && i < 12U) || (i >= release && i < 50U);
        unsigned bit = 0;
        if (i < 9U) bit = (prefix >> (8U - i)) & 1U;
        else if (i == 13U || i == 50U || i == 51U) bit = 1;
        else if (i >= 14U && i < 46U) bit = (data >> (45U - i)) & 1U;
        else if (i == 46U) bit = check;
        const unsigned level = !input && bit ? IO : 0;
        if (i == 9U || i == release) {
            /* Release U4 and lower SWCLK in one store. A SWIO rise
             * before CLK falls would look like STOP to the target. */
            GPIO->DIRCLR[0] = IO;
            GPIO->CLR[0] = TX | CLK;
            wait_until(now() + turn_ticks);
            if (!live(RVSWD)) return PROBER_STATUS_CANCELLED;
            if (GPIO->PIN[0] & TX) {
                probex_board_debug_pins_release();
                return PROBER_STATUS_IO_FAULT;
            }
        } else {
            GPIO->MPIN[0] = level;
        }
        if (i == 12U || i == 50U) {
            probex_status_t status = take_io(RVSWD, bit, NULL);
            if (status != PROBER_STATUS_OK) return status;
        }
        wait_until(now() + half);
        GPIO->MPIN[0] = level | CLK;
        const uint32_t edge = now();
        if (input && i >= 14U) {
            wait_until(edge + sample_delay);
            if (i < 46U) rx = (rx << 1U) | sample();
            else tail = (tail << 1U) | sample();
        }
        wait_until(edge + half);
    }
    GPIO->MPIN[0] = CLK | IO; /* STOP after the trailing clock */
    if (!live(RVSWD)) return PROBER_STATUS_CANCELLED;
    *capture = (wch_rvswd_capture_t){ .payload = rx, .tail = (uint8_t)(tail << 4) };
    return PROBER_STATUS_OK;
}

/* Check every ACK before sending another request. Once DATA0 has been
 * accepted, only ABSTRACTCS may be polled, even when writing. */
static probex_status_t checked_frame(uint8_t header, uint32_t tx, bool early, bool pullup, uint32_t *rx)
{
    wch_rvswd_capture_t reply;
    probex_status_t status = probex_wch_rvswd_pio_short(header, tx, early, &reply);
    if (status != PROBER_STATUS_OK) return status;
    status = wch_rvswd_short_status(&reply, header & 1U, pullup);
    if (status == PROBER_STATUS_OK && rx) *rx = reply.payload;
    return status;
}

probex_status_t probex_wch_rvswd_pio_batch(uint8_t header, bool early, bool pullup, wch_rvswd_batch_t *job)
{
    for (size_t i = 0; i < job->words; ++i) {
        if ((i & 31U) == 0) probex_watchdog_progress();
        uint32_t word = job->write ? probex_load_le32(job->write + 4U * i) : 0;
        ++job->frames;
        probex_status_t status = checked_frame(header, word, early, pullup, &word);
        if (status != PROBER_STATUS_OK) return status;
        if (job->abstractcs) {
            unsigned left = job->poll_limit;
            do {
                if (!left--) return PROBER_STATUS_TIMEOUT;
                ++job->frames;
                status = checked_frame(WCH_RVSWD_DMI_ABSTRACTCS << 1, 0, early, pullup, job->abstractcs);
                if (status != PROBER_STATUS_OK) return status;
            } while (*job->abstractcs & job->busy_mask);
            if (*job->abstractcs & job->error_mask) return PROBER_STATUS_OK;
        }
        if (job->read) probex_store_le32(job->read + 4U * i, word);
        job->completed = i + 1;
    }
    return PROBER_STATUS_OK;
}

/* Let the common DATA1 path use the negotiated early-release policy for
 * both words and the final ABSTRACTCS. No transfer has been emitted here. */
probex_status_t probex_wch_rvswd_data1_triple(uint32_t data[2], bool write, bool pullup, uint32_t *status)
{
    (void)data;
    (void)write;
    (void)pullup;
    (void)status;
    return PROBER_STATUS_UNAVAILABLE;
}
