/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Interrupt-assisted ring-buffer CDC-ACM <-> AG32 UART0 bridge.
 *
 * - TX ring (1024 B) accommodates full 512 B USB CDC_OUT_BUFFER_SIZE bursts
 *   without permanently stalling ChipIdea multi-packet OUT DMA.
 * - RX ring (1024 B) is filled by UART0_isr (below USB0_IRQn priority) so
 *   high-baud target UART logs (up to 3 Mbps) do not overrun the 16-byte PL011
 *   FIFO while the CPU services 20 MHz SWD/JTAG debug transfers.
 */
#include "cdc_uart_bridge.h"

#include "interrupt.h"
#include "probex_pal.h"
#include "probex_usb.h"
#include "system.h"
#include "uart.h"

#include <string.h>

#define AG32_CDC_UART_DEV     UART0
#define AG32_CDC_UART_MASK    APB_MASK_UART0
#define AG32_CDC_UART_IRQ     UART0_IRQn
#define AG32_CDC_TX_RING_SIZE 1024U
#define AG32_CDC_TX_RING_MASK (AG32_CDC_TX_RING_SIZE - 1U)
#define AG32_CDC_RX_RING_SIZE 1024U
#define AG32_CDC_RX_RING_MASK (AG32_CDC_RX_RING_SIZE - 1U)
#define AG32_CDC_USB_IN_CHUNK 64U

static struct cdc_line_coding s_coding = { 115200U, 0U, 0U, 8U };
static cdc_uart_bridge_stats_t s_stats;
static volatile bool s_dtr;
static volatile bool s_rx_active;

static uint8_t           s_tx_ring[AG32_CDC_TX_RING_SIZE];
static volatile uint32_t s_tx_head;
static volatile uint32_t s_tx_tail;

static uint8_t           s_rx_ring[AG32_CDC_RX_RING_SIZE];
static volatile uint32_t s_rx_head;
static volatile uint32_t s_rx_tail;

static uint8_t           s_usb_in_chunk[AG32_CDC_USB_IN_CHUNK];

static inline uint32_t tx_ring_used(void)
{
    return (s_tx_head - s_tx_tail) & AG32_CDC_TX_RING_MASK;
}

static inline uint32_t tx_ring_free(void)
{
    return (AG32_CDC_TX_RING_SIZE - 1U) - tx_ring_used();
}

static inline uint32_t rx_ring_used(void)
{
    return (s_rx_head - s_rx_tail) & AG32_CDC_RX_RING_MASK;
}

static void drain_uart_rx_fifo_locked(void)
{
    if ((AG32_CDC_UART_DEV->RSR_ECR & 0x0FU) != 0U) {
        UART_ClearErrors(AG32_CDC_UART_DEV);
    }
    while (!UART_IsRxFifoEmpty(AG32_CDC_UART_DEV)) {
        const uint32_t dr = AG32_CDC_UART_DEV->DR;
        if ((dr & 0x0F00U) != 0U) {
            UART_ClearErrors(AG32_CDC_UART_DEV);
        }
        if (!s_rx_active) {
            ++s_stats.uart_rx_dropped_bytes;
            continue;
        }
        const uint32_t next_head = (s_rx_head + 1U) & AG32_CDC_RX_RING_MASK;
        if (next_head == s_rx_tail) {
            ++s_stats.uart_rx_dropped_bytes;
        } else {
            s_rx_ring[s_rx_head] = (uint8_t)(dr & 0xFFU);
            s_rx_head = next_head;
        }
    }
}

void UART0_isr(void)
{
    AG32_CDC_UART_DEV->ICR = UART_INT_RX | UART_INT_RT | UART_INT_OE | UART_INT_FE | UART_INT_PE | UART_INT_BE;
    drain_uart_rx_fifo_locked();
}

static void apply_uart_config(const struct cdc_line_coding *cfg)
{
    UART_LCR_DataBitsTypeDef db = UART_LCR_DATABITS_8;
    if (cfg->bDataBits == 5U) {
        db = UART_LCR_DATABITS_5;
    } else if (cfg->bDataBits == 6U) {
        db = UART_LCR_DATABITS_6;
    } else if (cfg->bDataBits == 7U) {
        db = UART_LCR_DATABITS_7;
    }
    UART_LCR_StopBitsTypeDef sb = (cfg->bCharFormat == 2U) ? UART_LCR_STOPBITS_2 : UART_LCR_STOPBITS_1;
    UART_LCR_ParityTypeDef par = UART_LCR_PARITY_NONE;
    if (cfg->bParityType == 1U) {
        par = UART_LCR_PARITY_ODD;
    } else if (cfg->bParityType == 2U) {
        par = UART_LCR_PARITY_EVEN;
    }

    const uint32_t irq = probex_pal_irq_lock();
    UART_Init(AG32_CDC_UART_DEV, cfg->dwDTERate, db, sb, par, UART_LCR_FIFO_16);
    UART_ClearErrors(AG32_CDC_UART_DEV);
    while (!UART_IsRxFifoEmpty(AG32_CDC_UART_DEV)) {
        (void)AG32_CDC_UART_DEV->DR;
    }
    UART_SetRxIntFifoLevel(AG32_CDC_UART_DEV, UART_INT_FIFO_1_4TH);
    UART_ClearInt(AG32_CDC_UART_DEV, UART_INT_ALL);
    UART_EnableInt(AG32_CDC_UART_DEV, UART_INT_RX | UART_INT_RT);
    INT_EnableIRQ(AG32_CDC_UART_IRQ, PLIC_MAX_PRIORITY - 1U);
    probex_pal_irq_unlock(irq);
}

void cdc_uart_bridge_init(void)
{
    SYS_EnableAPBClock(AG32_CDC_UART_MASK);
    memset(&s_stats, 0, sizeof(s_stats));
    s_dtr       = false;
    s_rx_active = false;
    s_tx_head   = 0U;
    s_tx_tail   = 0U;
    s_rx_head   = 0U;
    s_rx_tail   = 0U;
    apply_uart_config(&s_coding);
}

void cdc_uart_bridge_set_line_coding(const struct cdc_line_coding *coding)
{
    if (coding == NULL || coding->dwDTERate < 300U || coding->dwDTERate > 3000000U ||
        coding->bDataBits < 5U || coding->bDataBits > 8U ||
        (coding->bCharFormat != 0U && coding->bCharFormat != 2U) || coding->bParityType > 2U) {
        ++s_stats.line_coding_errors;
        return;
    }
    s_coding = *coding;
    apply_uart_config(&s_coding);
    /* Enable RX forwarding on SET_LINE_CODING so ordinary serial terminals
     * that leave DTR unchecked by default (SSCOM/XCOM/VOFA+) work out of the box. */
    s_rx_active = true;
}

void cdc_uart_bridge_get_line_coding(struct cdc_line_coding *out)
{
    if (out != NULL) {
        *out = s_coding;
    }
}

void cdc_uart_bridge_set_dtr(bool enabled)
{
    const uint32_t irq = probex_pal_irq_lock();
    const bool was_dtr = s_dtr;
    s_dtr = enabled;
    if (enabled) {
        s_rx_active = true;
    } else if (was_dtr) {
        /* DTR falling edge (1 -> 0): DTR-aware terminal closed the port. */
        s_rx_active = false;
        s_rx_head   = 0U;
        s_rx_tail   = 0U;
    }
    probex_pal_irq_unlock(irq);
}

void cdc_uart_bridge_set_rts(bool enabled)
{
    (void)enabled;
}

bool cdc_uart_bridge_is_open(void)
{
    return s_rx_active;
}

void cdc_uart_bridge_get_stats(cdc_uart_bridge_stats_t *out)
{
    if (out != NULL) {
        *out = s_stats;
    }
}

void cdc_uart_bridge_reset(void)
{
    const uint32_t irq = probex_pal_irq_lock();
    s_dtr       = false;
    s_rx_active = false;
    s_tx_head   = 0U;
    s_tx_tail   = 0U;
    s_rx_head   = 0U;
    s_rx_tail   = 0U;
    probex_pal_irq_unlock(irq);
}

bool cdc_uart_bridge_usb_out(const uint8_t *data, size_t len)
{
    if (data == NULL || len == 0U) {
        return true;
    }
    const uint32_t irq = probex_pal_irq_lock();
    if (len > tx_ring_free()) {
        ++s_stats.usb_out_backpressure_events;
        probex_pal_irq_unlock(irq);
        return false;
    }
    uint32_t head = s_tx_head;
    for (size_t i = 0U; i < len; ++i) {
        s_tx_ring[head] = data[i];
        head = (head + 1U) & AG32_CDC_TX_RING_MASK;
    }
    s_tx_head = head;
    /* Kick TX FIFO immediately so latency stays low even before the next poll. */
    while (s_tx_tail != s_tx_head && !UART_IsTxFifoFull(AG32_CDC_UART_DEV)) {
        AG32_CDC_UART_DEV->DR = s_tx_ring[s_tx_tail];
        s_tx_tail = (s_tx_tail + 1U) & AG32_CDC_TX_RING_MASK;
        ++s_stats.usb_to_uart_bytes;
    }
    probex_pal_irq_unlock(irq);
    return true;
}

void cdc_uart_bridge_poll(void (*sample_poll)(bool))
{
    uint32_t irq = probex_pal_irq_lock();
    bool freed = false;
    while (s_tx_tail != s_tx_head && !UART_IsTxFifoFull(AG32_CDC_UART_DEV)) {
        AG32_CDC_UART_DEV->DR = s_tx_ring[s_tx_tail];
        s_tx_tail = (s_tx_tail + 1U) & AG32_CDC_TX_RING_MASK;
        ++s_stats.usb_to_uart_bytes;
        freed = true;
    }
    probex_pal_irq_unlock(irq);

    probex_usb_cdc_out_resume(freed);
    if (sample_poll != NULL) {
        sample_poll(false);
    }

    irq = probex_pal_irq_lock();
    drain_uart_rx_fifo_locked();
    const uint32_t avail = rx_ring_used();
    if (avail > 0U && probex_usb_cdc_tx_ready()) {
        const uint32_t chunk = (avail > AG32_CDC_USB_IN_CHUNK) ? AG32_CDC_USB_IN_CHUNK : avail;
        uint32_t tail = s_rx_tail;
        for (uint32_t i = 0U; i < chunk; ++i) {
            s_usb_in_chunk[i] = s_rx_ring[tail];
            tail = (tail + 1U) & AG32_CDC_RX_RING_MASK;
        }
        if (probex_usb_cdc_submit(s_usb_in_chunk, chunk)) {
            s_rx_tail = tail;
            s_stats.uart_to_usb_bytes += chunk;
        }
    }
    probex_pal_irq_unlock(irq);
}
