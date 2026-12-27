// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "fsl_device_registers.h"

static inline uint32_t probex_pal_irq_lock(void)
{
    uint32_t saved = __get_PRIMASK();
    __disable_irq();
    return saved;
}

static inline void probex_pal_irq_unlock(uint32_t saved) { __set_PRIMASK(saved); }
static inline uint32_t probex_pal_cycles32_now(void) { return CTIMER0->TC; }
uint64_t probex_pal_cycles_now(void);
void probex_remote_engine_abort(void);
extern const uintptr_t pa6_cpu1_vectors[];
