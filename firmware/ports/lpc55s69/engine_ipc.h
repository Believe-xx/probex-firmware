// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <stdatomic.h>
#include "probex_usb.h"
#include "cdc_uart_bridge.h"
#include "swo.h"

/* One producer (CPU1 foreground), one consumer (CPU0 foreground).
 * Only the owner of command may write the arguments or results. No shared
 * read-modify-write instruction, spinning interrupt, or inter-core IRQ lock.
 * Normal SRAM is coherent on this device. */
enum pa6_command {
    IDLE, CONSUME, FLUSH, RESET_DONE, SUBMIT, ACK_ABANDONED, USB_STATS, UART_STATS, UART_RESET, SWO_REQUEST, PREVIEW_FENCE
};
typedef struct {
    atomic_uint command;
    size_t consumed;
#if PROBEX_PA6_USB_FAST
    size_t return_on_submit;
#endif
    probex_vendor_tx_slot_t *slot;
    probex_bootloader_t reboot;
    bool submitted;
    probex_usb_diagnostics_t *diagnostics;
    cdc_uart_bridge_stats_t *stats;
    struct {
        uint8_t op;
        uint32_t arg, cap;
        uint8_t *out;
        uint16_t *len;
        probex_status_t status;
    } swo;

    /* CPU0 publishes rx only when empty. It stays borrowed until CPU1
     * explicitly returns it, including across reset and reconfiguration. */
    uint8_t *rx;
    atomic_uint rx_length;
    atomic_bool tx_ready, abandoned;
} pa6_ipc_t;

extern pa6_ipc_t pa6_ipc;
#if PROBEX_PA6_EZH_30
void pa6_assist(unsigned offset, unsigned bytes);
void pa6_preview_fence(void);
#endif
void pa6_swo_service(void);
enum { PA6_SWO_MAX_BAUD = 9600000 };
