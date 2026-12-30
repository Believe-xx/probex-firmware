// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "fsl_device_registers.h"
#define PROBEX_SWD_WINDOW_WAIT pa6_swd_window_wait
bool pa6_swd_window_wait(void);
#define PROBEX_SWD_MONITOR_ACTIVE pa6_swd_accelerated
bool pa6_swd_accelerated(void);
#define PROBEX_SWD_SAMPLE_RUN pa6_swd_samples
#define PROBEX_JTAG_SAMPLE_RUN pa6_jtag_samples
#define PROBEX_JTAG_IR4 pa6_jtag_ir4
bool pa6_jtag_ir4(unsigned);
#define PROBEX_AP_READY_WAIT_US 20000U
#define PROBEX_JTAG_IDLE_DECAY_WORDS 64U
bool pa6_jtag_samples(uint8_t *, unsigned, uint32_t, uint64_t);
#define PROBEX_SWD_READ_REGION pa6_swd_region
#define PROBEX_DAP_BATCH_RAMFUNC __attribute__((section(".ramfunc.pa6")))
#define PROBEX_ARM_REGION_LIMIT 64U
#define PROBEX_SWD_MANAGED pa6_swd_managed
#define PROBEX_SWD_MEM_WORD pa6_swd_mem_word
#define PROBEX_SWD_REGIONS pa6_swd_regions
#define PROBEX_JTAG_CORE_PAIR 1
#define PROBEX_JTAG_SCAN35 pa6_jtag_scan35
#define PROBEX_JTAG_IDCODE pa6_jtag_idcode
typedef struct {
    uint32_t address;
    unsigned words;
} probex_arm_region_t;
typedef probex_arm_region_t pa6_region_t;
bool pa6_swd_regions(const pa6_region_t *, unsigned, uint8_t *);
bool pa6_jtag_idcode(uint64_t *);
bool pa6_jtag_scan35(unsigned, uint32_t, bool, uint64_t *);
bool pa6_swd_mem_word(uint32_t address, bool set_tar, bool read, uint32_t *value, bool *pending);
bool pa6_swd_managed(uint8_t, uint32_t *, uint8_t *);
bool pa6_swd_samples(uint8_t *, unsigned, uint32_t, uint64_t, unsigned *);
bool pa6_swd_region(uint32_t, unsigned, uint8_t *);
bool probex_usb_can_prime(void);
bool probex_usb_only_packet(const uint8_t *data, unsigned n);
void pa6_extend_rx(uint8_t *data, unsigned bytes);
#ifdef PA6_USB_RAM
#define PROBER_DEBUG_RAMFUNC __attribute__((section(".ramfunc.pa6")))
#endif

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
