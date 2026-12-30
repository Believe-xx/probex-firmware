// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <stdint.h>

typedef uint32_t pa6_gpio_fn(volatile uint32_t *, volatile uint8_t *, uint32_t, unsigned);
extern pa6_gpio_fn pa6_fast_tx, pa6_fast_rx, pa6_fast_jtag;
uint64_t pa6_jtag_drw(volatile uint32_t *, volatile uint8_t *, unsigned, uint32_t);
extern __typeof__(pa6_jtag_drw) pa6_jtag_status;
extern uint32_t pa6_gpio_ticks[4];
/* cycles requested, then measured TX/30 bits, RX/30 bits, JTAG/6 bits */
extern uint16_t pa6_rv_ticks[4]; /* Six bits at 18, 20, 25 and 30 MHz */
extern uint16_t pa6_periods[18][4];
/* Successful multi-word DRW trains only. Per direction: ticks, words, calls (mod 2^32). */
extern volatile uint32_t pa6_drw_stats[6];
uint32_t pa6_gpio_time(volatile uint32_t *, volatile uint8_t *, volatile uint32_t *, unsigned);
void pa6_fast_init(void);
void pa6_stack_reserve(uint32_t unused[2]);
unsigned pa6_drw_read(volatile uint32_t *, volatile uint8_t *, uint8_t *, unsigned);
unsigned pa6_drw_write(volatile uint32_t *, volatile uint8_t *, const uint8_t *, unsigned);
