// SPDX-License-Identifier: BSD-3-Clause
#include "board_pins.h"
#include "cdc_uart_bridge.h"
#include "probex_pal.h"
#include "probex_usb.h"
#include "fsl_iocon.h"
#include "fsl_usart.h"
#include <string.h>

enum { UART_HZ = 48000000, RX_SIZE = 2048 };
static struct cdc_line_coding coding = {115200, 0, 0, 8};
static cdc_uart_bridge_stats_t stats;
static uint8_t tx[512], rx[RX_SIZE];
static volatile unsigned tx_pos, tx_len, head, tail;
static volatile bool opened;

static bool configure(const struct cdc_line_coding *c)
{
    usart_config_t config;
    USART_GetDefaultConfig(&config);
    config.baudRate_Bps = c->dwDTERate;
    config.enableTx = config.enableRx = true;
    config.bitCountPerChar = c->bDataBits == 7 ? kUSART_7BitsPerChar : kUSART_8BitsPerChar;
    config.stopBitCount = c->bCharFormat ? kUSART_TwoStopBit : kUSART_OneStopBit;
    config.parityMode = c->bParityType == 1 ? kUSART_ParityOdd :
                        c->bParityType == 2 ? kUSART_ParityEven : kUSART_ParityDisabled;
    if (USART_Init(USART0, &config, UART_HZ) != kStatus_Success) return false;
    USART0->FIFOINTENSET = USART_FIFOINTENSET_RXLVL_MASK | USART_FIFOINTENSET_RXERR_MASK;
    if (tx_len) USART0->FIFOINTENSET = USART_FIFOINTENSET_TXLVL_MASK;
    return true;
}

void cdc_uart_bridge_init(void)
{
    if (!pa6_vcom_enabled()) return;
    CLOCK_AttachClk(kFRO_HF_DIV_to_FLEXCOMM0);
    if (!configure(&coding)) {
        ++stats.line_coding_errors;
        return;
    }
    IOCON_PinMuxSet(IOCON, 0, PA6_RX, IOCON_FUNC1 | IOCON_DIGITAL_EN | IOCON_MODE_PULLUP);
    IOCON_PinMuxSet(IOCON, 0, PA6_TX, IOCON_FUNC1 | IOCON_DIGITAL_EN);
    NVIC_SetPriority(FLEXCOMM0_IRQn, 3);
    NVIC_EnableIRQ(FLEXCOMM0_IRQn);
}

void cdc_uart_bridge_set_line_coding(const struct cdc_line_coding *c)
{
    if (!pa6_vcom_enabled() || memcmp(c, &coding, sizeof(coding)) == 0) return;
    if (c->dwDTERate < 300 || c->dwDTERate > 3000000 || c->bDataBits < 7 || c->bDataBits > 8 ||
        (c->bCharFormat != 0 && c->bCharFormat != 2) || c->bParityType > 2) {
        ++stats.line_coding_errors;
        return;
    }
    uint32_t irq = probex_pal_irq_lock();
    if (configure(c)) coding = *c;
    else {
        ++stats.line_coding_errors;
        (void)configure(&coding);
    }
    probex_pal_irq_unlock(irq);
}

void cdc_uart_bridge_get_line_coding(struct cdc_line_coding *out) { *out = coding; }
void cdc_uart_bridge_set_rts(bool enabled) { (void)enabled; }
bool cdc_uart_bridge_is_open(void) { return opened; }

void cdc_uart_bridge_get_stats(cdc_uart_bridge_stats_t *out)
{
    uint32_t irq = probex_pal_irq_lock();
    *out = stats;
    probex_pal_irq_unlock(irq);
}

void cdc_uart_bridge_reset(void)
{
    uint32_t irq = probex_pal_irq_lock();
    opened = false;
    tx_len = tx_pos = head = tail = 0;
    if (pa6_vcom_enabled()) {
        USART0->FIFOINTENCLR = USART_FIFOINTENCLR_TXLVL_MASK;
        USART0->FIFOCFG |= USART_FIFOCFG_EMPTYTX_MASK | USART_FIFOCFG_EMPTYRX_MASK;
    }
    probex_pal_irq_unlock(irq);
}

void cdc_uart_bridge_set_dtr(bool enabled)
{
    if (!enabled) cdc_uart_bridge_reset();
    else opened = pa6_vcom_enabled();
}

bool cdc_uart_bridge_usb_out(const uint8_t *data, size_t length)
{
    if (!opened || !length) return true;
    if (tx_len || length > sizeof(tx)) {
        ++stats.usb_out_backpressure_events;
        return false;
    }
    memcpy(tx, data, length);
    tx_pos = 0;
    tx_len = length;
    USART0->FIFOINTENSET = USART_FIFOINTENSET_TXLVL_MASK;
    return true;
}

/* Drain the hardware FIFO even during a long debug transaction. USB and
 * FLEXCOMM interrupts use equal priority so neither can reset the other's state. */
void FLEXCOMM0_IRQHandler(void)
{
    if (USART0->FIFOSTAT & USART_FIFOSTAT_RXERR_MASK) {
        USART0->FIFOSTAT = USART_FIFOSTAT_RXERR_MASK;
        ++stats.uart_rx_overrun_errors;
    }
    while (USART0->FIFOSTAT & USART_FIFOSTAT_RXNOTEMPTY_MASK) {
        uint32_t word = USART0->FIFORD;
        if (word & USART_FIFORD_FRAMERR_MASK) ++stats.uart_rx_framing_errors;
        if (word & USART_FIFORD_PARITYERR_MASK) ++stats.uart_rx_parity_errors;
        if (!opened || head - tail >= RX_SIZE) ++stats.uart_rx_dropped_bytes;
        else {
            rx[head % RX_SIZE] = (uint8_t)word;
            ++head;
        }
    }
    while (tx_len && (USART0->FIFOSTAT & USART_FIFOSTAT_TXNOTFULL_MASK)) {
        USART0->FIFOWR = tx[tx_pos++];
        --tx_len;
        ++stats.usb_to_uart_bytes;
    }
    if (!tx_len) USART0->FIFOINTENCLR = USART_FIFOINTENCLR_TXLVL_MASK;
    __DSB();
}

void cdc_uart_bridge_poll(void (*sample_poll)(bool))
{
    probex_usb_cdc_out_resume(!tx_len);
    if (sample_poll) sample_poll(false);
    if (head == tail) return;
    uint32_t irq = probex_pal_irq_lock();
    unsigned pos = tail % RX_SIZE;
    unsigned count = MIN(head - tail, RX_SIZE - pos);
    count = MIN(count, PROBER_USB_CDC_IN_BATCH_BYTES);
    if (count && opened && probex_usb_cdc_submit(rx + pos, count)) {
        tail += count;
        stats.uart_to_usb_bytes += count;
    }
    probex_pal_irq_unlock(irq);
}
