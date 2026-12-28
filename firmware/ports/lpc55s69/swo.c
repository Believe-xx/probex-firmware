// SPDX-License-Identifier: BSD-3-Clause
/* PA6 J6-6, asynchronous NRZ 8N1. CPU0 owns FC3 and DMA0. FC0 shares
 * the interrupt but has separate descriptors and completion state. */
#include "engine_ipc.h"
#include "probex_pal.h"
#include "pa6_dma.h"
#include "fsl_reset.h"
#include "fsl_usart.h"

enum { FC_HZ = 48000000, RX = 8, MASK = 1U << RX, BLOCK = 512, SIZE = 32768 };
#define COMMON DMA0->COMMON[0]
#define CH DMA0->CHANNEL[RX]
dma_descriptor_t pa6_dma_table[FSL_FEATURE_DMA_NUMBER_OF_CHANNELS]
    __attribute__((aligned(FSL_FEATURE_DMA_DESCRIPTOR_ALIGN_SIZE)));
static dma_descriptor_t links[SIZE / BLOCK] __attribute__((aligned(16)));
static uint8_t ring[SIZE];
static swo_capture_t capture;
static volatile uint32_t consumed;
static volatile uint32_t completed;
static volatile bool dma_fault, lapped;
_Static_assert(SIZE % (2 * BLOCK) == 0 && !(SIZE & (SIZE - 1)) && BLOCK < 1024,
               "DMA needs alternating markers and an unambiguous terminal count");

void pa6_dma_init(void)
{
    /* Preserve the CPU1 GPIO sampling window under simultaneous FC0 and FC3 DMA. */
    SYSCON->AHBMATPRIO |= SYSCON_AHBMATPRIO_PRI_CPU1_CBUS(3) | SYSCON_AHBMATPRIO_PRI_CPU1_SBUS(3);
    CLOCK_EnableClock(kCLOCK_InputMux);
    CLOCK_EnableClock(kCLOCK_Dma0);
    RESET_PeripheralReset(kDMA0_RST_SHIFT_RSTn);
    DMA0->SRAMBASE = (uintptr_t)pa6_dma_table;
    DMA0->CTRL = DMA_CTRL_ENABLE_MASK;
    NVIC_ClearPendingIRQ(DMA0_IRQn);
    NVIC_SetPriority(DMA0_IRQn, 3);
    NVIC_EnableIRQ(DMA0_IRQn);
}

static uint32_t marker(uint32_t offset)
{
    return offset & BLOCK ? DMA_CHANNEL_XFERCFG_SETINTB_MASK : DMA_CHANNEL_XFERCFG_SETINTA_MASK;
}

/* Alternating A/B makes a missed completion detectable. Never infer a
 * producer position from the remaining count alone after an IRQ stall. */
void DMA0_IRQHandler(void)
{
    uint32_t a = COMMON.INTA & MASK, b = COMMON.INTB & MASK;
    if ((COMMON.ERRINT & MASK) || ((completed & BLOCK) ? a : b)) {
        dma_fault = true;
        COMMON.INTENCLR = MASK;
        COMMON.ENABLECLR = MASK;
        COMMON.ERRINT = MASK;
    } else if (a || b) {
        completed += BLOCK;
        /* Keep the loss indication even across a full 32-bit counter wrap. */
        if (completed - consumed > SIZE) lapped = true;
    }
    if (a) COMMON.INTA = MASK;
    if (b) COMMON.INTB = MASK;
    pa6_cdc_dma_irq();
    __DSB();
}

static probex_status_t start(uint32_t baud)
{
    CLOCK_AttachClk(kFRO_HF_DIV_to_FLEXCOMM3);
    CLOCK_EnableClock(kCLOCK_FlexComm3);
    RESET_PeripheralReset(kFC3_RST_SHIFT_RSTn);
    usart_config_t cfg;
    USART_GetDefaultConfig(&cfg);
    cfg.enableRx = true;
    cfg.rxWatermark = kUSART_RxFifo1;
    cfg.baudRate_Bps = baud;
    if (USART_Init(USART3, &cfg, FC_HZ) != kStatus_Success) {
        USART3->CFG = 0;
        return PROBER_STATUS_INVALID_ARGUMENT;
    }
    const uint32_t actual = FC_HZ / ((USART3->OSR + 1U) * (USART3->BRG + 1U));
    /* Reserve margin for FRO tolerance and the target trace clock. */
    uint32_t error = actual > baud ? actual - baud : baud - actual;
    if (error > baud / 100U) {
        USART3->CFG = 0;
        return PROBER_STATUS_INVALID_ARGUMENT;
    }
    USART3->CFG &= ~USART_CFG_ENABLE_MASK;
    USART3->FIFOCFG |= USART_FIFOCFG_EMPTYRX_MASK;
    USART3->FIFOSTAT = USART_FIFOSTAT_RXERR_MASK;
    USART3->STAT = USART_STAT_FRAMERRINT_MASK | USART_STAT_RXNOISEINT_MASK;

    /* FC3 RX is the fixed request on DMA0 channel 8. No timer trigger.
     * Single-byte FIFO reads, incrementing destination, continuous reload. */
    INPUTMUX->DMA0_REQ_ENA_SET = MASK;
    if (COMMON.BUSY & MASK) return PROBER_STATUS_BUSY;
    COMMON.ABORT = MASK;
    COMMON.INTA = MASK;
    COMMON.INTB = MASK;
    COMMON.ERRINT = MASK;
    for (unsigned i = 0; i < SIZE / BLOCK; ++i) {
        links[i] = (dma_descriptor_t){
            .xfercfg = DMA_CHANNEL_XFERCFG_CFGVALID_MASK | DMA_CHANNEL_XFERCFG_RELOAD_MASK |
                       DMA_CHANNEL_XFERCFG_DSTINC(1U) | DMA_CHANNEL_XFERCFG_XFERCOUNT(BLOCK - 1U) |
                       marker(i * BLOCK),
            .srcEndAddr = (void *)&USART3->FIFORD,
            .dstEndAddr = &ring[(i + 1) * BLOCK - 1],
            .linkToNextDesc = &links[(i + 1) % (SIZE / BLOCK)]
        };
    }
    pa6_dma_table[RX] = links[0];
    consumed = completed = 0;
    dma_fault = lapped = false;
    uint32_t next = capture.id + 1U;
    capture = (swo_capture_t){.id = next ? next : 1U, .state = 1, .baud = actual};
    __DSB();
    CH.CFG = DMA_CHANNEL_CFG_PERIPHREQEN_MASK;
    CH.XFERCFG = pa6_dma_table[RX].xfercfg;
    COMMON.INTENSET = MASK;
    COMMON.ENABLESET = MASK;
    CH.XFERCFG |= DMA_CHANNEL_XFERCFG_SWTRIG_MASK;
    USART3->FIFOCFG |= USART_FIFOCFG_DMARX_MASK;
    USART3->CFG |= USART_CFG_ENABLE_MASK;
    return PROBER_STATUS_OK;
}

/* Snapshot a partial block, including a single byte that never generates
 * an interrupt. Recheck both the counter and W1C flags across a reload. */
static bool snapshot(void)
{
    if (capture.state != 1) return true;
    if (USART3->FIFOSTAT & USART_FIFOSTAT_RXERR_MASK) capture.flags |= SWO_GAP;
    if (USART3->STAT & (USART_STAT_FRAMERRINT_MASK | USART_STAT_RXNOISEINT_MASK))
        capture.flags |= SWO_FRAMING;
    for (unsigned retry = 0; retry < 16; ++retry) {
        uint32_t base = completed;
        uint32_t cfg = CH.XFERCFG;
        if (dma_fault || (COMMON.ERRINT & MASK)) {
            capture.flags |= SWO_DMA_ERROR | SWO_GAP;
            consumed = capture.end;
            return true;
        }
        if (((COMMON.INTA | COMMON.INTB) & MASK) || base != completed) continue;
        unsigned left = ((cfg & DMA_CHANNEL_XFERCFG_XFERCOUNT_MASK) >>
                         DMA_CHANNEL_XFERCFG_XFERCOUNT_SHIFT) + 1U;
        /* The previous descriptor can still show terminal count 0x3ff
         * between its completion and the first request of the next one. */
        if (left == 1024 && (cfg & marker(base - BLOCK))) left = BLOCK;
        else if (!(cfg & marker(base)) || left > BLOCK) continue;
        __DMB();
        capture.end = base + BLOCK - left;
        if (lapped || capture.end - consumed > SIZE) {
            lapped = false;
            capture.flags |= SWO_GAP;
            consumed = capture.end;
        }
        return true;
    }
    return false;
}

static void stop(void)
{
    USART3->CFG &= ~USART_CFG_ENABLE_MASK;
    USART3->FIFOCFG &= ~USART_FIFOCFG_DMARX_MASK;
    COMMON.ENABLECLR = MASK;
    unsigned limit = 1024;
    while ((COMMON.BUSY & MASK) && limit) --limit;
    if (USART3->FIFOSTAT & USART_FIFOSTAT_RXNOTEMPTY_MASK) capture.flags |= SWO_GAP;
    if (!limit || !snapshot()) {
        capture.flags |= SWO_DMA_ERROR | SWO_GAP;
        consumed = capture.end;
    }
    COMMON.INTENCLR = MASK;
    if (limit) COMMON.ABORT = MASK;
    COMMON.INTA = MASK;
    COMMON.INTB = MASK;
    COMMON.ERRINT = MASK;
    INPUTMUX->DMA0_REQ_ENA_CLR = MASK;
    capture.state = 2;
}

void pa6_swo_service(void)
{
    uint8_t *out = pa6_ipc.swo.out;
    uint8_t op = pa6_ipc.swo.op;
    pa6_ipc.swo.status = PROBER_STATUS_OK;
    if (op == SWO_START) {
        pa6_ipc.swo.status = start(pa6_ipc.swo.arg);
        if (pa6_ipc.swo.status != PROBER_STATUS_OK) return;
    } else if (op == SWO_RELEASE || op == SWO_STOP) {
        if (capture.state == 1) stop();
        if (op == SWO_RELEASE) {
            capture.state = 0;
            consumed = capture.end;
        }
    } else if (op != SWO_CAPS && !snapshot()) {
        pa6_ipc.swo.status = PROBER_STATUS_BUSY;
        return;
    }

    uint32_t from = consumed, n = 0;
    if (op == SWO_READ && from != capture.end) {
        uint32_t limit = pa6_ipc.swo.cap - SWO_HEADER;
        n = swo_copy(ring, SIZE, from, capture.end - from, out + SWO_HEADER,
                     limit < SWO_MAX_CHUNK ? limit : SWO_MAX_CHUNK);
        __DMB();
        if (!snapshot()) {
            pa6_ipc.swo.status = PROBER_STATUS_BUSY;
            return;
        }
        /* DMA may have lapped the reader during memcpy. Discard that copy. */
        if (from != consumed) {
            from = consumed;
            n = 0;
        }
        consumed += n;
    }
    out[0] = 1;
    out[1] = op;
    out[2] = capture.flags;
    out[3] = capture.state;
    probex_store_le32(out + 4, capture.id);
    probex_store_le32(out + 8, op == SWO_CAPS ? PA6_SWO_MAX_BAUD : capture.baud);
    probex_store_le32(out + 12, from);
    probex_store_le32(out + 16, capture.end - consumed);
    probex_store_le32(out + 20, SIZE);
    *pa6_ipc.swo.len = SWO_HEADER + n;
}
