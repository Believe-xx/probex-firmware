// SPDX-License-Identifier: BSD-3-Clause
#include "ezh.h"
#include "board_hal.h"
#include "board_pins.h"
#include "probex_pal.h"
#include "probex_usb.h"
#include "fsl_clock.h"
#include "fsl_reset.h"
#include <stddef.h>
#include <string.h>

/* AN14650 tables 2-4. SDK 2.16 provides the EZH-B gate and reset but
 * no LPC55S69 peripheral type. Keep AHB writes unbuffered, AHB sync on. */
#define EZHB_REG(offset) (*(volatile uint32_t *)(0x4001d000U + (offset)))
#define EZHB_BOOT EZHB_REG(0x20)
#define EZHB_CTRL EZHB_REG(0x24)
#define ARM2EZH   EZHB_REG(0x40)
#define STOP      0xc0de0000U
#define SYNC      0xc0de0010U
#define RUN       0xc0de0011U

extern const uint32_t pa6_ezh_image[], pa6_ezh_end[];
static uint32_t ezh_stack[32] __attribute__((aligned(8)));
typedef struct {
    uint32_t sp, half, command, levels, dir;
    union {
        ezh_field_t fields[EZH_FIELDS];
        struct { uint32_t rx, code; } stream;
        struct { uint32_t gpo, gpd, loop_count, burst_test, store_test; } readback; /* startup and LINES */
    };
} ezh_job_t;
static volatile ezh_job_t job __attribute__((aligned(8)));
_Static_assert(offsetof(ezh_job_t, fields) == 20 && sizeof(ezh_field_t) == 20 &&
               offsetof(ezh_job_t, readback.gpd) == 24 &&
               offsetof(ezh_job_t, readback.loop_count) == 28 &&
               offsetof(ezh_job_t, readback.burst_test) == 32 &&
               offsetof(ezh_job_t, readback.store_test) == 36 &&
               offsetof(ezh_job_t, fields[0].rx) == 36 &&
               offsetof(ezh_job_t, fields[1].rx) == 56, "EZH program ABI");
_Static_assert(PA6_CLK == 0 && PA6_TDI == 1 && PA6_DIO == 2 && PA6_TDO == 3, "EZH pin mapping");
static volatile bool running;

#if PROBEX_PA6_EZH_50
static bool prepare_burst(void);
#endif

void pa6_ezh_init(void)
{
    CLOCK_EnableClock(kCLOCK_Ezhb);
    RESET_PeripheralReset(kEZHB_RST_SHIFT_RSTn);
    EZHB_CTRL = STOP;
    /* The SDK flash linker script does not allocate the 32 KiB SRAMX. */
    memcpy((void *)EZH_IMAGE_BASE, pa6_ezh_image, (uintptr_t)pa6_ezh_end - (uintptr_t)pa6_ezh_image);
    __DSB();
}

static void mux(unsigned pin, unsigned func)
{
    volatile uint32_t *reg = &IOCON->PIO[0][pin];
    uint32_t config = *reg & ~IOCON_PIO_FUNC_MASK;
#if PROBEX_PA6_EZH_50
    if (pin != PA6_TDO) {
        config &= ~IOCON_PIO_SLEW_MASK;
        if (func && job.half == EZH_BURST_HALF) config |= IOCON_PIO_SLEW_MASK;
    }
#endif
    *reg = config | func;
}

/* The GPIO mask cannot stop a peripheral mux. Disconnect CLK before data. */
void pa6_ezh_stop(void)
{
    if (!running) return;
    uint32_t irq = probex_pal_irq_lock();
    mux(PA6_CLK, 0);
    mux(PA6_DIO, 0);
    mux(PA6_TDI, 0);
    if (!probex_swo_held()) mux(PA6_TDO, 0);
    __DSB();
    EZHB_CTRL = STOP;
    __DSB();
    running = false;
    probex_pal_irq_unlock(irq);
}

static bool wait_done(unsigned clocks)
{
    const uint32_t start = probex_pal_cycles32_now();
    /* 100 us startup margin plus twice the requested wire time. */
    const uint32_t limit = (PROBEX_PA6_EZH_50 ? 15000U : 10000U) + clocks * 4U * job.half;
    unsigned polls = 0;
    while (running && job.command) {
        /* Keep the APB timer and USB guard off the tight polling path. */
        if (!(++polls & 15U) && (probex_usb_protocol_reset_pending() ||
                                 probex_pal_cycles32_now() - start >= limit)) {
            probex_board_debug_pins_emergency_disable();
            return false;
        }
    }
    __DMB();
    return running && !probex_usb_protocol_reset_pending();
}

static void prepare_lines(unsigned levels, unsigned dir)
{
    job.levels = levels & PA6_SCAN_MASK;
    job.dir = dir & PA6_SCAN_MASK;
    /* A cleared command alone cannot prove the engine set GPO and GPD. */
    job.readback.gpo = job.readback.gpd = UINT32_MAX;
    __DMB();
    job.command = EZH_LINES;
}

static bool check_lines(void)
{
    if (!wait_done(0)) return false;
    if (job.readback.gpo == job.levels && job.readback.gpd == job.dir) return true;
    probex_board_debug_pins_emergency_disable();
    return false;
}

bool pa6_ezh_start(uint32_t half)
{
    /* Fail before connecting any pins if SRAMX was repurposed or the
     * startup copy was incomplete. The program is only a few hundred bytes. */
    if (memcmp((const void *)EZH_IMAGE_BASE, pa6_ezh_image,
               (uintptr_t)pa6_ezh_end - (uintptr_t)pa6_ezh_image)) return false;
    /* AN14650 §4.2.11: EZH PUSH grows upward, unlike the M33 stack.
     * SP must be initialized even though this program uses no PUSH. */
    job.sp = (uintptr_t)ezh_stack;
    job.half = half;
    job.readback.loop_count = 0;
#if PROBEX_PA6_EZH_50
    if (half == EZH_BURST_HALF &&
        (probex_pal_cycles_hz() != 150000000U || !prepare_burst())) return false;
    job.readback.burst_test = 0;
    job.readback.store_test = 0xa5a5a5a5U;
#endif
    prepare_lines(PA6_BIT(PA6_TDI) | PA6_BIT(PA6_DIO), PA6_BIT(PA6_CLK));
    running = true;
    EZHB_CTRL = SYNC;
    ARM2EZH = (uintptr_t)&job;
    EZHB_BOOT = EZH_IMAGE_BASE;
    __DSB();
    EZHB_CTRL = RUN;
    if (!check_lines() || job.readback.loop_count != 32U) return false;
#if PROBEX_PA6_EZH_50
    if (half == EZH_BURST_HALF &&
        (job.readback.burst_test != 0x8000000fU || job.readback.store_test != 0xa5a5020aU))
        return false;
#endif
    /* Clock is already low, and the other pins are inputs. */
    const bool swo = probex_swo_held();
    if (!swo) mux(PA6_TDO, 15);
    mux(PA6_TDI, 15);
    mux(PA6_DIO, 15);
    mux(PA6_CLK, 15);
    __DSB();
    for (unsigned i = 0; i <= PA6_TDO; ++i) {
        unsigned expected = i == PA6_TDO && swo ? 1U : 15U;
        if ((IOCON->PIO[0][i] & IOCON_PIO_FUNC_MASK) != expected) return false;
    }
    return true;
}

unsigned pa6_ezh_levels(void) { return job.levels; }
unsigned pa6_ezh_dir(void) { return job.dir; }

bool pa6_ezh_lines(unsigned levels, unsigned dir)
{
    if (!running || probex_usb_protocol_reset_pending()) return false;
    prepare_lines(levels, dir);
    return check_lines();
}

static bool submit(unsigned command, unsigned clocks)
{
    /* The mailbox IRQ may have stopped the engine during staging. */
    uint32_t irq = probex_pal_irq_lock();
    bool ok = running && !probex_usb_protocol_reset_pending();
    if (ok) {
        __DMB();
        job.command = command;
    }
    probex_pal_irq_unlock(irq);
    return ok && wait_done(clocks);
}

#if PROBEX_PA6_EZH_50
extern const uint32_t pa6_ezh_resume[];
enum { BURST_BITS = 64, GPO = 8, GPI = 14 };
_Static_assert(EZH_BURST_OFFSET + (BURST_BITS * 3 + 4) * 4 <= 0x8000, "EZH burst exceeds SRAMX");

static inline uint32_t load_pins(unsigned levels)
{
    return 0x40000U | (GPO << 10) | (levels << 20); /* E_LOAD_IMM */
}

static inline uint32_t fold_sample(unsigned index, unsigned src)
{
    unsigned acc = index < 32 ? 5 : 6;
    return 0x610c0010U | (acc << 10) | (src << 14) | (acc << 20); /* E_ROR_XOR */
}

/* The high phase and rotate opcodes are data-independent. Initialize
 * them once, then patch only each falling edge and the 4-word tail.
 * CPU1 never writes a template until EZH is back in the resident loop. */
#define BURST_CODE ((uint32_t *)(EZH_IMAGE_BASE + EZH_BURST_OFFSET))
#define RISE (0x14000cU | (GPO << 10) | (GPO << 14))

static bool prepare_burst(void)
{
    volatile uint32_t *code = BURST_CODE;
    for (unsigned i = 0; i < BURST_BITS; ++i) {
        code[3*i + 1] = i ? fold_sample(i - 1, GPO) : 0x12U;
        code[3*i + 2] = RISE;
    }
    __DSB();
    for (unsigned i = 0; i < BURST_BITS; ++i) {
        if (code[3*i + 1] != (i ? fold_sample(i - 1, GPO) : 0x12U) ||
            code[3*i + 2] != RISE) return false;
    }
    return true;
}

static inline uint32_t even_bits(uint32_t pairs)
{
    pairs &= 0x55555555U;
    pairs = (pairs | (pairs >> 1)) & 0x33333333U;
    pairs = (pairs | (pairs >> 2)) & 0x0f0f0f0fU;
    pairs = (pairs | (pairs >> 4)) & 0x00ff00ffU;
    return (pairs | (pairs >> 8)) & 0xffffU;
}

/* The only variable part of a falling edge is either the two-bit
 * immediate (LOAD) or a source register from R0..R3 (ANDOR). */
static inline uint32_t fall(unsigned symbol, bool sample, bool swd)
{
    if (!sample) return load_pins(symbol << 1);
    if (swd) return 0x4000dU | (GPO << 10) | (GPI << 14) | (4U << 20);
    return 0x16U | (GPO << 10) | (GPI << 14) | (4U << 20) | (symbol << 24);
}

/* One span has a single direction, no branches inside a bit, and no
 * speculative clocks after an ACK. Only CPU1 writes instructions. */
static __attribute__((section(".ramfunc.pa6"), noinline))
bool burst(ezh_field_t *fields, unsigned count, bool park)
{
    const bool swd = fields[0].flags & EZH_SWD;
    const unsigned pin = swd ? PA6_DIO : PA6_TDO;
    const bool listen = swd && !(job.dir & PA6_BIT(PA6_DIO));
    uint64_t tx = 0, mode = 0;
    uint32_t *code = BURST_CODE;
    unsigned bits = 0, symbol = 0;
    bool sample = false;
    for (unsigned i = 0; i < count; ++i) {
        const ezh_field_t *f = &fields[i];
        const bool capture = f->flags & EZH_CAPTURE;
        if (!!(f->flags & EZH_SWD) != swd || bits + f->bits > BURST_BITS ||
            (swd && !listen && capture)) return false;
        uint32_t tdi = f->tdi, tms = f->tms;
        if (swd) {
            tdi = 0;
            if (listen) tms = 0;
            else if (f->flags & EZH_PARITY) tms = pa6_parity32(tms);
        } else {
            if (f->flags & EZH_RAW) {
                tms = even_bits(tdi >> 1);
                tdi = even_bits(tdi);
            }
            uint32_t mask = UINT32_MAX >> (32 - f->bits);
            tx |= (uint64_t)(tdi & mask) << bits;
            mode |= (uint64_t)(tms & mask) << bits;
        }
        /* Sample j-1 on the same instruction as launching j. Only the
         * first symbol can use a different mask from the rest. */
        symbol = (tdi & 1U) | ((tms & 1U) << 1);
        *code = fall(symbol, sample, swd);
        code += 3;
        sample = capture;
        unsigned width = f->bits;
        bits += width;
        const uint32_t base = fall(0, capture, swd);
        const unsigned shift = capture ? 24 : 21;
        if (swd && listen) {
            for (unsigned j = 1; j < width; ++j, code += 3) *code = base;
        } else {
            for (unsigned j = 1; j < width; ++j, code += 3) {
                tdi >>= 1;
                tms >>= 1;
                symbol = (tdi & 1U) | ((tms & 1U) << 1);
                *code = base | (symbol << shift);
            }
        }
    }
    /* Drain the final sample at the same offset without an extra clock.
     * R4 is scratch here. The next dispatch reloads the TDO mask. */
    code[0] = sample ? 0x4000dU | (4U << 10) | (GPI << 14) | (PA6_BIT(pin) << 20) : 0x41000U;
    code[1] = fold_sample(bits - 1, 4);
    code[2] = load_pins((symbol << 1) | !park);
    code[3] = 0x215U | (((uintptr_t)pa6_ezh_resume - (uintptr_t)pa6_ezh_image) << 9);
    __DSB();
    bool ok = submit(EZH_BURST, bits);
    if (ok && bits < BURST_BITS) {
        code[1] = fold_sample(bits - 1, GPO);
        code[2] = RISE;
    }
    if (!ok) return false;

    uint64_t rx = 0;
    for (unsigned w = 0; w * 32 < bits; ++w) {
        unsigned n = bits - w * 32;
        if (n > 32) n = 32;
        /* Sample 0 rotated n-1 places from its input lane. GPO also
         * contained TDI/TMS of the NEXT clock, two/one lanes below TDO.
         * XOR out those contributions independently in each 32-bit ring. */
        uint32_t packed = __ROR(job.fields[w].rx, (pin + 33 - n) & 31);
        if (!swd) {
            unsigned offset = w * 32 + 1;
            packed ^= __ROR((uint32_t)(tx >> offset), 2) ^ __ROR((uint32_t)(mode >> offset), 1);
        }
        rx |= (uint64_t)packed << (w * 32);
    }
    for (unsigned i = 0; i < count; ++i) {
        ezh_field_t *f = &fields[i];
        if (f->flags & EZH_CAPTURE) f->rx = (uint32_t)rx & (UINT32_MAX >> (32 - f->bits));
        rx >>= f->bits;
    }
    return true;
}

/* For unconditional JTAG only. CPU1 finishes every instruction before
 * publishing STREAM. No DMA or CPU may patch SRAM2 while EZH executes it.
 * SRAMX is on a different AHB slave. Each byte is the previous TDO sample
 * in bit 3, alongside the current (known) output symbol. */
static uint32_t stream_code[EZH_STREAM_BITS * 3 + 4] __attribute__((section(".pa6_stream")));
#define STREAM_RX (EZH_IMAGE_BASE + 0x2000U)
#define STORE_NEXT(src) (0x01080402U | (5U << 14) | ((src) << 20)) /* E_STRB_POST */
_Static_assert(EZH_BURST_OFFSET + (BURST_BITS * 3 + 4) * 4 <= STREAM_RX - EZH_IMAGE_BASE &&
               STREAM_RX + EZH_STREAM_BITS <= EZH_IMAGE_BASE + 0x8000U, "SRAMX overlap");

/* Emit four clocks without a branch per bit. Raw uses four pairs,
 * Sequence uses a TDI nibble with TMS in base. */
static inline __attribute__((always_inline))
void emit_four(uint32_t *code, unsigned data, bool raw, unsigned shift,
               uint32_t base, uint32_t latch)
{
    const unsigned mask = (raw ? 3U : 1U) << shift;
    data <<= shift;
#pragma GCC unroll 4
    for (unsigned j = 0; j < 4U; ++j) {
        code[3*j] = base | (data & mask);
        code[3*j + 1] = latch;
        code[3*j + 2] = RISE;
        data >>= raw ? 2 : 1;
    }
}

/* Gather four TDO bits from the low byte of each latched pin sample. */
static inline unsigned gather_tdo(uint32_t bytes)
{
    return (((bytes >> PA6_TDO) & 0x01010101U) * 0x01020408U) >> 24;
}

__attribute__((section(".ramfunc.pa6"), noinline))
bool pa6_ezh_jtag_stream(const uint8_t *src, unsigned fill, uint8_t *tdo,
                         unsigned bits, bool raw, bool park)
{
    if (!running || !bits || bits > EZH_STREAM_BITS || job.half != EZH_BURST_HALF ||
        job.dir != PA6_SCAN_MASK || (raw && !src)) return false;

    const unsigned mask = raw ? 3U : 1U;
    const unsigned step = raw ? 2U : 1U;
    const unsigned fixed = raw ? 0U : fill & 2U;
    const uint32_t base = fall(fixed, tdo != NULL, false);
    const unsigned shift = tdo ? 24 : 21;
    const uint32_t latch = tdo ? STORE_NEXT(GPO) : 0x12U;
    uint32_t *code = stream_code;
    const unsigned repeat = fill & 1U ? 255U : 0U;
    unsigned left = bits;
    if (raw) {
        for (; left >= 4; left -= 4, code += 12)
            emit_four(code, *src++, true, shift, base, latch);
    } else {
        for (; left >= 8; left -= 8, code += 24) {
            unsigned data = src ? *src++ : repeat;
            emit_four(code, data, false, shift, base, latch);
            emit_four(code + 12, data >> 4, false, shift, base, latch);
        }
    }
    if (left) {
        unsigned data = src ? *src : repeat;
        for (; left; --left, data >>= step) {
            *code++ = base | ((data & mask) << shift);
            *code++ = latch;
            *code++ = RISE;
        }
    }
    unsigned last = (code[-3] >> shift) & 3U;
    if (tdo) {
        /* At the first falling edge there is no prior sample. */
        stream_code[0] = load_pins(((stream_code[0] >> 24) & 3U) << 1);
        stream_code[1] = 0x12U;
    }
    code[0] = tdo ? 0x4000dU | (4U << 10) | (GPI << 14) | (8U << 20) : 0x12U;
    code[1] = tdo ? STORE_NEXT(4U) : 0x12U;
    code[2] = load_pins((last << 1) | !park);
    code[3] = 0x15U | (15U << 14);             /* E_GOTO_REG(RA) */
    job.stream.rx = STREAM_RX;
    job.stream.code = (uintptr_t)stream_code;
    __DSB();
    if (!submit(EZH_STREAM, bits)) return false;
    if (job.stream.rx != STREAM_RX + (tdo ? bits : 0U)) {
        probex_board_debug_pins_emergency_disable();
        return false;
    }
    if (tdo) {
        const volatile uint32_t *samples = (const volatile uint32_t *)STREAM_RX;
        while (bits >= 8) {
            *tdo++ = gather_tdo(samples[0]) | (gather_tdo(samples[1]) << 4);
            samples += 2;
            bits -= 8;
        }
        if (bits) {
            const volatile uint8_t *tail = (const volatile uint8_t *)samples;
            unsigned value = 0;
            for (unsigned i = 0; i < bits; ++i) value |= ((tail[i] >> PA6_TDO) & 1U) << i;
            *tdo = value;
        }
    }
    return running && !probex_usb_protocol_reset_pending();
}

static bool burst_scan(ezh_field_t *fields, unsigned count, bool park)
{
    unsigned first = 0, bits = 0;
    for (unsigned i = 0; i < count; ++i) {
        bits += fields[i].bits;
        unsigned flags = fields[i].flags;
        unsigned end = flags & EZH_DR_ENDS;
        if (i + 1 < count && !end && !(flags & EZH_SWD_ACK) &&
            bits + fields[i + 1].bits <= BURST_BITS) continue;
        if (!burst(fields + first, i + 1 - first, park && (end || i + 1 == count))) return false;
        for (unsigned j = first; j <= i; ++j) {
            if ((fields[j].flags & (EZH_CAPTURE | EZH_PARITY)) == (EZH_CAPTURE | EZH_PARITY))
                fields[j].rx ^= pa6_parity32(fields[j - 1].rx);
        }
        /* Return the failed response to the normal retry/error handler.
         * Do not issue a single bit of a dependent payload or next DR. */
        if ((flags & EZH_SWD_ACK) && (fields[i].rx >> 1) != 1U) break;
        if (end) {
            unsigned back = end == EZH_DP_END ? 2 : 3;
            unsigned ok = end == EZH_DMI_END ? 0 : (flags & EZH_DP_V1) ? 4 : 2;
            if (fields[i - back].rx != ok) break;
        }
        first = i + 1;
        bits = 0;
    }
    return true;
}
#endif

__attribute__((section(".ramfunc.pa6")))
bool pa6_ezh_scan(ezh_field_t *fields, unsigned count, bool park)
{
    if (!count || count > EZH_FIELDS || !running) return false;
    unsigned clocks = 0;
    for (unsigned i = 0; i < count; ++i) {
        ezh_field_t f = fields[i];
        if (!f.bits || f.bits > ((f.flags & EZH_RAW) ? 16U : 32U)) return false;
        clocks += f.bits;
        f.flags &= EZH_CAPTURE | EZH_SWD | EZH_RAW | EZH_PARITY | EZH_SWD_ACK | EZH_DR_ENDS | EZH_DP_V1;
        if ((f.flags & EZH_RAW) && (f.flags & ~(EZH_RAW | EZH_CAPTURE))) return false;
        if ((f.flags & EZH_DP_V1) && !(f.flags & (EZH_DP_END | EZH_DP_BYPASS_END)))
            return false;
        if ((f.flags & EZH_SWD_ACK) &&
            (f.flags != (EZH_SWD_ACK | EZH_SWD | EZH_CAPTURE) || f.bits != 4 || park))
            return false;
        if (f.flags & EZH_DR_ENDS) {
            /* The microprogram looks back from RTI to the status field. */
            unsigned end = f.flags & ~EZH_DP_V1;
            unsigned back = end == EZH_DP_END ? 2U : 3U;
            if ((end != EZH_DMI_END && end != EZH_DP_END && end != EZH_DP_BYPASS_END) ||
                i < back || fields[i - back].flags != EZH_CAPTURE ||
                fields[i - back].bits != (end == EZH_DMI_END ? 2U : 3U))
                return false;
        }
        if ((f.flags & EZH_PARITY) && (!(f.flags & EZH_SWD) || !i || fields[i - 1].bits != 32))
            return false;
        if (i + 1 < count) f.flags |= EZH_MORE;
#if PROBEX_PA6_EZH_50
        if (job.half == EZH_BURST_HALF) continue;
#endif
        job.fields[i] = f;
    }
#if PROBEX_PA6_EZH_50
    if (job.half == EZH_BURST_HALF) return burst_scan(fields, count, park);
#endif
    if (!submit(park ? EZH_PARK : EZH_SCAN, clocks)) return false;
    for (unsigned i = 0; i < count; ++i) {
        if (fields[i].flags & EZH_CAPTURE)
            fields[i].rx = job.fields[i].rx >> (32U - fields[i].bits);
    }
    return true;
}
