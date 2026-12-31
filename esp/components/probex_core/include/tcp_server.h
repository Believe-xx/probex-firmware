// SPDX-License-Identifier: BSD-3-Clause
/**
 * @file
 * @brief Single-client raw lwIP server for ProbeX frames.
 */
#pragma once
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "probex_vendor_tx_slots.h"

bool probex_tcp_listen(void);
void probex_tcp_progress(bool link_up);
bool probex_tcp_active(void);
bool probex_tcp_usb_rx_blocked(void);
bool probex_tcp_sending(void);
bool probex_tcp_reset_pending(void);
const atomic_bool *probex_tcp_reset_flag(void);
const volatile bool *probex_tcp_reset_guard_ptr(void);
bool probex_tcp_take_reset(void);
size_t probex_tcp_rx_peek(uint8_t **data);
void probex_tcp_rx_consume(size_t n);
void probex_tcp_rx_flush(void);
bool probex_tcp_tx_ready(void);
bool probex_tcp_tx_drained(void);
bool probex_tcp_submit_slot(probex_vendor_tx_slot_t *slot, probex_bootloader_t reboot);
