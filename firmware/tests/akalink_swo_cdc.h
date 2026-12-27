/* SPDX-License-Identifier: BSD-3-Clause
 * Hardware boundaries for the foreground and USB functions selected by
 * check_portability.sh. All events are serialized on the host. */
#pragma once
#include "probex_pal.h"
#define PROBEX_CDC_SHARED_TDI_TDO 1
static bool s_rts, s_uart_tx_dma_done, s_uart_tx_dma_fault;
static unsigned s_uart_tx_dma_length, s_uart_tx_tail, s_uart_tx_head;
static unsigned s_uart_tx_retired_bytes, s_uart_tx_enqueued_bytes, s_uart_rx_produced;
static unsigned s_line_coding_applied_sequence, s_line_coding_request_sequence;
static unsigned cdc_polls, resumes;

#define TARGET_UART_DMA 0
#define TARGET_UART_TX_DMA_CHANNEL 0
#define dma_disable_channel(dma, channel) abort()
#define dma_abort_channel(dma, channels) abort()
#define dma_clear_transfer_status(dma, channel) abort()
static bool uart_tx_dma_complete(void) { abort(); }
static void uart_apply_requested_line_coding(void) { abort(); }
static void uart_rx_dma_recover(void) { abort(); }
static bool probex_hpm_sampling_irq_active(void) { return false; }
bool probex_board_cdc_tx_ready(bool open) { return open; }

void probex_usb_cdc_out_resume(bool changed)
{
    assert(!pin && !locked && !probex_swo_owned());
    resumes += changed;
}

static void uart_tx_dma_start(void)
{
    assert(cdc_dtr && !pin && probex_usb_is_configured());
}

static bool uart_rx_to_usb(bool sliced)
{
    assert(!sliced && !pin && !halted && !probex_swo_owned());
    if (probex_usb_is_configured()) {
        assert(cdc_dtr && s_dtr && !s_uart_rx_discard_pending);
        assert(produced == s_uart_rx_consumed_bytes);
        ++cdc_polls;
    }
    return false;
}

#include "swo_cdc_foreground.inc"

enum { USB_SESSION_UNCONFIGURED, USB_SESSION_CONFIGURED, USB_SESSION_QUARANTINED };
static unsigned s_usb_session = USB_SESSION_CONFIGURED;
static bool s_configured = true, s_vendor_rx_reset_pending, s_protocol_reset_requested;
static bool s_vendor_rx_overflow, s_vendor_tx_faulted, s_vendor_out_start_failed, parked;
static probex_bootloader_t s_reboot_after_vendor_tx;
static probex_usb_diagnostics_t s_diagnostics;
static uint32_t usb_state_lock(void) { return 0; }
static void usb_state_unlock(uint32_t state) { assert(!state); }
void debug_transport_emergency_disable(void) { parked = true; }
#include "swo_usb_events.inc"
