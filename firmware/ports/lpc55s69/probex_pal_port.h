// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "fsl_device_registers.h"
#define PROBEX_SWD_WINDOW_WAIT pa6_swd_window_wait
bool pa6_swd_window_wait(void);
#if PROBEX_PA6_FAST_GPIO
#define PROBEX_SWD_MONITOR_ACTIVE pa6_swd_accelerated
bool pa6_swd_accelerated(void);
#define PROBEX_SWD_SAMPLE_RUN pa6_swd_samples
#define PROBEX_JTAG_SAMPLE_RUN pa6_jtag_samples
#define PROBEX_JTAG_IR4 pa6_jtag_ir4
bool pa6_jtag_ir4(unsigned);
#define PROBEX_AP_READY_WAIT_US 20000U
bool pa6_jtag_samples(uint8_t *, unsigned, uint32_t, uint64_t);
#define PROBEX_SWD_READ_REGION pa6_swd_region
#define PROBEX_DAP_BATCH_RAMFUNC __attribute__((section(".ramfunc.pa6")))
#define PROBEX_PA6_REGION_LIMIT 64U
typedef struct {
    uint32_t address;
    unsigned words;
} pa6_region_t;
bool pa6_swd_regions(const pa6_region_t *, unsigned, uint8_t *);
bool pa6_jtag_idcode(uint64_t *);
bool pa6_jtag_scan35(unsigned, uint32_t, uint64_t *);
bool pa6_swd_mem_word(uint32_t address, bool set_tar, bool read, uint32_t *value, bool *pending);
bool pa6_swd_managed(uint8_t, uint32_t *, uint8_t *);
bool pa6_swd_samples(uint8_t *, unsigned, uint32_t, uint64_t, unsigned *);
bool pa6_swd_region(uint32_t, unsigned, uint8_t *);
#endif
#if PROBEX_PA6_EZH_30
void pa6_defer_rx(bool defer);
void pa6_init_reply(unsigned bank, uint8_t *frame);
bool pa6_is_reply(const uint8_t *out);
void pa6_stage_reply(const uint8_t *out, unsigned bytes);
void pa6_discard_preview(void);
unsigned pa6_preview(const uint8_t *frame, unsigned length);
#endif
#if PROBEX_PA6_USB_FAST
bool pa6_can_prime(void);
bool pa6_only_packet(const uint8_t *data, unsigned n);
void pa6_extend_rx(uint8_t *data, unsigned bytes);
#endif
#if PROBEX_PA6_USB_FAST && defined(PA6_USB_RAM)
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
