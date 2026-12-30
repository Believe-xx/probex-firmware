/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
/** @file arm_memap_dmi.h @brief Generic ARM MEM-AP to RISC-V DM 0.13 DMI bridge. */
#ifndef PROBEX_ARM_MEMAP_DMI_H
#define PROBEX_ARM_MEMAP_DMI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "probex_features.h"
#include "probex_protocol.h"

#define ARM_MEMAP_DMI_ABITS            7U
#define ARM_MEMAP_DMI_DATA0            0x04U
#define ARM_MEMAP_DMI_DMCONTROL        0x10U
#define ARM_MEMAP_DMI_DMSTATUS         0x11U
#define ARM_MEMAP_DMI_ABSTRACTCS       0x16U
#define ARM_MEMAP_DMI_SBCS             0x38U
#define ARM_MEMAP_DMI_DMCONTROL_ACTIVE 0x00000001UL
#define ARM_MEMAP_DMI_DMCONTROL_CLRRST 0x00000004UL
#define ARM_MEMAP_DMI_DMCONTROL_SETRST 0x00000008UL
#define ARM_MEMAP_DMI_DMSTATUS_ALLHALT (1UL << 9)

typedef struct arm_memap_dmi_stats {
    uint32_t dpidr;
    uint32_t tar_writes;
    uint32_t tar_hits;
    uint32_t burst_calls;
    uint32_t burst_words;
    uint32_t cache_invalidations;
    uint32_t power_ups;
    bool acquired;
    bool tar_valid;
    uint32_t cached_tar;
} arm_memap_dmi_stats_t;

#if PROBEX_ENABLE_ARM && PROBEX_ENABLE_RISCV
/** Acquire SWD, probe any valid DPIDR, power up DP, and configure AP#0 (32-bit, AddrInc=Off). */
probex_status_t arm_memap_dmi_acquire(uint32_t clock_hz);
/** Release SWD ownership and clear cached AP/TAR state. */
void arm_memap_dmi_release(void);
/** Invalidate the cached AP#0 TAR and CSW state (call on reset/reconnect/error). */
void arm_memap_dmi_invalidate_cache(void);
/** Re-probe SWD, ensure DP is powered up, and re-configure AP#0 CSW (32-bit, AddrInc=Off). */
probex_status_t arm_memap_dmi_probe_and_power_up(void);
/** Clear DP sticky errors, invalidate TAR cache, and return synthetic DTMCS if requested. */
probex_status_t arm_memap_dmi_reset_pipeline(uint32_t *dtmcs);
/** Re-read DPIDR on the live SWD link and validate it against the discovered value. */
probex_status_t arm_memap_dmi_verify_presence(uint32_t *scanned_dpidr);
/** Return the DPIDR captured during acquire/probe (0 if not probed). */
uint32_t arm_memap_dmi_dpidr(void);
/** Read a 32-bit RISC-V DM register mapped at AP#0 offset (dm_reg * 4), with TAR caching. */
probex_status_t arm_memap_dmi_read(uint32_t dm_reg, uint32_t *data);
/** Write a 32-bit RISC-V DM register mapped at AP#0 offset (dm_reg * 4), with TAR caching. */
probex_status_t arm_memap_dmi_write(uint32_t dm_reg, uint32_t data);
/** High-speed burst read or write against a fixed DM register (e.g. SBDATA0 = 0x3C -> TAR 0xF0). */
probex_status_t arm_memap_dmi_burst(uint32_t dm_reg, uint32_t words, const uint8_t *write_data,
                                    uint8_t *read_data, uint32_t *done_words);
/** Execute one DMI read or write and map the status to a RISC-V DTM DMI response code (0/2/3). */
probex_status_t arm_memap_dmi_dmi_op(bool write, uint32_t address, uint32_t write_data,
                                     uint32_t *read_data, uint8_t *dmi_resp);
/** Execute a burst stream read or write with optional trailing SBCS capture. */
probex_status_t arm_memap_dmi_stream_xfer(uint32_t address, uint32_t words, const uint8_t *write_data,
                                          uint8_t *read_data, size_t *accepted_words, uint32_t *trailing_sbcs);
/** Execute a direct DATA0 burst or ABSTRACTCS-polled stream over ARM_MEMAP_DMI. */
probex_status_t arm_memap_dmi_data0_stream(uint8_t *read_data, const uint8_t *write_data, size_t words,
                                           uint32_t busy_mask, uint32_t error_mask, unsigned poll_limit,
                                           uint32_t *abstractcs, uint32_t *activity_epoch);
/** Whether the active board supports physical nRESET for ARM_MEMAP_DMI connect-under-reset. */
bool arm_memap_dmi_under_reset_supported(void);
/** UnderReset phase 1: assert nRESET low, ensure DAP/AP#0 ready, write DMCONTROL 0x1 -> 0x9. */
probex_status_t arm_memap_dmi_under_reset_prepare(void);
/** UnderReset phase 2: release nRESET high. */
probex_status_t arm_memap_dmi_under_reset_deassert(void);
/** UnderReset phase 3: write DMCONTROL 0x5 (clrresethaltreq) and check DMSTATUS.allhalted. */
probex_status_t arm_memap_dmi_under_reset_observe(uint32_t *dmstatus_out);
/** UnderReset cleanup: ensure nRESET released, clear setresethaltreq (DMCONTROL = 0x5), drop cache. */
probex_status_t arm_memap_dmi_under_reset_cleanup(void);
/** Complete single-shot UnderReset (setresethaltreq) sequence with settle delay (default 10 ms). */
probex_status_t arm_memap_dmi_connect_under_reset(uint32_t settle_us, uint32_t *dmstatus_out);
/** Return a snapshot of bridge counters and TAR cache state (for diagnostics and unit tests). */
void arm_memap_dmi_get_stats(arm_memap_dmi_stats_t *stats);
#else
static inline probex_status_t arm_memap_dmi_acquire(uint32_t clock_hz)
{
    (void)clock_hz;
    return PROBER_STATUS_UNAVAILABLE;
}
static inline void arm_memap_dmi_release(void) {}
static inline void arm_memap_dmi_invalidate_cache(void) {}
static inline probex_status_t arm_memap_dmi_probe_and_power_up(void)
{
    return PROBER_STATUS_UNAVAILABLE;
}
static inline probex_status_t arm_memap_dmi_reset_pipeline(uint32_t *dtmcs)
{
    (void)dtmcs;
    return PROBER_STATUS_UNAVAILABLE;
}
static inline probex_status_t arm_memap_dmi_verify_presence(uint32_t *scanned_dpidr)
{
    (void)scanned_dpidr;
    return PROBER_STATUS_UNAVAILABLE;
}
static inline uint32_t arm_memap_dmi_dpidr(void) { return 0U; }
static inline probex_status_t arm_memap_dmi_read(uint32_t dm_reg, uint32_t *data)
{
    (void)dm_reg;
    (void)data;
    return PROBER_STATUS_UNAVAILABLE;
}
static inline probex_status_t arm_memap_dmi_write(uint32_t dm_reg, uint32_t data)
{
    (void)dm_reg;
    (void)data;
    return PROBER_STATUS_UNAVAILABLE;
}
static inline probex_status_t arm_memap_dmi_burst(uint32_t dm_reg, uint32_t words, const uint8_t *write_data,
                                                  uint8_t *read_data, uint32_t *done_words)
{
    (void)dm_reg;
    (void)words;
    (void)write_data;
    (void)read_data;
    if (done_words != NULL)
        *done_words = 0U;
    return PROBER_STATUS_UNAVAILABLE;
}
static inline probex_status_t arm_memap_dmi_dmi_op(bool write, uint32_t address, uint32_t write_data,
                                                   uint32_t *read_data, uint8_t *dmi_resp)
{
    (void)write;
    (void)address;
    (void)write_data;
    (void)read_data;
    if (dmi_resp != NULL)
        *dmi_resp = 2U;
    return PROBER_STATUS_UNAVAILABLE;
}
static inline probex_status_t arm_memap_dmi_stream_xfer(uint32_t address, uint32_t words, const uint8_t *write_data,
                                                        uint8_t *read_data, size_t *accepted_words,
                                                        uint32_t *trailing_sbcs)
{
    (void)address;
    (void)words;
    (void)write_data;
    (void)read_data;
    if (accepted_words != NULL)
        *accepted_words = 0U;
    (void)trailing_sbcs;
    return PROBER_STATUS_UNAVAILABLE;
}
static inline probex_status_t arm_memap_dmi_data0_stream(uint8_t *read_data, const uint8_t *write_data, size_t words,
                                                         uint32_t busy_mask, uint32_t error_mask, unsigned poll_limit,
                                                         uint32_t *abstractcs, uint32_t *activity_epoch)
{
    (void)read_data;
    (void)write_data;
    (void)words;
    (void)busy_mask;
    (void)error_mask;
    (void)poll_limit;
    (void)abstractcs;
    (void)activity_epoch;
    return PROBER_STATUS_UNAVAILABLE;
}
static inline bool arm_memap_dmi_under_reset_supported(void)
{
    return false;
}
static inline probex_status_t arm_memap_dmi_under_reset_prepare(void)
{
    return PROBER_STATUS_UNAVAILABLE;
}
static inline probex_status_t arm_memap_dmi_under_reset_deassert(void)
{
    return PROBER_STATUS_UNAVAILABLE;
}
static inline probex_status_t arm_memap_dmi_under_reset_observe(uint32_t *dmstatus_out)
{
    (void)dmstatus_out;
    return PROBER_STATUS_UNAVAILABLE;
}
static inline probex_status_t arm_memap_dmi_under_reset_cleanup(void)
{
    return PROBER_STATUS_UNAVAILABLE;
}
static inline probex_status_t arm_memap_dmi_connect_under_reset(uint32_t settle_us, uint32_t *dmstatus_out)
{
    (void)settle_us;
    (void)dmstatus_out;
    return PROBER_STATUS_UNAVAILABLE;
}
static inline void arm_memap_dmi_get_stats(arm_memap_dmi_stats_t *stats)
{
    if (stats != NULL) {
        *stats = (arm_memap_dmi_stats_t){0};
    }
}
#endif

#endif /* PROBEX_ARM_MEMAP_DMI_H */
