/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "arm_memap_dmi.h"

#if PROBEX_ENABLE_ARM && PROBEX_ENABLE_RISCV

#include <string.h>

#include "board_hal.h"
#include "probex_memory.h"
#include "probex_pal.h"
#include "probex_usb.h"

/* ADIv5 SWD request nibbles: APnDP | RnW | A[3:2]. */
#define DP_ABORT_W            0x00U
#define DP_DPIDR_R            0x02U
#define DP_CTRL_STAT_W        0x04U
#define DP_CTRL_STAT_R        0x06U
#define DP_SELECT_W           0x08U
#define DP_RDBUFF_R           0x0EU
#define AP_CSW_W              0x01U
#define AP_CSW_R              0x03U
#define AP_TAR_W              0x05U
#define AP_DRW_W              0x0DU
#define AP_DRW_R              0x0FU

#define DAP_ACK_OK            1U
#define DAP_ACK_WAIT          2U
#define DAP_ACK_FAULT         4U

#define DP_ABORT_DAPABORT     0x01U
#define DP_ABORT_CLEAR_STICKY 0x1EU
#define DP_CTRL_PWRUP_REQ     0x50000000UL
#define DP_CTRL_PWRUP_ACK     0xA0000000UL
#define DP_STICKY_ERRORS      0xB2UL

#define AP_CSW_SIZE_32        0x02UL
#define AP_CSW_CFG_MASK       0x37UL /* Size[2:0] | AddrInc[5:4] */
#define AP_CSW_DEVICE_EN      0x40UL

#define SWD_WAIT_RETRY_LIMIT          64U
#define SWD_PWRUP_POLL_LIMIT          200U
#define SWD_BURST_CHUNK_WORDS         64U
#define SWD_BURST_STAGING_WORDS       256U
/* AGPX_RSP_STAT_WORDS is 12-bit (0..4095), so cap single all-rate bursts at 4095 words. */
#define SWD_BURST_ALL_RATES_MAX_WORDS 4095U
#define SWD_BURST_MIN_HZ              1000000U
#define UNDER_RESET_SETTLE_US 10000U
#define UNDER_RESET_POLL_MAX  50U

typedef struct arm_memap_dmi_state {
    uint32_t clock_hz;
    uint32_t dpidr;
    uint32_t cached_tar;
    uint32_t tar_writes;
    uint32_t tar_hits;
    uint32_t burst_calls;
    uint32_t burst_words;
    uint32_t cache_invalidations;
    uint32_t power_ups;
    bool acquired;
    bool tar_valid;
    bool csw_valid;
    bool under_reset_clr_pending;
} arm_memap_dmi_state_t;

static arm_memap_dmi_state_t s_dmi;

static probex_status_t dmi_safety_check(void)
{
    if (probex_usb_protocol_reset_pending()) {
        return PROBER_STATUS_CANCELLED;
    }
    if (!probex_board_voltage_matched_for_debug()) {
        return PROBER_STATUS_SAFETY_INTERLOCK;
    }
    return PROBER_STATUS_OK;
}

static probex_status_t swd_word(uint8_t request, uint32_t *value)
{
    uint32_t data = (value != NULL) ? *value : 0U;
    uint8_t ack = 0U;

    for (unsigned tries = 0U; tries < SWD_WAIT_RETRY_LIMIT; ++tries) {
        probex_status_t status = dmi_safety_check();
        if (status != PROBER_STATUS_OK) {
            return status;
        }
        ack = 0U;
        if (!probex_swd_exchange(request, &data, &ack, NULL)) {
            arm_memap_dmi_invalidate_cache();
            return PROBER_STATUS_IO_FAULT;
        }
        if (ack == DAP_ACK_OK) {
            if (value != NULL) {
                *value = data;
            }
            return PROBER_STATUS_OK;
        }
        if (ack != DAP_ACK_WAIT) {
            arm_memap_dmi_invalidate_cache();
            return PROBER_STATUS_IO_FAULT;
        }
    }
    arm_memap_dmi_invalidate_cache();
    return PROBER_STATUS_BUSY;
}

static probex_status_t swd_write(uint8_t request, uint32_t value)
{
    return swd_word(request, &value);
}

static probex_status_t clear_sticky_errors(void)
{
    return swd_write(DP_ABORT_W, DP_ABORT_CLEAR_STICKY);
}

static probex_status_t check_dp_sticky(void)
{
    uint32_t ctrl_stat = 0U;
    probex_status_t status = swd_word(DP_CTRL_STAT_R, &ctrl_stat);
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    if ((ctrl_stat & DP_STICKY_ERRORS) != 0U) {
        (void)clear_sticky_errors();
        arm_memap_dmi_invalidate_cache();
        return PROBER_STATUS_IO_FAULT;
    }
    return PROBER_STATUS_OK;
}

static probex_status_t swd_line_reset_to_swd(void)
{
    probex_status_t status = dmi_safety_check();
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    /* Standard JTAG-to-SWD switch sequence (ADIv5.2 B4.3.3). */
    const bool ok =
        probex_swd_sequence(56U, true, 0x00FFFFFFFFFFFFFFULL, NULL) &&
        probex_swd_sequence(16U, true, 0xE79EU, NULL) &&
        probex_swd_sequence(56U, true, 0x00FFFFFFFFFFFFFFULL, NULL) &&
        probex_swd_sequence(8U, true, 0ULL, NULL);
    return ok ? PROBER_STATUS_OK : PROBER_STATUS_IO_FAULT;
}

void arm_memap_dmi_invalidate_cache(void)
{
    s_dmi.tar_valid = false;
    s_dmi.csw_valid = false;
    s_dmi.cached_tar = 0U;
    ++s_dmi.cache_invalidations;
}

uint32_t arm_memap_dmi_dpidr(void)
{
    return s_dmi.dpidr;
}

void arm_memap_dmi_get_stats(arm_memap_dmi_stats_t *stats)
{
    if (stats == NULL) {
        return;
    }
    stats->dpidr = s_dmi.dpidr;
    stats->tar_writes = s_dmi.tar_writes;
    stats->tar_hits = s_dmi.tar_hits;
    stats->burst_calls = s_dmi.burst_calls;
    stats->burst_words = s_dmi.burst_words;
    stats->cache_invalidations = s_dmi.cache_invalidations;
    stats->power_ups = s_dmi.power_ups;
    stats->acquired = s_dmi.acquired;
    stats->tar_valid = s_dmi.tar_valid;
    stats->cached_tar = s_dmi.cached_tar;
}

probex_status_t arm_memap_dmi_probe_and_power_up(void)
{
    uint32_t dpidr = 0U;
    uint32_t ctrl_stat = 0U;
    uint32_t csw = 0U;
    probex_status_t status;

    arm_memap_dmi_invalidate_cache();

    status = swd_line_reset_to_swd();
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    status = swd_word(DP_DPIDR_R, &dpidr);
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    /* Accept any valid ARM DPIDR (do not hardcode a single vendor/part ID). */
    if (dpidr == 0U || dpidr == UINT32_MAX || (dpidr & 1U) == 0U) {
        return PROBER_STATUS_IO_FAULT;
    }
    s_dmi.dpidr = dpidr;

    status = clear_sticky_errors();
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    status = swd_write(DP_CTRL_STAT_W, DP_CTRL_PWRUP_REQ);
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    bool powered = false;
    for (unsigned poll = 0U; poll < SWD_PWRUP_POLL_LIMIT; ++poll) {
        status = swd_word(DP_CTRL_STAT_R, &ctrl_stat);
        if (status != PROBER_STATUS_OK) {
            return status;
        }
        if ((ctrl_stat & DP_CTRL_PWRUP_ACK) == DP_CTRL_PWRUP_ACK) {
            powered = true;
            break;
        }
    }
    if (!powered) {
        return PROBER_STATUS_TIMEOUT;
    }
    ++s_dmi.power_ups;

    /* Select AP#0, bank 0 (CSW=0x00, TAR=0x04, DRW=0x0C). */
    status = swd_write(DP_SELECT_W, 0U);
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    status = swd_word(AP_CSW_R, &csw);
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    status = swd_word(DP_RDBUFF_R, &csw);
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    if ((csw & AP_CSW_DEVICE_EN) == 0U) {
        return PROBER_STATUS_UNAVAILABLE;
    }
    /* Configure 32-bit word width with AddrInc = Off, preserving protection bits. */
    const uint32_t desired_csw = (csw & ~AP_CSW_CFG_MASK) | AP_CSW_SIZE_32;
    if (desired_csw != csw) {
        status = swd_write(AP_CSW_W, desired_csw);
        if (status != PROBER_STATUS_OK) {
            return status;
        }
    }
    status = check_dp_sticky();
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    s_dmi.csw_valid = true;
    return PROBER_STATUS_OK;
}

probex_status_t arm_memap_dmi_acquire(uint32_t clock_hz)
{
    memset(&s_dmi, 0, sizeof(s_dmi));
    if (!probex_board_voltage_matched_for_debug()) {
        return PROBER_STATUS_SAFETY_INTERLOCK;
    }
    if (clock_hz == 0U || !probex_swd_rate_supported(clock_hz)) {
        return PROBER_STATUS_INVALID_ARGUMENT;
    }
    if (!probex_swd_start(clock_hz)) {
        return PROBER_STATUS_IO_FAULT;
    }
    s_dmi.clock_hz = clock_hz;
    s_dmi.acquired = true;
    const probex_status_t status = arm_memap_dmi_probe_and_power_up();
    if (status != PROBER_STATUS_OK) {
        arm_memap_dmi_release();
        return status;
    }
    return PROBER_STATUS_OK;
}

void arm_memap_dmi_release(void)
{
    arm_memap_dmi_invalidate_cache();
    if (s_dmi.acquired) {
        probex_swd_stop();
        s_dmi.acquired = false;
    }
    s_dmi.under_reset_clr_pending = false;
    s_dmi.clock_hz = 0U;
    s_dmi.dpidr = 0U;
}

probex_status_t arm_memap_dmi_reset_pipeline(uint32_t *dtmcs)
{
    arm_memap_dmi_invalidate_cache();
    if (!s_dmi.acquired) {
        return PROBER_STATUS_NOT_CONFIGURED;
    }
    probex_status_t status = clear_sticky_errors();
    if (status == PROBER_STATUS_OK) {
        status = arm_memap_dmi_probe_and_power_up();
    }
    if (status == PROBER_STATUS_OK && dtmcs != NULL) {
        /* Synthetic DTMCS: version=1 (0.13+), abits=7, dmistat=0, idle=0. */
        *dtmcs = ((uint32_t)ARM_MEMAP_DMI_ABITS << 4U) | 1U;
    }
    return status;
}

probex_status_t arm_memap_dmi_verify_presence(uint32_t *scanned_dpidr)
{
    uint32_t dpidr = 0U;
    if (!s_dmi.acquired) {
        return PROBER_STATUS_NOT_CONFIGURED;
    }
    probex_status_t status = swd_word(DP_DPIDR_R, &dpidr);
    if (scanned_dpidr != NULL) {
        *scanned_dpidr = dpidr;
    }
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    if (dpidr == 0U || dpidr == UINT32_MAX || (dpidr & 1U) == 0U ||
        (s_dmi.dpidr != 0U && dpidr != s_dmi.dpidr)) {
        arm_memap_dmi_invalidate_cache();
        return PROBER_STATUS_IO_FAULT;
    }
    return PROBER_STATUS_OK;
}

static probex_status_t ensure_ap0_tar(uint32_t dm_reg)
{
    if (dm_reg >= (1U << ARM_MEMAP_DMI_ABITS)) {
        return PROBER_STATUS_INVALID_ARGUMENT;
    }
    if (!s_dmi.acquired) {
        return PROBER_STATUS_NOT_CONFIGURED;
    }
    if (!s_dmi.csw_valid) {
        probex_status_t status = arm_memap_dmi_probe_and_power_up();
        if (status != PROBER_STATUS_OK) {
            return status;
        }
    }
    const uint32_t ap_addr = dm_reg * 4U;
    if (s_dmi.tar_valid && s_dmi.cached_tar == ap_addr) {
        ++s_dmi.tar_hits;
        return PROBER_STATUS_OK;
    }
    probex_status_t status = swd_write(AP_TAR_W, ap_addr);
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    s_dmi.cached_tar = ap_addr;
    s_dmi.tar_valid = true;
    ++s_dmi.tar_writes;
    return PROBER_STATUS_OK;
}

probex_status_t arm_memap_dmi_read(uint32_t dm_reg, uint32_t *data)
{
    uint32_t value = 0U;
    if (data == NULL) {
        return PROBER_STATUS_INVALID_ARGUMENT;
    }
    probex_status_t status = ensure_ap0_tar(dm_reg);
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    /* Posted MEM-AP read followed by DP RDBUFF drain and sticky check. */
    status = swd_word(AP_DRW_R, &value);
    if (status == PROBER_STATUS_OK) {
        status = swd_word(DP_RDBUFF_R, &value);
    }
    if (status == PROBER_STATUS_OK) {
        status = check_dp_sticky();
    }
    if (status == PROBER_STATUS_OK) {
        *data = value;
    }
    return status;
}

probex_status_t arm_memap_dmi_write(uint32_t dm_reg, uint32_t data)
{
    uint32_t ignored = 0U;
    probex_status_t status = ensure_ap0_tar(dm_reg);
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    status = swd_write(AP_DRW_W, data);
    if (status == PROBER_STATUS_OK) {
        status = swd_word(DP_RDBUFF_R, &ignored);
    }
    if (status == PROBER_STATUS_OK) {
        status = check_dp_sticky();
    }
    return status;
}

static bool swd_burst_chunk(uint32_t words, const uint8_t *write_data, uint8_t *read_data, bool *wait_out)
{
    const bool lock = !probex_board_info()->swd_burst_irq_safe;
    const uint32_t irq = lock ? probex_pal_irq_lock() : 0U;
    bool wait = false;
    const bool ok = !probex_usb_protocol_reset_pending() &&
                    probex_swd_mem_ap_burst(words, write_data, read_data, &wait);
    if (lock) {
        probex_pal_irq_unlock(irq);
    }
    if (!ok && wait) {
        uint32_t abort = DP_ABORT_DAPABORT | DP_ABORT_CLEAR_STICKY;
        uint8_t ack = 0U;
        if (!probex_usb_protocol_reset_pending() && probex_board_voltage_matched_for_debug()) {
            (void)probex_swd_exchange(DP_ABORT_W, &abort, &ack, NULL);
        }
    }
    if (wait_out != NULL) {
        *wait_out = wait;
    }
    return ok;
}

/* Stage unaligned buffers in large chunks without inflating the aligned fast
 * path stack frame. */
__attribute__((noinline))
static probex_status_t swd_burst_unaligned(uint32_t words, const uint8_t *write_data,
                                           uint8_t *read_data, uint32_t *done_words)
{
    uint32_t staged[SWD_BURST_STAGING_WORDS];
    uint32_t completed = 0U;
    bool wait = false;

    while (completed < words) {
        probex_status_t status = dmi_safety_check();
        if (status != PROBER_STATUS_OK) {
            arm_memap_dmi_invalidate_cache();
            return status;
        }
        uint32_t chunk = words - completed;
        if (chunk > SWD_BURST_STAGING_WORDS) {
            chunk = SWD_BURST_STAGING_WORDS;
        }
        if (write_data != NULL) {
            probex_memcpy(staged, write_data + (size_t)completed * 4U, (size_t)chunk * 4U);
            if (!swd_burst_chunk(chunk, (const uint8_t *)staged, NULL, &wait)) {
                arm_memap_dmi_invalidate_cache();
                return wait ? PROBER_STATUS_BUSY : PROBER_STATUS_IO_FAULT;
            }
        } else {
            if (!swd_burst_chunk(chunk, NULL, (uint8_t *)staged, &wait)) {
                arm_memap_dmi_invalidate_cache();
                return wait ? PROBER_STATUS_BUSY : PROBER_STATUS_IO_FAULT;
            }
            probex_memcpy(read_data + (size_t)completed * 4U, staged, (size_t)chunk * 4U);
        }
        completed += chunk;
        s_dmi.burst_words += chunk;
        if (done_words != NULL) {
            *done_words = completed;
        }
    }
    return PROBER_STATUS_OK;
}

probex_status_t arm_memap_dmi_burst(uint32_t dm_reg, uint32_t words, const uint8_t *write_data,
                                    uint8_t *read_data, uint32_t *done_words)
{
    if (done_words != NULL) {
        *done_words = 0U;
    }
    if (words == 0U || ((write_data == NULL) == (read_data == NULL))) {
        return PROBER_STATUS_INVALID_ARGUMENT;
    }
    probex_status_t status = ensure_ap0_tar(dm_reg);
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    const probex_board_info_t *board = probex_board_info();
    const bool use_hw_burst = board->arm_mem_burst_all_rates ||
                              s_dmi.clock_hz >= SWD_BURST_MIN_HZ;
    if (!use_hw_burst) {
        for (uint32_t i = 0U; i < words; ++i) {
            uint32_t val = (write_data != NULL) ? probex_load_le32(write_data + (size_t)i * 4U) : 0U;
            status = (write_data != NULL) ? arm_memap_dmi_write(dm_reg, val)
                                          : arm_memap_dmi_read(dm_reg, &val);
            if (status != PROBER_STATUS_OK) {
                return status;
            }
            if (read_data != NULL) {
                probex_store_le32(read_data + (size_t)i * 4U, val);
            }
            if (done_words != NULL) {
                *done_words = i + 1U;
            }
        }
        return PROBER_STATUS_OK;
    }

    ++s_dmi.burst_calls;
    const uint32_t chunk_cap = board->arm_mem_burst_all_rates
                                   ? SWD_BURST_ALL_RATES_MAX_WORDS
                                   : SWD_BURST_CHUNK_WORDS;
    uint32_t completed = 0U;
    bool wait = false;

    if (write_data != NULL) {
        if ((((uintptr_t)write_data) & 3U) != 0U) {
            status = swd_burst_unaligned(words, write_data, NULL, done_words);
            if (status != PROBER_STATUS_OK) {
                return status;
            }
        } else {
            while (completed < words) {
                status = dmi_safety_check();
                if (status != PROBER_STATUS_OK) {
                    arm_memap_dmi_invalidate_cache();
                    return status;
                }
                uint32_t chunk = words - completed;
                if (chunk > chunk_cap) {
                    chunk = chunk_cap;
                }
                if (!swd_burst_chunk(chunk, write_data + (size_t)completed * 4U, NULL, &wait)) {
                    arm_memap_dmi_invalidate_cache();
                    return wait ? PROBER_STATUS_BUSY : PROBER_STATUS_IO_FAULT;
                }
                completed += chunk;
                s_dmi.burst_words += chunk;
                if (done_words != NULL) {
                    *done_words = completed;
                }
            }
        }
        uint32_t ignored = 0U;
        status = swd_word(DP_RDBUFF_R, &ignored);
        if (status == PROBER_STATUS_OK) {
            status = check_dp_sticky();
        }
        return status;
    }

    /* Burst read from fixed TAR:
     *   1) Prime posted read with 1 AP_DRW_R (discard stale RDBUFF).
     *   2) Burst (words - 1) AP_DRW_R calls (each yields previous word, launches next).
     *      Aligned buffers on all-rate backends run as a single full-packet burst.
     *   3) Drain the final word with 1 DP_RDBUFF_R (no extra DM read launched).
     * Total DM reads issued = exactly `words`. */
    uint32_t prime = 0U;
    if (!swd_burst_chunk(1U, NULL, (uint8_t *)&prime, &wait)) {
        arm_memap_dmi_invalidate_cache();
        return wait ? PROBER_STATUS_BUSY : PROBER_STATUS_IO_FAULT;
    }
    if (words > 1U) {
        const uint32_t burst_words = words - 1U;
        if ((((uintptr_t)read_data) & 3U) != 0U) {
            status = swd_burst_unaligned(burst_words, NULL, read_data, done_words);
            if (status != PROBER_STATUS_OK) {
                return status;
            }
            completed = burst_words;
        } else {
            while (completed < burst_words) {
                status = dmi_safety_check();
                if (status != PROBER_STATUS_OK) {
                    arm_memap_dmi_invalidate_cache();
                    return status;
                }
                uint32_t chunk = burst_words - completed;
                if (chunk > chunk_cap) {
                    chunk = chunk_cap;
                }
                if (!swd_burst_chunk(chunk, NULL, read_data + (size_t)completed * 4U, &wait)) {
                    arm_memap_dmi_invalidate_cache();
                    return wait ? PROBER_STATUS_BUSY : PROBER_STATUS_IO_FAULT;
                }
                completed += chunk;
                s_dmi.burst_words += chunk;
                if (done_words != NULL) {
                    *done_words = completed;
                }
            }
        }
    }
    uint32_t last_word = 0U;
    status = swd_word(DP_RDBUFF_R, &last_word);
    if (status == PROBER_STATUS_OK) {
        status = check_dp_sticky();
    }
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    probex_store_le32(read_data + (size_t)completed * 4U, last_word);
    ++completed;
    ++s_dmi.burst_words;
    if (done_words != NULL) {
        *done_words = completed;
    }
    return PROBER_STATUS_OK;
}

bool arm_memap_dmi_under_reset_supported(void)
{
    return probex_board_info()->target_reset_supported;
}

probex_status_t arm_memap_dmi_under_reset_prepare(void)
{
    if (!probex_board_info()->target_reset_supported) {
        return PROBER_STATUS_UNAVAILABLE;
    }
    if (!s_dmi.acquired) {
        return PROBER_STATUS_NOT_CONFIGURED;
    }
    bool asserted = false;
    if (!probex_board_target_reset(1U, &asserted)) {
        return PROBER_STATUS_IO_FAULT;
    }
    arm_memap_dmi_invalidate_cache();

    probex_status_t status = arm_memap_dmi_probe_and_power_up();
    if (status == PROBER_STATUS_OK) {
        status = arm_memap_dmi_write(ARM_MEMAP_DMI_DMCONTROL, ARM_MEMAP_DMI_DMCONTROL_ACTIVE);
    }
    if (status == PROBER_STATUS_OK) {
        status = arm_memap_dmi_write(ARM_MEMAP_DMI_DMCONTROL,
                                     ARM_MEMAP_DMI_DMCONTROL_ACTIVE | ARM_MEMAP_DMI_DMCONTROL_SETRST);
    }
    if (status != PROBER_STATUS_OK) {
        probex_board_target_reset_release();
        s_dmi.under_reset_clr_pending = false;
        return status;
    }
    s_dmi.under_reset_clr_pending = true;
    return PROBER_STATUS_OK;
}

probex_status_t arm_memap_dmi_under_reset_deassert(void)
{
    probex_board_target_reset_release();
    return PROBER_STATUS_OK;
}

probex_status_t arm_memap_dmi_under_reset_observe(uint32_t *dmstatus_out)
{
    uint32_t dmstatus = 0U;
    probex_status_t status = PROBER_STATUS_OK;
    if (s_dmi.under_reset_clr_pending) {
        status = arm_memap_dmi_write(ARM_MEMAP_DMI_DMCONTROL,
                                     ARM_MEMAP_DMI_DMCONTROL_ACTIVE | ARM_MEMAP_DMI_DMCONTROL_CLRRST);
        if (status != PROBER_STATUS_OK) {
            return status;
        }
        s_dmi.under_reset_clr_pending = false;
    }
    status = arm_memap_dmi_read(ARM_MEMAP_DMI_DMSTATUS, &dmstatus);
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    if (dmstatus_out != NULL) {
        *dmstatus_out = dmstatus;
    }
    return ((dmstatus & ARM_MEMAP_DMI_DMSTATUS_ALLHALT) != 0U)
               ? PROBER_STATUS_OK
               : PROBER_STATUS_BUSY;
}

probex_status_t arm_memap_dmi_under_reset_cleanup(void)
{
    probex_board_target_reset_release();
    probex_status_t status = PROBER_STATUS_OK;
    if (s_dmi.acquired) {
        status = arm_memap_dmi_write(ARM_MEMAP_DMI_DMCONTROL,
                                     ARM_MEMAP_DMI_DMCONTROL_ACTIVE | ARM_MEMAP_DMI_DMCONTROL_CLRRST);
    }
    s_dmi.under_reset_clr_pending = false;
    arm_memap_dmi_invalidate_cache();
    return status;
}

probex_status_t arm_memap_dmi_connect_under_reset(uint32_t settle_us, uint32_t *dmstatus_out)
{
    uint32_t dmstatus = 0U;
    probex_status_t status = arm_memap_dmi_under_reset_prepare();
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    (void)arm_memap_dmi_under_reset_deassert();
    probex_pal_delay_us(settle_us != 0U ? settle_us : UNDER_RESET_SETTLE_US);

    for (unsigned poll = 0U; poll < UNDER_RESET_POLL_MAX; ++poll) {
        status = arm_memap_dmi_under_reset_observe(&dmstatus);
        if (status == PROBER_STATUS_OK) {
            break;
        }
        if (status != PROBER_STATUS_BUSY) {
            (void)arm_memap_dmi_under_reset_cleanup();
            return status;
        }
        probex_pal_delay_us(1000U);
    }
    if (dmstatus_out != NULL) {
        *dmstatus_out = dmstatus;
    }
    if (status == PROBER_STATUS_BUSY) {
        return PROBER_STATUS_TIMEOUT;
    }
    arm_memap_dmi_invalidate_cache();
    return status;
}

probex_status_t arm_memap_dmi_dmi_op(bool write, uint32_t address, uint32_t write_data,
                                     uint32_t *read_data, uint8_t *dmi_resp)
{
    uint32_t response_data = 0U;
    const probex_status_t status = write ? arm_memap_dmi_write(address, write_data)
                                         : arm_memap_dmi_read(address, &response_data);
    if (status == PROBER_STATUS_OK && read_data != NULL) {
        *read_data = response_data;
    }
    if (dmi_resp != NULL) {
        *dmi_resp = (status == PROBER_STATUS_OK) ? 0U : (status == PROBER_STATUS_BUSY ? 3U : 2U);
    }
    return status;
}

probex_status_t arm_memap_dmi_stream_xfer(uint32_t address, uint32_t words, const uint8_t *write_data,
                                          uint8_t *read_data, size_t *accepted_words, uint32_t *trailing_sbcs)
{
    uint32_t done = 0U;
    probex_status_t status = arm_memap_dmi_burst(address, words, write_data, read_data, &done);
    if (accepted_words != NULL) {
        *accepted_words = done;
    }
    if (status == PROBER_STATUS_OK && trailing_sbcs != NULL) {
        status = arm_memap_dmi_read(ARM_MEMAP_DMI_SBCS, trailing_sbcs);
    }
    return status;
}

probex_status_t arm_memap_dmi_data0_stream(uint8_t *read_data, const uint8_t *write_data, size_t words,
                                           uint32_t busy_mask, uint32_t error_mask, unsigned poll_limit,
                                           uint32_t *abstractcs, uint32_t *activity_epoch)
{
    if (words == 0U || ((read_data == NULL) == (write_data == NULL))) {
        return PROBER_STATUS_INVALID_ARGUMENT;
    }
    if (poll_limit == 0U || abstractcs == NULL) {
        uint32_t done = 0U;
        if (activity_epoch != NULL) {
            *activity_epoch += (uint32_t)words;
        }
        return arm_memap_dmi_burst(ARM_MEMAP_DMI_DATA0, (uint32_t)words, write_data, read_data, &done);
    }
    const bool write = write_data != NULL;
    for (size_t index = 0U; index < words; ++index) {
        uint32_t val = write ? probex_load_le32(write_data + 4U * index) : 0U;
        if (activity_epoch != NULL) {
            ++(*activity_epoch);
        }
        probex_status_t status = write ? arm_memap_dmi_write(ARM_MEMAP_DMI_DATA0, val)
                                       : arm_memap_dmi_read(ARM_MEMAP_DMI_DATA0, &val);
        if (status != PROBER_STATUS_OK) {
            return status;
        }
        unsigned poll = 0U;
        do {
            ++poll;
            if (activity_epoch != NULL) {
                ++(*activity_epoch);
            }
            status = arm_memap_dmi_read(ARM_MEMAP_DMI_ABSTRACTCS, abstractcs);
            if (status != PROBER_STATUS_OK) {
                return status;
            }
        } while ((*abstractcs & busy_mask) && poll < poll_limit);
        if (*abstractcs & busy_mask) {
            return PROBER_STATUS_TIMEOUT;
        }
        if (*abstractcs & error_mask) {
            return PROBER_STATUS_OK;
        }
        if (read_data != NULL) {
            probex_store_le32(read_data + 4U * index, val);
        }
    }
    return PROBER_STATUS_OK;
}

#else
typedef int probex_arm_memap_dmi_disabled_t;
#endif /* PROBEX_ENABLE_ARM && PROBEX_ENABLE_RISCV */
