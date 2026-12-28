// SPDX-License-Identifier: BSD-3-Clause
#include "scan_profile.h"
#include "debug_client.h"
#include "engine_ipc.h"
#include "board_pins.h"
#include "board_hal.h"

/* A synchronous handoff is needed only at buffer ownership changes and
 * for diagnostics. No work here runs on the per-bit or idle polling path.
 * If CPU0 stops servicing requests the hardware watchdog resets both cores. */
#if PROBEX_PA6_USB_FAST
__attribute__((section(".ramfunc.pa6")))
#endif
static __attribute__((noinline)) void request(enum pa6_command operation)
{
    atomic_store_explicit(&pa6_ipc.command, operation, memory_order_release);
    while (atomic_load_explicit(&pa6_ipc.command, memory_order_acquire) != IDLE) {}
}

#if PROBEX_PA6_EZH_30
void pa6_preview_fence(void)
{
    request(PREVIEW_FENCE);
}
#endif

#if PROBEX_PA6_EZH_30
/* A large raw frame remains borrowed until the reply is committed, or
 * until the very next peek if dispatch produced no immediate reply. */
static bool previewed;
#endif
#if PROBEX_PA6_USB_FAST
static size_t pending_return;
#define PA6_CLIENT_CODE __attribute__((section(".ramfunc.pa6")))
#else
#define PA6_CLIENT_CODE
#endif

PA6_CLIENT_CODE size_t pa6_rx_peek(uint8_t **data)
{
#if PROBEX_PA6_USB_FAST
    if (pending_return) {
        pa6_ipc.consumed = pending_return;
        pending_return = 0;
        request(CONSUME);
    }
#endif
    unsigned n = atomic_load_explicit(&pa6_ipc.rx_length, memory_order_acquire);
    if (probex_usb_protocol_reset_pending()) n = 0;
#if PROBEX_PA6_EZH_30
    previewed = false;
    if (n >= 11 && n < 8188 && data) {
        unsigned span = pa6_preview(pa6_ipc.rx, n);
        previewed = span > n;
        n = span;
    }
#endif
    if (n) PATH_MARK(peek);
    if (data) *data = n ? pa6_ipc.rx : NULL;
    return n;
}

PA6_CLIENT_CODE void pa6_rx_consume(size_t n)
{
#if PROBEX_PA6_EZH_PROFILE
    uint32_t now = probex_pal_cycles32_now();
    pa6_path.parse_ticks += now - pa6_path.peek;
#endif
#if PROBEX_PA6_EZH_30
    pa6_discard_preview();
    if (previewed) {
        pending_return = n;
        previewed = false;
        return;
    }
#elif PROBEX_PA6_FAST_GPIO
    /* Merge the return of an entire loan with the response. A fragmented
     * request returns it at the next peek, before reading any more data. */
    if (n && n == atomic_load_explicit(&pa6_ipc.rx_length, memory_order_acquire)) {
        pending_return = n;
        return;
    }
#endif
    pa6_ipc.consumed = n;
    request(CONSUME);
#if PROBEX_PA6_EZH_PROFILE
    pa6_path.consume_ticks += probex_pal_cycles32_now() - now;
#endif
}

/* The engine calls reset_session_state() and then rx_flush(). Keep the
 * reset guard asserted until the latter, so CPU0 cannot recycle live RX. */
static bool resetting;
bool pa6_take_reset(void)
{
    resetting = probex_usb_protocol_reset_pending();
    return resetting;
}

void pa6_rx_flush(void)
{
#if PROBEX_PA6_EZH_30
    pa6_discard_preview();
    previewed = false;
#endif
#if PROBEX_PA6_USB_FAST
    pending_return = 0;
#endif
    request(resetting ? RESET_DONE : FLUSH);
    resetting = false;
}

PA6_CLIENT_CODE bool pa6_tx_ready(void)
{
    return atomic_load(&pa6_ipc.tx_ready) && !probex_usb_protocol_reset_pending();
}

PA6_CLIENT_CODE bool pa6_tx_submit(probex_vendor_tx_slot_t *slot, probex_bootloader_t reboot)
{
#if PROBEX_PA6_USB_FAST
    pa6_ipc.return_on_submit = pending_return;
    pending_return = 0;
#endif
    PATH_MARK(submit);
    pa6_ipc.slot = slot;
    pa6_ipc.reboot = reboot;
    request(SUBMIT);
    return pa6_ipc.submitted;
}

bool pa6_take_abandoned(void)
{
    if (!atomic_load(&pa6_ipc.abandoned)) return false;
    request(ACK_ABANDONED);
    return true;
}

void pa6_usb_diagnostics(probex_usb_diagnostics_t *out)
{
    pa6_ipc.diagnostics = out;
    request(USB_STATS);
}

void pa6_uart_stats(cdc_uart_bridge_stats_t *out)
{
    pa6_ipc.stats = out;
    request(UART_STATS);
}

void pa6_uart_reset(void) { request(UART_RESET); }

/* Single-core targets yield to these services during long transactions.
 * Here CPU0 already services both continuously. */
void pa6_usb_yield(void) {}
void pa6_uart_yield(void (*sample_poll)(bool)) { (void)sample_poll; }

/* SWO borrows the same reply buffer as a debug command. No additional
 * SRAM copy, and CPU0 never has to stop CPU1 to publish DMA progress. */

static uint32_t swo_id;

probex_status_t probex_swo_command(uint8_t op, uint32_t arg, uint8_t *out, uint32_t cap, uint16_t *len)
{
    if (!probex_board_debug_gpio_available()) return PROBER_STATUS_UNAVAILABLE;
    if (op > SWO_RELEASE) return PROBER_STATUS_INVALID_ARGUMENT;
    if (cap <= SWO_HEADER) return PROBER_STATUS_OVERFLOW;
    if (op == SWO_START) {
        if (swo_id) return PROBER_STATUS_BUSY;
        if (arg < 10000U || arg > PA6_SWO_MAX_BAUD) return PROBER_STATUS_INVALID_ARGUMENT;
        if (!pa6_swo_mux(true)) return PROBER_STATUS_RESOURCE_CONFLICT;
    } else if (op != SWO_CAPS && (!swo_id || arg != swo_id)) {
        return PROBER_STATUS_INVALID_STATE;
    }
    pa6_ipc.swo.op = op;
    pa6_ipc.swo.arg = arg;
    pa6_ipc.swo.out = out;
    pa6_ipc.swo.cap = cap;
    pa6_ipc.swo.len = len;
    request(SWO_REQUEST);
    probex_status_t rc = pa6_ipc.swo.status;
    if (op == SWO_START && rc == PROBER_STATUS_OK) swo_id = probex_load_le32(out + 4);
    if (op == SWO_RELEASE || (op == SWO_START && rc != PROBER_STATUS_OK)) {
        swo_id = 0;
        if (!pa6_swo_mux(false)) return PROBER_STATUS_IO_FAULT;
    }
    return rc;
}

void probex_swo_reset(void)
{
    if (swo_id) {
        uint8_t out[SWO_HEADER + 1];
        uint16_t len;
        (void)probex_swo_command(SWO_RELEASE, swo_id, out, sizeof(out), &len);
    }
}
