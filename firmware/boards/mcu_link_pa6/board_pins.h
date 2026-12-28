// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "swo.h"

/* MCU-Link Base rev PA6, sheets 3–5. All signals are on port 0. */
enum {
    PA6_CLK = 0, PA6_TDI = 1, PA6_DIO = 2, PA6_TDO = 3,
    PA6_LED_ISP = 5, PA6_RESET_TX = 13, PA6_ISP_CTRL = 14,
    PA6_VCOM_DISABLE = 18, PA6_RESET = 19, PA6_DETECT = 22,
    PA6_RX = 24, PA6_TX = 25, PA6_DEBUG_DISABLE = 27, PA6_DIO_TX = 28,
    PA6_VREF = 31,
};
#define PA6_BIT(pin) (1U << (pin))
#define PA6_SCAN_MASK (PA6_BIT(PA6_CLK) | PA6_BIT(PA6_TDI) | PA6_BIT(PA6_DIO))
#if PROBEX_PA6_EZH_FAST || PROBEX_PA6_FAST_GPIO
#define PA6_CLOCKS_MHZ 0x17U /* sub-MHz presence, 1, 2, 4 MHz */
#else
#define PA6_CLOCKS_MHZ 0x03U
#endif
#define PA6_GPIO_MHZ 0x4214977fU /* 1, 2, 3, 4, 5, 6, 8, 9, 10, 12, 15, 18, 20, 25, 30 MHz */
#define PA6_CLOCKS_SUB_MHZ ((1U << 5) | (1U << 11))

/* Timer-based paths. At 150 MHz CPU clock the checked assembler uses separate
 * instruction guards plus pad readback for each direction instead.
 * 100 ns is not a 74LVC1T45 requirement or the SWD Trn length. */
#if PROBEX_PA6_EZH_BURST || PROBEX_PA6_FAST_GPIO
#define PA6_TURN_TICKS 15U
#else
#define PA6_TURN_TICKS 10U
#endif

/* GCC for M33+nodsp otherwise emits a call to __paritysi2 in Flash.
 * Each fold maps to one EOR with a shifted register. */
static inline __attribute__((always_inline)) unsigned pa6_parity32(uint32_t value)
{
    value ^= value >> 16;
    value ^= value >> 8;
    value ^= value >> 4;
    value ^= value >> 2;
    return (value ^ (value >> 1)) & 1U;
}

void lpc55_init(void);
bool pa6_vcom_enabled(void);
void pa6_cjtag_forget(void);
bool pa6_swo_mux(bool enable);
