// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "fsl_dma.h"

/* CPU0 owns DMA0. FC0 RX/TX use requests 4/5, FC3 RX uses 8.
 * Neither UART may reset or mask the entire controller after startup. */
extern dma_descriptor_t pa6_dma_table[FSL_FEATURE_DMA_NUMBER_OF_CHANNELS];
void pa6_dma_init(void);
void pa6_cdc_dma_irq(void);
