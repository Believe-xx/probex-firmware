// SPDX-License-Identifier: BSD-3-Clause
#include "scan_profile.h"
#include "ezh.h"
#if PROBEX_PA6_EZH_30
#include "engine_ipc.h"
#endif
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
/* The wire API keeps its original field format. Only the internal SRAM
 * ABI changes. SWD and raw JTAG need a single data lane, ordinary JTAG two. */
typedef struct {
    uint32_t control, data, tms, rx;
} ezh_descriptor_t;
typedef struct {
    uint32_t sp, half, command, levels, dir;
    union {
        ezh_descriptor_t fields[EZH_FIELDS];
        struct { uint32_t rx, code; } stream;
        struct { uint32_t rx, tx, pairs, even, park; } serial;
        struct { uint32_t gpo, gpd, loop_count, burst_test, store_test, end_test, prefetch_test; } readback; /* startup and LINES */
    };
} ezh_job_t;
static volatile ezh_job_t job __attribute__((aligned(8)));
_Static_assert(offsetof(ezh_job_t, serial.park) == 36 && offsetof(ezh_job_t, fields) == 20 && sizeof(ezh_descriptor_t) == 16 &&
               offsetof(ezh_descriptor_t, control) == 0 &&
               offsetof(ezh_descriptor_t, data) == 4 && offsetof(ezh_descriptor_t, tms) == 8 &&
               offsetof(ezh_job_t, readback.prefetch_test) == 44 &&
               offsetof(ezh_job_t, readback.gpd) == 24 &&
               offsetof(ezh_job_t, readback.loop_count) == 28 &&
               offsetof(ezh_job_t, readback.burst_test) == 32 &&
               offsetof(ezh_job_t, readback.store_test) == 36 && offsetof(ezh_job_t, readback.end_test) == 40 &&
               offsetof(ezh_job_t, fields[0].rx) == 32 &&
               offsetof(ezh_job_t, fields[1].rx) == 48, "EZH program ABI");
_Static_assert(PA6_CLK == 0 && PA6_TDI == 1 && PA6_DIO == 2 && PA6_TDO == 3, "EZH pin mapping");
static volatile bool running;

#if PROBEX_PA6_EZH_50
static bool prepare_burst(void);
#endif

#if PROBEX_PA6_EZH_30
/* One input byte holds four little-endian TDI/TMS pairs. Keep this
 * table and the hot loops off the shared flash during scans. */
/* Rebuilt by CPU0 at boot. Keep LUT reads away from SRAM0 code,
 * SRAM1 packet data and the SRAM2 stream. The linker checks the end
 * against the UF2 mailbox; the first words hold the fault record. */
static uint32_t raw_symbols[256] __attribute__((section(".noinit.$rpmsg_sh_mem.symbols")));
#endif

void pa6_ezh_init(void)
{
#if PROBEX_PA6_EZH_30
    for (unsigned i = 0; i < 256; ++i) {
        unsigned word = 0;
        for (unsigned j = 0; j < 4; ++j)
            word |= ((i >> (2*j)) & 3U) << (8*j + 1);
        raw_symbols[i] = word;
    }
#endif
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
#if PROBEX_PA6_EZH_BURST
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

#if PROBEX_PA6_EZH_30
static void drain_samples(uint32_t elapsed);
static const uint8_t *drain_src;
#endif

static bool wait_done(unsigned clocks)
{
    const uint32_t start = probex_pal_cycles32_now();
    /* 100 us startup margin plus twice the requested wire time. */
    const uint32_t limit = (PROBEX_PA6_EZH_BURST ? 15000U : 10000U) + clocks * 4U * job.half;
    unsigned polls = 0;
    while (running && job.command) {
#if PROBEX_PA6_EZH_30
        if (drain_src && !(polls & 15U)) drain_samples(probex_pal_cycles32_now() - start);
#endif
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
    /* Regular bit loops require a minimum of 13 ticks before compensation. */
    if (half < 13U && !(PROBEX_PA6_EZH_BURST && half == EZH_BURST_HALF)) return false;
    job.sp = (uintptr_t)ezh_stack;
    job.half = half;
    job.readback.loop_count = 0;
#if PROBEX_PA6_EZH_BURST
    if (half == EZH_BURST_HALF && probex_pal_cycles_hz() != 150000000U) return false;
#if PROBEX_PA6_EZH_50
    if (half == EZH_BURST_HALF && !prepare_burst()) return false;
#endif
    job.readback.burst_test = job.readback.end_test = 0;
    job.readback.store_test = 0xa5a5a5a5U;
#if PROBEX_PA6_EZH_30
    job.readback.prefetch_test = 0;
#endif
#endif
    prepare_lines(PA6_BIT(PA6_TDI) | PA6_BIT(PA6_DIO), PA6_BIT(PA6_CLK));
    running = true;
    EZHB_CTRL = SYNC;
    ARM2EZH = (uintptr_t)&job;
    EZHB_BOOT = EZH_IMAGE_BASE;
    __DSB();
    EZHB_CTRL = RUN;
    if (!check_lines() || job.readback.loop_count != 32U) return false;
#if PROBEX_PA6_EZH_BURST
    if (half == EZH_BURST_HALF &&
        (job.readback.burst_test != 0x8000000fU || job.readback.store_test != 0xa5a5020aU ||
         job.readback.end_test != (uintptr_t)&job + 36U + (2U << 12)))
        return false;
#endif
#if PROBEX_PA6_EZH_30
    if (half == EZH_BURST_HALF && job.readback.prefetch_test != 8203U) return false;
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

#if PROBEX_PA6_EZH_PROFILE
/* CPU1 measures a whole raw request, including all descriptor chunks.
 * The CPU0 EP0 reader never waits on the worker or sees partial data. */
static pa6_scan_time_t scan;
static volatile pa6_scan_time_t snapshot;
static uint32_t mark;
static bool measuring;

void pa6_profile_begin(uint32_t hz, unsigned bits)
{
    scan = (pa6_scan_time_t){.hz = hz, .bits = bits};
    measuring = true;
    mark = probex_pal_cycles32_now();
    pa6_path.begin = mark;
}

void pa6_profile_chunk(void)
{
    uint32_t now = probex_pal_cycles32_now();
    scan.rx += now - mark;
    mark = now;
}

void pa6_profile_end(bool ok)
{
    pa6_profile_chunk();
    pa6_path.end = mark;
    measuring = false;
    if (!ok || !scan.jobs) return;
    uint32_t next = snapshot.sequence + 2U;
    scan.sequence = next - 1U;
    snapshot.sequence = scan.sequence;
    __DMB();
    snapshot = scan;
    __DMB();
    snapshot.sequence = next;
}

bool pa6_profile_read(pa6_scan_time_t *result)
{
    uint32_t before = snapshot.sequence;
    __DMB();
    *result = snapshot;
    __DMB();
    return !(before & 1U) && before == snapshot.sequence;
}
#endif

static bool submit(unsigned command, unsigned clocks)
{
    /* The mailbox IRQ may have stopped the engine during staging. */
    uint32_t irq = probex_pal_irq_lock();
    bool ok = running && !probex_usb_protocol_reset_pending();
    if (ok) {
#if PROBEX_PA6_EZH_PROFILE
        if (measuring) {
            uint32_t start = probex_pal_cycles32_now();
            scan.tx += start - mark;
            mark = start;
        }
#endif
        __DMB();
        job.command = command;
    }
    probex_pal_irq_unlock(irq);
    if (!ok || !wait_done(clocks)) return false;
#if PROBEX_PA6_EZH_PROFILE
    if (measuring) {
        uint32_t done = probex_pal_cycles32_now();
        scan.execute += done - mark;
        mark = done;
        ++scan.jobs;
    }
#endif
    return true;
}

#if PROBEX_PA6_EZH_BURST
enum { BURST_BITS = 64 };
#if PROBEX_PA6_EZH_30
/* One symbol per clock, firmware-owned. RX trails the TX cursor by
 * at least 16 bytes. Only consumed symbols are overwritten. */
enum { STREAM_LIMIT = 32768, TX_OFFSET = 16 };
static volatile uint32_t serial_io[(TX_OFFSET + STREAM_LIMIT + 4) / 4] __attribute__((section(".pa6_stream")));
#define RX30 ((volatile uint8_t *)serial_io)
#define TX30 (RX30 + TX_OFFSET)
_Static_assert(TX_OFFSET % 4 == 0 && STREAM_LIMIT % 8 == 0, "aligned EZH staging");

static const uint8_t *preview_src;
static unsigned preview_bytes;

void pa6_discard_preview(void)
{
    preview_src = NULL;
    preview_bytes = 0;
}

static bool stream30(unsigned bits, bool park)
{
    pa6_discard_preview();
    /* Odd spans skip the dummy lead byte. Both lengths prefetch two
     * harmless zeros on the last iteration, including 1-2 bit jobs. */
    TX30[-1] = TX30[bits] = TX30[bits+1] = 0;
    job.serial.rx = (uintptr_t)serial_io;
    job.serial.tx = (uintptr_t)TX30 - (bits & 1U);
    job.serial.pairs = (bits - 1U) / 2U;
    job.serial.even = !(bits & 1U);
    job.serial.park = park;
    if (!submit(EZH_STREAM, bits)) return false;
    if (job.serial.rx == (uintptr_t)serial_io + bits) return true;
    probex_board_debug_pins_emergency_disable();
    return false;
}

static uint32_t collect30(unsigned start, unsigned bits, unsigned pin)
{
    uint32_t result = 0;
    for (unsigned j = 0; j < bits; ++j)
        result |= ((RX30[start+j] >> pin) & 1U) << j;
    return result;
}

static bool burst(ezh_field_t *fields, unsigned count, bool park)
{
    const bool swd = fields[0].flags & EZH_SWD;
    const bool listen = swd && !(job.dir & PA6_BIT(PA6_DIO));
    unsigned n = 0;
    for (unsigned i = 0; i < count; ++i) {
        const ezh_field_t *f = fields + i;
        if (!!(f->flags & EZH_SWD) != swd || n + f->bits > BURST_BITS ||
            (swd && !listen && (f->flags & EZH_CAPTURE))) return false;
        uint32_t data = swd ? 0 : f->tdi;
        uint32_t mode = listen ? 0 : (f->flags & EZH_PARITY) ? pa6_parity32(f->tms) : f->tms;
        const bool raw = f->flags & EZH_RAW;
        for (unsigned j = 0; j < f->bits; ++j) {
            unsigned pair = raw ? data & 3U : (data & 1U) | ((mode & 1U) << 1);
            TX30[n++] = pair << 1;
            data >>= raw ? 2 : 1;
            mode >>= 1;
        }
    }
    if (!stream30(n, park)) return false;
    n = 0;
    for (unsigned i = 0; i < count; ++i) {
        ezh_field_t *f = fields + i;
        if (f->flags & EZH_CAPTURE) f->rx = collect30(n, f->bits, swd ? PA6_DIO : PA6_TDO);
        n += f->bits;
    }
    return true;
}

/* Multiply four input bits into byte lanes 0,8,16,24. For TDO the
 * reverse operation gathers bits 3,11,19,27 into bits 24..27. */
static inline uint32_t sequence4(unsigned nibble, uint32_t tms)
{
    return tms | (((nibble & 15U) * 0x00204081U & 0x01010101U) << 1);
}

static inline unsigned samples8(const volatile uint32_t *p)
{
    const uint32_t lo = p[0] & 0x08080808U;
    const uint32_t hi = p[1] & 0x08080808U;
    return ((lo | (hi << 4)) * 0x00204081U) >> 24;
}

/* Never expose partial TDO on reset or a bad end cursor. */
static _Alignas(4) uint8_t packed_rx[STREAM_LIMIT/8] __attribute__((section(".pa6_stream.rx")));
static unsigned drained, drain_limit, probe_at;
static uint8_t *pack_to;

__attribute__((section(".ramfunc.pa6"), noinline))
static void drain_samples(uint32_t elapsed)
{
    /* RX writes in ascending byte order over TX with AHB write buffering
     * disabled. A changed word proves all *preceding* bytes were sampled.
     * Equality proves nothing: try a later witness, or finish after DONE.
     * Never infer progress from the timer or from an assumed pin level. */
    /* Pace checks near nominal wire time to avoid SRAM contention. */
    if (elapsed < 5 * (probe_at + 16) || probe_at + 4 > drain_limit) return;
    if (serial_io[probe_at/4] == raw_symbols[drain_src[(probe_at - TX_OFFSET)/4]]) {
        /* Retry a possibly early observation before moving on. */
        if (elapsed >= 5 * (probe_at + 1024) && probe_at + 516 <= drain_limit) probe_at += 512;
        return;
    }
    __DMB();
    unsigned end = drained + 1024 < probe_at ? drained + 1024 : probe_at;
    const volatile uint32_t *p = serial_io + drained/4;
    uint8_t *d = pack_to + drained/8;
    for (unsigned i = drained; i < end; i += 64, d += 8, p += 16) {
#pragma GCC unroll 8
        for (unsigned j = 0; j < 8; ++j)
            d[j] = samples8(p + 2*j);
    }
    if (pack_to != packed_rx) pa6_stage_reply(pack_to, end/8);
    drained = end;
    if (end == probe_at) probe_at += 512;
}

static __attribute__((section(".ramfunc.pa6"), noinline))
void expand_raw(const uint8_t *src, volatile uint32_t *dst, unsigned bytes)
{
    if (bytes >= 16) {
        /* Independent byte loads hide lookup latency on CPU1.
         * The destination is word aligned even for unaligned frames. */
        unsigned groups = bytes / 16;
        __asm volatile(
            "1: \n"
            ".irp off, 0, 4, 8, 12 \n"
            "ldrb r4, [%[src], #(0+\\off)] \n"
            "ldrb r5, [%[src], #(1+\\off)] \n"
            "ldrb r6, [%[src], #(2+\\off)] \n"
            "ldrb r7, [%[src], #(3+\\off)] \n"
            "ldr r4, [%[lut], r4, lsl #2] \n"
            "ldr r5, [%[lut], r5, lsl #2] \n"
            "ldr r6, [%[lut], r6, lsl #2] \n"
            "ldr r7, [%[lut], r7, lsl #2] \n"
            "stmia %[dst]!, {r4-r7} \n"
            ".endr \n"
            "add %[src], #16 \n"
            "subs %[groups], #1 \n"
            "bne 1b"
            : [src] "+&l"(src), [dst] "+&l"(dst), [groups] "+&r"(groups)
            : [lut] "r"(raw_symbols)
            : "r4", "r5", "r6", "r7", "cc", "memory");
        bytes &= 15;
    }
    while (bytes--) *dst++ = raw_symbols[*src++];
}

/* While a preview is active CPU0 may expand the first 128 bytes of
 * subsequent aligned packets. Each bit is written before the release of
 * rx_length. CPU1 never touches that part of the slot twice. */
static atomic_uint assist_limit, assisted;

__attribute__((section(".ramfunc.pa6")))
void pa6_assist(unsigned offset, unsigned bytes)
{
    unsigned limit = atomic_load_explicit(&assist_limit, memory_order_acquire);
    if (!limit || offset >= limit || (offset & 511) || bytes < 128 || offset + 128 > limit)
        return;
    expand_raw(pa6_ipc.rx + offset, serial_io + TX_OFFSET/4 + offset - 11, 128);
    atomic_store_explicit(&assisted, atomic_load_explicit(&assisted, memory_order_relaxed) |
                          (1U << (offset/512)), memory_order_relaxed);
}

/* A hint only. Do not issue clocks here. Normal dispatch must validate the
 * complete frame and pass exactly this loan to the raw shifter. A fragment,
 * wrap, timeout or different command uses the ordinary parser and shifter. */
__attribute__((section(".ramfunc.pa6"), noinline))
unsigned pa6_preview(const uint8_t *frame, unsigned length)
{
    if (!running || job.half != EZH_BURST_HALF || job.dir != PA6_SCAN_MASK ||
        frame[0] != 2 || frame[1] || frame[6] != 2 || frame[7] || frame[8]) return length;
    unsigned bits = frame[9] | (frame[10] << 8);
    unsigned bytes = (bits + 3U) / 4U;
    if (bytes < 1024 || bytes > 8177 || (unsigned)(frame[4] | (frame[5] << 8)) != bytes + 3 ||
        length >= bytes + 11) return length;
    const uint8_t *src = frame + 11;
    unsigned done = 0;
    atomic_store_explicit(&assisted, 0, memory_order_relaxed);
    atomic_store_explicit(&assist_limit, bytes + 11, memory_order_release);
    for (;;) {
        unsigned available = length - 11;
        unsigned next = available < bytes ? available : bytes;
        unsigned mask = atomic_load_explicit(&assisted, memory_order_relaxed);
        while (done < next) {
            unsigned offset = done + 11;
            unsigned count = 512 - (offset & 511);
            if (count > next - done) count = next - done;
            unsigned skip = !(offset & 511) && (mask & (1U << (offset/512))) ? 128U : 0U;
            expand_raw(src + done + skip, serial_io + TX_OFFSET/4 + done + skip, count - skip);
            done += count;
        }
        if (done == bytes) {
            atomic_store_explicit(&assist_limit, 0, memory_order_release);
            preview_src = src;
            preview_bytes = bytes;
            return length;
        }
        uint32_t start = probex_pal_cycles32_now();
        unsigned more;
        do {
            if (probex_usb_protocol_reset_pending() || probex_pal_cycles32_now() - start > 12000) {
                atomic_store_explicit(&assist_limit, 0, memory_order_release);
                /* Wait until any interrupted copy has stopped using TX. */
                pa6_preview_fence();
                return probex_usb_protocol_reset_pending() ? 0 : length;
            }
            more = atomic_load_explicit(&pa6_ipc.rx_length, memory_order_acquire);
        } while (more <= length);
        length = more;
    }
}

__attribute__((section(".ramfunc.pa6"), noinline))
unsigned pa6_ezh_jtag_stream(const uint8_t *src, unsigned fill, uint8_t *tdo,
                             size_t remaining, bool raw, bool first_chunk)
{
    (void)first_chunk;
    if (!running || !remaining || job.half != EZH_BURST_HALF ||
        job.dir != PA6_SCAN_MASK || (raw && !src)) return 0;
    const unsigned n = remaining > STREAM_LIMIT ? STREAM_LIMIT : remaining;
    volatile uint32_t *dst = serial_io + TX_OFFSET/4;
    drained = 0;
    if (raw && tdo && n >= 1024) {
        pa6_defer_rx(true);
        /* Unpublished BUILD buffers may be filled in place. All other
         * callers retain the guarantee of untouched output on abort. */
        pack_to = pa6_is_reply(tdo) ? tdo : packed_rx;
        drain_limit = n;
        probe_at = 512;
        drain_src = src;
    }
    /* Only read actual payload bytes. The padded final word stays
     * within the staging area. stream30 clears both lookahead bytes. */
    if (raw) {
        unsigned bytes = (n + 3U) / 4U;
        unsigned skip = src == preview_src && preview_bytes <= bytes ? preview_bytes : 0;
        expand_raw(src + skip, dst + skip, bytes - skip);
    } else if (src) {
        uint32_t tms = (fill & 2U) ? 0x04040404U : 0;
        for (unsigned i = 0; i < n; i += 8) {
            unsigned value = *src++;
            *dst++ = sequence4(value, tms);
            *dst++ = sequence4(value >> 4, tms);
        }
    } else {
        uint32_t word = (fill & 3U) * 0x02020202U;
        for (unsigned i = 0; i < n; i += 4) *dst++ = word;
    }
    bool ok = stream30(n, n == remaining);
    if (drain_src) pa6_defer_rx(false);
    drain_src = NULL;
    if (!ok) return 0;
    if (tdo) {
        unsigned i = drained;
        if (i) {
            if (pack_to == packed_rx) {
                for (unsigned j = 0; j < i/8; j += 32)
                    __builtin_memcpy(tdo + j, packed_rx + j, 32);
            }
            tdo += i/8;
        }
        const volatile uint32_t *samples = serial_io + i/4;
#pragma GCC unroll 4
        for (; i + 8 <= n; i += 8, samples += 2) *tdo++ = samples8(samples);
        if (i < n) *tdo = collect30(i, n-i, PA6_TDO);
    }
    return running && !probex_usb_protocol_reset_pending() ? n : 0;
}

#else
extern const uint32_t pa6_ezh_resume[];
enum { GPO = 8, GPI = 14 };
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

/* A periodic job swaps banks: its shorter program fits in SRAMX, so the
 * entire SRAM2 instruction area is available for a byte per TDO sample.
 * The 64-clock template ends at +0x1310. STREAM_RX is idle in this mode. */
#define PERIOD_CODE (EZH_IMAGE_BASE + 0x1800U)
_Static_assert(EZH_BURST_OFFSET + (BURST_BITS * 3 + 4) * 4 <= PERIOD_CODE - EZH_IMAGE_BASE &&
               PERIOD_CODE + (2 * EZH_PERIOD_BITS * 3 + 4 + 5) * 4 <= EZH_IMAGE_BASE + 0x8000U &&
               EZH_PERIOD_LIMIT <= sizeof(stream_code), "periodic program or RX overflow");

static unsigned stream_span(const uint8_t *src, size_t bits, bool raw)
{
    if (bits <= EZH_STREAM_BITS) return bits;
    if (bits <= EZH_PERIOD_LIMIT) {
        if (!src) return bits; /* repeat with constant TDI and TMS */
        const unsigned per_byte = raw ? 4U : 8U;
        const unsigned stride = EZH_PERIOD_BITS / per_byte;
        unsigned bytes = bits / per_byte, tail = bits % per_byte;
        /* Compare every transmitted symbol. Ignore only unused padding. */
        unsigned mask = (1U << (tail * (raw ? 2 : 1))) - 1U;
        if (tail && ((src[bytes] ^ src[bytes - stride]) & mask)) return EZH_STREAM_BITS;
        /* Start at the end to reject a final TAP transition immediately.
         * Both lanes have the same alignment. Keep loads in bounds even
         * when the USB payload starts at an odd address. */
        while (bytes > stride && ((uintptr_t)(src + bytes) & 3U)) {
            --bytes;
            if (src[bytes] != src[bytes - stride]) return EZH_STREAM_BITS;
        }
        while (bytes >= stride + 4U) {
            uint32_t a, b;
            bytes -= 4;
            memcpy(&a, src + bytes, sizeof(a));
            memcpy(&b, src + bytes - stride, sizeof(b));
            if (a != b) return EZH_STREAM_BITS;
        }
        while (bytes > stride) {
            --bytes;
            if (src[bytes] != src[bytes - stride]) return EZH_STREAM_BITS;
        }
        return bits;
    }
    return EZH_STREAM_BITS;
}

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
unsigned pa6_ezh_jtag_stream(const uint8_t *src, unsigned fill, uint8_t *tdo,
                             size_t remaining, bool raw, bool first_chunk)
{
    if (!running || !remaining || job.half != EZH_BURST_HALF ||
        job.dir != PA6_SCAN_MASK || (raw && !src)) return 0;
    /* Check the entire request once. A late mismatch must not cause
     * another comparison at every 4096-clock boundary. */
    const unsigned bits = first_chunk || remaining <= EZH_STREAM_BITS ?
                          stream_span(src, remaining, raw) : EZH_STREAM_BITS;
    const bool park = bits == remaining;
    const bool periodic = bits > EZH_STREAM_BITS;
    const unsigned period = EZH_PERIOD_BITS;
    const uint32_t program = periodic ? PERIOD_CODE : (uintptr_t)stream_code;
    const uint32_t rx = periodic ? (uintptr_t)stream_code : STREAM_RX;
    uint32_t *first = (uint32_t *)program;
    unsigned left = bits;
    if (periodic) {
        /* The first falling edge primes the pipeline. Repeat clocks
         * 1..period, then execute the exact tail and drain only once.
         * R6 no longer holds a live entry address. Restore R7 on exit. */
        unsigned groups = (bits - 1U) / period;
        /* R6 = entry + 3*4096 + 7 words. No pending DFETCH on the
         * first edge. R7 is scratch until the ARM2EZH reload below. */
        _Static_assert(EZH_PERIOD_BITS == 1024, "LSL_ADD end displacement");
        first[0] = 0x40000U | (7U << 10) | (3U << 20);
        first[1] = 0x8c000010U | (6U << 10) | (6U << 14) | (7U << 20); /* LSL_ADD */
        first[2] = 0x40006U | (6U << 10) | (6U << 14) | (28U << 20);
        first[3] = 0x40000U | (7U << 10) | ((groups - 1U) << 20);
        first += 4;
        left = 1U + period + (bits - 1U) % period;
    }

    const unsigned mask = raw ? 3U : 1U;
    const unsigned step = raw ? 2U : 1U;
    const unsigned fixed = raw ? 0U : fill & 2U;
    const uint32_t base = fall(fixed, tdo != NULL, false);
    const unsigned shift = tdo ? 24 : 21;
    const uint32_t latch = tdo ? STORE_NEXT(GPO) : 0x12U;
    uint32_t *code = first;
    const unsigned repeat = fill & 1U ? 255U : 0U;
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
        first[0] = load_pins(((first[0] >> 24) & 3U) << 1);
        first[1] = 0x12U;
    }
    /* TIGHT_LOOP occupies the otherwise empty slot between the priming
     * fall and rise. Its one-shot slot is the first rise (AN14650 §5.15). */
    if (periodic) first[1] = 0x1aU | (6U << 14) | (7U << 20);
    code[0] = tdo ? 0x4000dU | (4U << 10) | (GPI << 14) | (8U << 20) : 0x12U;
    code[1] = tdo ? STORE_NEXT(4U) : 0x12U;
    code[2] = load_pins((last << 1) | !park);
    if (periodic) {
        code[3] = 0x04U | (7U << 10) | (0x1d040U << 12); /* restore job via ARM2EZH */
        ++code;
    }
    code[3] = 0x15U | (15U << 14);             /* E_GOTO_REG(RA) */
    job.stream.rx = rx;
    job.stream.code = program;
    __DSB();
    if (!submit(EZH_STREAM, bits)) return 0;
    if (job.stream.rx != rx + (tdo ? bits : 0U)) {
        probex_board_debug_pins_emergency_disable();
        return 0;
    }
    if (tdo) {
        const volatile uint32_t *samples = (const volatile uint32_t *)rx;
        unsigned pending = bits;
        while (pending >= 8) {
            *tdo++ = gather_tdo(samples[0]) | (gather_tdo(samples[1]) << 4);
            samples += 2;
            pending -= 8;
        }
        if (pending) {
            const volatile uint8_t *tail = (const volatile uint8_t *)samples;
            unsigned value = 0;
            for (unsigned i = 0; i < pending; ++i) value |= ((tail[i] >> PA6_TDO) & 1U) << i;
            *tdo = value;
        }
    }
    return running && !probex_usb_protocol_reset_pending() ? bits : 0;
}

#endif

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
#if PROBEX_PA6_EZH_BURST
        if (job.half == EZH_BURST_HALF) continue;
#endif
        const uint32_t control = ((f.bits - 1U) << EZH_REPEAT_SHIFT) | f.flags |
                                 (park ? EZH_PARK_AFTER : 0U);
        job.fields[i] = (ezh_descriptor_t){control, (f.flags & EZH_SWD) ? f.tms : f.tdi, f.tms, 0};
    }
#if PROBEX_PA6_EZH_BURST
    if (job.half == EZH_BURST_HALF) return burst_scan(fields, count, park);
#endif
    if (!submit(park ? EZH_PARK : EZH_SCAN, clocks)) return false;
    for (unsigned i = 0; i < count; ++i) {
        if (fields[i].flags & EZH_CAPTURE)
            fields[i].rx = job.fields[i].rx >> (32U - fields[i].bits);
    }
    return true;
}
