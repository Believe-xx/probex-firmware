// SPDX-License-Identifier: BSD-3-Clause
#pragma once

/* Included before the regular API declarations in CPU1 translation units.
 * Reset guards remain direct atomic loads, even inside a scan. */
#define probex_usb_vendor_rx_peek             pa6_rx_peek
#define probex_usb_vendor_rx_consume          pa6_rx_consume
#define probex_usb_vendor_rx_flush            pa6_rx_flush
#define probex_usb_vendor_tx_ready            pa6_tx_ready
#define probex_usb_vendor_submit_slot         pa6_tx_submit
#define probex_usb_take_protocol_reset_request pa6_take_reset
#define probex_usb_take_vendor_tx_abandoned   pa6_take_abandoned
#define probex_usb_get_diagnostics            pa6_usb_diagnostics
#define cdc_uart_bridge_get_stats             pa6_uart_stats
#define cdc_uart_bridge_reset                 pa6_uart_reset
#define probex_usb_poll_during_transfer       pa6_usb_yield
#define cdc_uart_bridge_poll                  pa6_uart_yield
