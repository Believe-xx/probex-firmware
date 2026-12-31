/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef PROBEX_PAL_PORT_H
#define PROBEX_PAL_PORT_H

#include <stdint.h>

#include "esp_attr.h"
#include "esp_rom_sys.h"

#define PROBER_DEBUG_RAMFUNC IRAM_ATTR
#define PROBER_DEBUG_COLD_RAMFUNC
#define PROBER_DEBUG_RAMFUNC_WITH_ALIGNMENT(alignment) IRAM_ATTR __attribute__((aligned(alignment)))
#define PROBER_EXECUTABLE_ILM IRAM_ATTR
#define PROBER_NONCACHEABLE_BSS(alignment) __attribute__((aligned(alignment)))
#define PROBER_AHB_DMA

uint32_t probex_esp_cycle_count(void);
uint64_t probex_esp_cycles64_now(void);

static inline uint32_t probex_pal_irq_lock(void)
{
#if defined(__XTENSA__)
    uint32_t prev;
    /* Mask interrupts up to XCHAL_EXCM_LEVEL (3), matching FreeRTOS
     * portSET_INTERRUPT_MASK_FROM_ISR without blocking NMI/WDT/IPC. */
    __asm__ volatile("rsil %0, 3" : "=a"(prev) :: "memory");
    return prev;
#elif defined(__riscv)
    uint32_t prev;
    __asm__ volatile("csrrci %0, mstatus, 8" : "=r"(prev) :: "memory");
    return prev & 8U;
#else
    return 0U;
#endif
}

static inline void probex_pal_irq_unlock(uint32_t state)
{
#if defined(__XTENSA__)
    __asm__ volatile("wsr.ps %0; rsync" :: "a"(state) : "memory");
#elif defined(__riscv)
    if (state & 8U) {
        __asm__ volatile("csrrsi zero, mstatus, 8" ::: "memory");
    }
#else
    (void)state;
#endif
}

static inline uint32_t probex_pal_cycles32_now(void)
{
    return probex_esp_cycle_count();
}

static inline uint64_t probex_pal_cycles_now(void)
{
    return probex_esp_cycles64_now();
}

static inline void probex_pal_delay_us(uint32_t delay_us)
{
    esp_rom_delay_us(delay_us);
}

#endif /* PROBEX_PAL_PORT_H */
