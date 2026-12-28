// SPDX-License-Identifier: BSD-3-Clause
#include "board_pins.h"
#include "cdc_uart_bridge.h"
#include "probex_pal.h"
#include "probex_usb.h"
#include "pa6_dma.h"
#include "fsl_iocon.h"
#include "fsl_usart.h"
#include <string.h>


/* FC0 uses two dedicated DMA0 channels.
 * USB owns its own endpoint memory. Queue one OUT packet behind TX;
 * RX keeps four half-kilobyte blocks for USB scheduling jitter. */
enum { UART_HZ = 48000000, BLOCK = 512, RX_SIZE = 4 * BLOCK,
       RX = 4, TX = 5, RM = 1U << RX, TM = 1U << TX, BOTH = RM | TM };
#define COMMON DMA0->COMMON[0]
#define CHANNEL(n) DMA0->CHANNEL[n]
static dma_descriptor_t rx_links[RX_SIZE / BLOCK] __attribute__((aligned(16)));
static struct cdc_line_coding coding = {115200, 0, 0, 8};
static cdc_uart_bridge_stats_t stats;
static uint8_t tx[2][BLOCK], rx[RX_SIZE];
static uint16_t lengths[2];
static volatile unsigned first, queued, rx_completed;
static unsigned tail;
static uint32_t last_submit;
static volatile bool opened, fault;

static uint32_t marker(unsigned pos)
{
    return pos & BLOCK ? DMA_CHANNEL_XFERCFG_SETINTB_MASK : DMA_CHANNEL_XFERCFG_SETINTA_MASK;
}

static void trigger(unsigned channel)
{
    __DSB();
    CHANNEL(channel).XFERCFG = pa6_dma_table[channel].xfercfg;
    COMMON.ENABLESET = 1U << channel;
    CHANNEL(channel).XFERCFG |= DMA_CHANNEL_XFERCFG_SWTRIG_MASK;
}

static void send(void)
{
    unsigned n = lengths[first];
    pa6_dma_table[TX] = (dma_descriptor_t){
        .xfercfg = DMA_CHANNEL_XFERCFG_CFGVALID_MASK | DMA_CHANNEL_XFERCFG_SETINTA_MASK |
                   DMA_CHANNEL_XFERCFG_SRCINC(1U) | DMA_CHANNEL_XFERCFG_XFERCOUNT(n - 1),
        .srcEndAddr = &tx[first][n - 1],
        .dstEndAddr = (void *)&USART0->FIFOWR
    };
    trigger(TX);
}

void pa6_cdc_dma_irq(void)
{
    uint32_t a = COMMON.INTA & BOTH, b = COMMON.INTB & BOTH;
    if (a) COMMON.INTA = a;
    if (b) COMMON.INTB = b;
    uint32_t errors = COMMON.ERRINT & BOTH;
    if (errors || ((rx_completed & BLOCK ? a : b) & RM)) {
        if (errors & TM) ++stats.dma_tx_errors;
        if ((errors & RM) || ((rx_completed & BLOCK ? a : b) & RM)) ++stats.dma_rx_errors;
        COMMON.INTENCLR = BOTH;
        COMMON.ENABLECLR = BOTH;
        COMMON.ERRINT = BOTH;
        fault = true;
    } else {
        if ((a | b) & RM) rx_completed += BLOCK;
        if ((a & TM) && queued) {
            stats.usb_to_uart_bytes += lengths[first];
            first ^= 1;
            if (--queued) send();
        }
    }
    __DSB();
}

/* Called under the bridge lock or during startup. Leave FC3 active. */
static void stop_dma(void)
{
    USART0->FIFOCFG &= ~(USART_FIFOCFG_DMATX_MASK | USART_FIFOCFG_DMARX_MASK);
    COMMON.ENABLECLR = BOTH;
    for (unsigned i = 0; i < 1024 && (COMMON.BUSY & BOTH); ++i) {}
    COMMON.INTENCLR = BOTH;
    if (COMMON.BUSY & BOTH) {
        fault = true;
        return;
    }
    COMMON.ABORT = BOTH;
    COMMON.INTA = BOTH;
    COMMON.INTB = BOTH;
    COMMON.ERRINT = BOTH;
    queued = first = rx_completed = tail = 0;
    fault = false;
    USART0->FIFOCFG |= USART_FIFOCFG_EMPTYTX_MASK | USART_FIFOCFG_EMPTYRX_MASK;
}

static void start_dma(void)
{
    if (fault) return;
    CHANNEL(RX).CFG = DMA_CHANNEL_CFG_PERIPHREQEN_MASK;
    CHANNEL(TX).CFG = DMA_CHANNEL_CFG_PERIPHREQEN_MASK;
    COMMON.INTENSET = BOTH;
    pa6_dma_table[RX] = rx_links[0];
    trigger(RX);
    USART0->FIFOCFG |= USART_FIFOCFG_DMATX_MASK | USART_FIFOCFG_DMARX_MASK;
    last_submit = probex_pal_cycles32_now();
}

static bool configure(const struct cdc_line_coding *c)
{
    usart_config_t config;
    USART_GetDefaultConfig(&config);
    config.txWatermark = kUSART_TxFifo4;
    config.baudRate_Bps = c->dwDTERate;
    config.enableTx = config.enableRx = true;
    config.bitCountPerChar = c->bDataBits == 7 ? kUSART_7BitsPerChar : kUSART_8BitsPerChar;
    config.stopBitCount = c->bCharFormat ? kUSART_TwoStopBit : kUSART_OneStopBit;
    config.parityMode = c->bParityType == 1 ? kUSART_ParityOdd :
                        c->bParityType == 2 ? kUSART_ParityEven : kUSART_ParityDisabled;
    if (USART_Init(USART0, &config, UART_HZ) != kStatus_Success) return false;
    return true;
}

void cdc_uart_bridge_init(void)
{
    pa6_dma_init();
    if (!pa6_vcom_enabled()) return;
    CLOCK_AttachClk(kFRO_HF_DIV_to_FLEXCOMM0);
    if (!configure(&coding)) {
        ++stats.line_coding_errors;
        return;
    }
    IOCON_PinMuxSet(IOCON, 0, PA6_RX, IOCON_FUNC1 | IOCON_DIGITAL_EN | IOCON_MODE_PULLUP);
    IOCON_PinMuxSet(IOCON, 0, PA6_TX, IOCON_FUNC1 | IOCON_DIGITAL_EN);
    INPUTMUX->DMA0_REQ_ENA_SET = BOTH;
    stop_dma();
    for (unsigned i = 0; i < RX_SIZE / BLOCK; ++i) {
        rx_links[i] = (dma_descriptor_t){
            .xfercfg = DMA_CHANNEL_XFERCFG_CFGVALID_MASK | DMA_CHANNEL_XFERCFG_RELOAD_MASK |
                       DMA_CHANNEL_XFERCFG_DSTINC(1U) | DMA_CHANNEL_XFERCFG_XFERCOUNT(BLOCK - 1) |
                       marker(i * BLOCK),
            .srcEndAddr = (void *)&USART0->FIFORD,
            .dstEndAddr = &rx[(i + 1) * BLOCK - 1],
            .linkToNextDesc = &rx_links[(i + 1) % (RX_SIZE / BLOCK)]
        };
    }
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
    stop_dma();
    if (configure(c)) coding = *c;
    else {
        ++stats.line_coding_errors;
        (void)configure(&coding);
    }
    if (opened) start_dma();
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
    if (pa6_vcom_enabled()) stop_dma();
    probex_pal_irq_unlock(irq);
}

void cdc_uart_bridge_set_dtr(bool enabled)
{
    if (!enabled) cdc_uart_bridge_reset();
    else if (pa6_vcom_enabled()) {
        uint32_t irq = probex_pal_irq_lock();
        if (!opened) {
            stop_dma();
            start_dma();
            opened = true;
        }
        probex_pal_irq_unlock(irq);
    }
}

bool cdc_uart_bridge_usb_out(const uint8_t *data, size_t length)
{
    uint32_t irq = probex_pal_irq_lock();
    bool accepted = true;
    if (opened && length) {
        if (queued == 2 || length > BLOCK || fault) {
            ++stats.usb_out_backpressure_events;
            accepted = false;
        } else {
            unsigned slot = (first + queued) & 1;
            memcpy(tx[slot], data, length);
            lengths[slot] = length;
            ++queued;
            if (queued == 1) send();
        }
    }
    probex_pal_irq_unlock(irq);
    return accepted;
}

/* IRQ masked. Defer a snapshot across a reload until its marker is serviced. */
static void drain(void)
{
    uint32_t errors = USART0->STAT & (USART_STAT_FRAMERRINT_MASK | USART_STAT_PARITYERRINT_MASK);
    if (errors) {
        USART0->STAT = errors;
        if (errors & USART_STAT_FRAMERRINT_MASK) ++stats.uart_rx_framing_errors;
        if (errors & USART_STAT_PARITYERRINT_MASK) ++stats.uart_rx_parity_errors;
    }
    if (USART0->FIFOSTAT & USART_FIFOSTAT_RXERR_MASK) {
        USART0->FIFOSTAT = USART_FIFOSTAT_RXERR_MASK;
        ++stats.uart_rx_overrun_errors;
    }
    unsigned base = rx_completed;
    uint32_t cfg = CHANNEL(RX).XFERCFG;
    if ((COMMON.INTA | COMMON.INTB) & RM) return;
    unsigned left = ((cfg & DMA_CHANNEL_XFERCFG_XFERCOUNT_MASK) >>
                     DMA_CHANNEL_XFERCFG_XFERCOUNT_SHIFT) + 1;
    if (left == 1024 && (cfg & marker(base - BLOCK))) left = BLOCK;
    else if (!(cfg & marker(base)) || left > BLOCK) return;
    __DMB();
    unsigned available = base + BLOCK - left - tail;
    if (!available) return;
    /* Leave a whole block of space for DMA during the USB copy. */
    if (available > RX_SIZE - BLOCK) {
        unsigned lost = available - (RX_SIZE - BLOCK);
        stats.uart_rx_dropped_bytes += lost;
        tail += lost;
        available -= lost;
    }
    uint32_t now = probex_pal_cycles32_now();
    if (available < 256 && now - last_submit < SystemCoreClock / 2000U) return;
    unsigned pos = tail % RX_SIZE;
    unsigned count = MIN(available, RX_SIZE - pos);
    count = MIN(count, PROBER_USB_CDC_IN_BATCH_BYTES);
    if (probex_usb_cdc_submit(rx + pos, count)) {
        tail += count;
        stats.uart_to_usb_bytes += count;
        last_submit = now;
    }
}

void cdc_uart_bridge_poll(void (*sample_poll)(bool))
{
    probex_usb_cdc_out_resume(queued < 2);
    if (sample_poll) sample_poll(false);
    if (!opened) return;
    /* Bound idle peripheral reads while CPU1 is sampling SWD. */
    static unsigned phase;
    if (++phase & 15U) return;
    uint32_t irq = probex_pal_irq_lock();
    if (opened && fault) {
        stop_dma();
        start_dma();
    }
    if (opened && !fault) drain();
    probex_pal_irq_unlock(irq);
}
