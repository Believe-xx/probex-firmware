/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Host C11 unit tests for AG32 FPGA Command Streamer driver (`ag32_dbg_fpga.c`)
 * and automatic MAGIC probing / fallback detection.
 */
#include "ag32_dbg_fpga.h"
#include "board_pins.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#if PROBEX_ENABLE_CJTAG
#include "ag32_dbg_gpio.h"
#include "board_hal.h"
#include "cjtag_gpio.h"
/* Minimal host stubs for testing ag32_cjtag.c wire-level OScan1 behavior. */
typedef bool (*ag32_cjtag_mock_pin_fn_t)(bool tck, bool tmsc_oe, bool tmsc_out);
extern void ag32_cjtag_test_set_mock(ag32_cjtag_mock_pin_fn_t fn);

bool probex_usb_protocol_reset_pending(void) { return false; }
void probex_board_debug_pins_release(void) {}
void probex_board_debug_pins_emergency_disable(void) {}
uint32_t probex_pal_cycles_hz(void) { return 160000000UL; }
ag32_dbg_fpga_t *ag32_board_fpga_ctx(void) { return NULL; }
ag32_dbg_gpio_t *ag32_board_gpio_ctx(void) { return NULL; }
bool jtag_tap_scan_dr_41_idle(const uint8_t tdi[6], uint8_t tdo[6], uint32_t idle)
{
    return cjtag_gpio_tap_backend()->scan_dr_41_idle(tdi, tdo, idle);
}
bool jtag_tap_scan_dr_41_idle_status(const uint8_t tdi[6], uint8_t *status, uint32_t idle)
{
    uint8_t tdo[6] = { 0 };
    if (!jtag_tap_scan_dr_41_idle(tdi, tdo, idle)) {
        return false;
    }
    if (status != NULL) {
        *status = (uint8_t)(tdo[0] & 3U);
    }
    return true;
}

typedef struct {
    bool     prev_tck;
    bool     prev_tmsc;
    bool     prev_valid;
    unsigned escape_edges;
    unsigned oscan_slot;
    bool     capture_oscan;
    unsigned logical_bits;
    uint8_t  rec_tdi[64];
    uint8_t  rec_tms[64];
    uint8_t  resp_tdo[64];
    bool     cur_ntdi;
    bool     cur_tms;
} cjtag_wire_sim_t;

static cjtag_wire_sim_t s_cj_sim;

static bool cjtag_wire_sim_cb(bool tck, bool tmsc_oe, bool tmsc_out)
{
    /* Count TMSC transitions while TCKC stays high (escape sequence check). */
    if (s_cj_sim.prev_valid && s_cj_sim.prev_tck && tck && tmsc_oe && (tmsc_out != s_cj_sim.prev_tmsc)) {
        ++s_cj_sim.escape_edges;
    }

    bool drive_back = false;
    if (s_cj_sim.capture_oscan) {
        if (!tck && !tmsc_oe && s_cj_sim.oscan_slot == 2U && s_cj_sim.logical_bits < 64U) {
            drive_back = (s_cj_sim.resp_tdo[s_cj_sim.logical_bits] != 0U);
        }
        if (s_cj_sim.prev_valid && !s_cj_sim.prev_tck && tck) {
            /* Rising edge of TCKC advances OScan1 slot 0 (nTDI) -> 1 (TMS) -> 2 (TDO). */
            if (s_cj_sim.oscan_slot == 0U) {
                assert(tmsc_oe);
                s_cj_sim.cur_ntdi = tmsc_out;
                s_cj_sim.oscan_slot = 1U;
            } else if (s_cj_sim.oscan_slot == 1U) {
                assert(tmsc_oe);
                s_cj_sim.cur_tms = tmsc_out;
                s_cj_sim.oscan_slot = 2U;
            } else {
                assert(!tmsc_oe); /* Target owns TMSC on slot 2 (TDO) */
                if (s_cj_sim.logical_bits < 64U) {
                    s_cj_sim.rec_tdi[s_cj_sim.logical_bits] = s_cj_sim.cur_ntdi ? 0U : 1U;
                    s_cj_sim.rec_tms[s_cj_sim.logical_bits] = s_cj_sim.cur_tms  ? 1U : 0U;
                }
                ++s_cj_sim.logical_bits;
                s_cj_sim.oscan_slot = 0U;
            }
        }
    }

    s_cj_sim.prev_tck   = tck;
    s_cj_sim.prev_tmsc  = tmsc_out;
    s_cj_sim.prev_valid = true;
    return drive_back;
}

static void test_cjtag_oscan1_wire_protocol(void)
{
    uint32_t bm[4] = { 0 };
    assert(cjtag_gpio_is_available());
    cjtag_gpio_get_supported_frequency_bitmap(bm);
    assert(bm[0] == 0x1EU); /* 1..4 MHz */
    assert(bm[3] == ((1U << 5) | (1U << 11))); /* 100 kHz, 500 kHz */

    assert(!cjtag_gpio_acquire(5000000U)); /* > 4 MHz rejected */
    assert(cjtag_gpio_acquire(4000000U));
    assert(cjtag_gpio_is_acquired());
    assert(cjtag_gpio_get_clock_hz() == 4000000U);

    memset(&s_cj_sim, 0, sizeof(s_cj_sim));
    ag32_cjtag_test_set_mock(cjtag_wire_sim_cb);

    /* 1. Escape sequence (10 edges with TCKC held high) */
    assert(cjtag_gpio_escape_sequence(10U));
    assert(s_cj_sim.escape_edges == 10U);

    /* 2. Full OScan1 long-form activation sequence (10-edge + 7-edge escapes) */
    memset(&s_cj_sim, 0, sizeof(s_cj_sim));
    assert(cjtag_gpio_reenter());
    assert(s_cj_sim.escape_edges == 17U);

    /* 3. Packed 2-bit {TMS, TDI} execution & OScan1 nTDI/TMS/TDO bit-exact roundtrip */
    memset(&s_cj_sim, 0, sizeof(s_cj_sim));
    s_cj_sim.capture_oscan = true;
    const uint8_t exp_tdo[12] = { 1, 0, 1, 1, 0, 1, 0, 0, 1, 1, 0, 1 };
    memcpy(s_cj_sim.resp_tdo, exp_tdo, sizeof(exp_tdo));
    uint8_t cycles[3] = { 0 };
    const uint8_t exp_tdi[12] = { 1, 1, 0, 1, 0, 0, 1, 0, 1, 0, 1, 1 };
    const uint8_t exp_tms[12] = { 0, 1, 0, 0, 1, 1, 0, 1, 0, 0, 1, 0 };
    for (size_t i = 0U; i < 12U; ++i) {
        cycles[i >> 2] |= (uint8_t)((exp_tdi[i] | (exp_tms[i] << 1)) << ((i & 3U) * 2U));
    }
    uint8_t got_tdo[2] = { 0 };
    assert(cjtag_gpio_execute(cycles, got_tdo, 12U));
    assert(s_cj_sim.logical_bits == 12U && s_cj_sim.oscan_slot == 0U);
    for (size_t i = 0U; i < 12U; ++i) {
        assert(s_cj_sim.rec_tdi[i] == exp_tdi[i]);
        assert(s_cj_sim.rec_tms[i] == exp_tms[i]);
        assert(((got_tdo[i >> 3] >> (i & 7U)) & 1U) == exp_tdo[i]);
    }

    /* 4. Zero-Bit-Scans: TMS = 1,0,1,1,0 repeated */
    memset(&s_cj_sim, 0, sizeof(s_cj_sim));
    s_cj_sim.capture_oscan = true;
    assert(cjtag_gpio_zero_bit_scans(2U));
    assert(s_cj_sim.logical_bits == 10U);
    const uint8_t zbs[5] = { 1, 0, 1, 1, 0 };
    for (size_t i = 0U; i < 10U; ++i) {
        assert(s_cj_sim.rec_tms[i] == zbs[i % 5U]);
        assert(s_cj_sim.rec_tdi[i] == 0U);
    }

    /* 5. 41-bit DMI scan (3 prefix + 41 shift + 2 suffix + 3 extra idle = 49 logical clocks) */
    memset(&s_cj_sim, 0, sizeof(s_cj_sim));
    s_cj_sim.capture_oscan = true;
    const uint64_t req41 = 0x1A5A5A5A55ULL;
    const uint64_t rsp41 = 0x155AA33CC1ULL;
    for (unsigned i = 0U; i < 41U; ++i) {
        s_cj_sim.resp_tdo[3U + i] = (uint8_t)((rsp41 >> i) & 1U);
    }
    uint8_t tdi6[6] = { 0 }, tdo6[6] = { 0 };
    memcpy(tdi6, &req41, 6U);
    jtag_dmi_stream_backend_t dmi;
    assert(cjtag_gpio_bind_dmi_stream_backend(&dmi));
    assert(dmi.scan_data(tdi6, tdo6, 3U));
    assert(s_cj_sim.logical_bits == 49U);
    assert(s_cj_sim.rec_tms[0] == 1U && s_cj_sim.rec_tms[1] == 0U && s_cj_sim.rec_tms[2] == 0U);
    assert(s_cj_sim.rec_tms[43] == 1U && s_cj_sim.rec_tms[44] == 1U && s_cj_sim.rec_tms[45] == 0U);
    uint64_t got41 = 0U;
    memcpy(&got41, tdo6, 6U);
    assert(got41 == rsp41);

    cjtag_gpio_release();
    assert(!cjtag_gpio_is_acquired());
    ag32_cjtag_test_set_mock(NULL);
}
#endif

static void test_magic_probe_and_fallback_detection(void)
{
    agpx_regs_t mock;
    memset(&mock, 0, sizeof(mock));

    ag32_dbg_fpga_t ctx;
    /* Absent bitstream (MAGIC != AGPX_MAGIC_VAL) must cleanly mark present=false */
    ag32_dbg_fpga_init(&ctx, (uintptr_t)&mock);
    assert(!ctx.present);
    assert(ag32_dbg_fpga_configure(&ctx, AGPX_MODE_SWD, 30000000U, false, 255U) == 0U);

    /* Present AGPX bitstream must expose capabilities and clock divider accurately */
    mock.MAGIC  = AGPX_MAGIC_VAL;
    mock.CAPS   = (1UL << 24) | (512UL << 12) | (255UL << 4) | 0xFUL;
    mock.FAB_HZ = 120000000UL;
    mock.FIFO_LVL = 0x000000FFUL; /* tx_free=255, rx_avail=0 */
    assert(ag32_dbg_fpga_probe(&ctx));
    assert(ctx.present);
    assert(ctx.fab_hz == 120000000UL);
    assert(ctx.tx_depth_w == 256U);
    assert(ctx.rx_depth_w == 512U);

    /* 30 MHz SWD @ 120 MHz fab_clk -> eff_div = 1 */
    const uint32_t act_30m = ag32_dbg_fpga_configure(&ctx, AGPX_MODE_SWD, 30000000U, false, 255U);
    assert(act_30m == 30000000U);
    assert(ctx.clk_div == 1U);
    assert(mock.CMD_PUSH == agpx_cmd_cfg(1U, AGPX_MODE_SWD, 0U, 0U, 255U));

    /* 4 MHz SWD @ 120 MHz fab_clk -> eff_div = 14 */
    const uint32_t act_4m = ag32_dbg_fpga_configure(&ctx, AGPX_MODE_SWD, 4000000U, true, 0U);
    assert(act_4m == 4000000U);
    assert(ctx.clk_div == 14U);
    assert(mock.CMD_PUSH == agpx_cmd_cfg(14U, AGPX_MODE_SWD, 1U, 0U, 0U));

    /* 10 MHz 2-wire RVSWD (4-phase) @ 120 MHz -> div = 2 */
    const uint32_t act_rv = ag32_dbg_fpga_configure(&ctx, AGPX_MODE_RVSWD, 10000000U, false, 0U);
    assert(act_rv == 10000000U);
    assert(ctx.clk_div == 2U);
}

static void test_command_word_encoding_and_pins(void)
{
    assert(agpx_cmd_nop(0x1234U, 1U) == 0x01001234UL);
    assert(agpx_cmd_swd_xfer(1U, 1U, 0U, 0x9FU, 4U) == 0x4C9F0003UL);
    assert(agpx_cmd_swd_xfer(0U, 1U, 0U, 0xBBU, 4U) == 0x44BB0003UL);
    assert(agpx_cmd_jtag_shift(1U, 1U, 0U, 32U) == 0x5C00001FUL);
    assert(agpx_cmd_jtag_tms(5U, 0x1FU) == 0x6200001FUL);
    assert(agpx_cmd_jtag_pair(1U, 16U) == 0x7800000FUL);
    assert(agpx_cmd_rvswd(2U, 0U, 1U, 0x04U) == 0x89000004UL);
    assert(agpx_cmd_pace(1U, 0U) == 0x91000000UL);

    agpx_regs_t mock;
    memset(&mock, 0, sizeof(mock));
    mock.MAGIC    = AGPX_MAGIC_VAL;
    mock.FAB_HZ   = 120000000UL;
    mock.FIFO_LVL = 0x000100FFUL; /* tx_free=255, rx_avail=1 */
    mock.PINS     = AGPX_PIN_IN_SWCLK | AGPX_PIN_IN_SWDIO | AGPX_PIN_IN_TDO | AGPX_PIN_IN_NRST;

    ag32_dbg_fpga_t ctx;
    ag32_dbg_fpga_init(&ctx, (uintptr_t)&mock);
    assert(ctx.present);

    uint8_t sample = 0U;
    assert(ag32_dbg_fpga_swj_pins(&ctx, true, 0x83U, 0x83U, &sample));
    assert((sample & 0x8BU) == 0x8BU); /* SWCLK | SWDIO | TDO | nRST */
    assert((mock.PINS & AGPX_PIN_RAW_EN) != 0U);

    /* Hardware-paced start encodes loop length and enables loop + run */
    const uint32_t loop_cmds[3] = {
        agpx_cmd_cfg(1U, AGPX_MODE_SWD, 0U, 0U, 255U),
        agpx_cmd_pace(1U, 0U),
        agpx_cmd_swd_xfer(1U, 0U, 0U, 0x9FU, 1U),
    };
    assert(ag32_dbg_fpga_paced_start(&ctx, 350U, 4U, loop_cmds, 3U));
    assert(mock.PACE_PERIOD == 350U);
    assert(mock.LOOP_COUNT == 4U);
    assert(mock.CTRL == ((3UL << 4) | AGPX_CTRL_LOOP_EN | AGPX_CTRL_RUN_EN));
    /* Hardware width guards (4-bit loop_len, 8-bit loop_count, 16-bit pace_period) */
    assert(!ag32_dbg_fpga_paced_start(&ctx, 350U, 4U, loop_cmds, 16U));
    assert(!ag32_dbg_fpga_paced_start(&ctx, 350U, 256U, loop_cmds, 3U));
    assert(!ag32_dbg_fpga_paced_start(&ctx, 70000U, 4U, loop_cmds, 3U));

    /* Runtime 8-pin legacy Crossbar (PIN_MUX @ 0x30) & 16-pin extended PIN_MUX_EXT0/1 (0x34/0x38) */
    assert(agpx_pin_mux(0U, 1U, 2U, 3U, 4U, 5U, 6U) == AGPX_PIN_MUX_DEFAULT);
    const uint32_t swapped = agpx_pin_mux(7U, 1U, 2U, 3U, 4U, 5U, 6U);
    assert(swapped == 006543217UL);
    assert(ag32_dbg_fpga_set_pin_mux(&ctx, swapped));
    assert(ag32_dbg_fpga_get_pin_mux(&ctx) == swapped);

    mock.PIN_MUX_EXT0 = 0x1234U;
    mock.PIN_MUX_EXT1 = 0U;
    assert(ag32_dbg_fpga_probe(&ctx));
    assert(ag32_dbg_fpga_num_pads(&ctx) == 8U);
    assert(ag32_dbg_fpga_set_pin_mux_ext(&ctx, 0U, 1U, 2U, 3U, 4U, 5U, 6U));
    assert(!ag32_dbg_fpga_set_pin_mux_ext(&ctx, 8U, 1U, 2U, 3U, 4U, 5U, 6U));
    assert(mock.PIN_MUX == AGPX_PIN_MUX_DEFAULT);
    assert(mock.PIN_MUX_EXT0 == 0x1234U && mock.PIN_MUX_EXT1 == 0U);

    mock.PIN_MUX_EXT1 = (16UL << 24);
    assert(ag32_dbg_fpga_probe(&ctx));
    assert(ag32_dbg_fpga_num_pads(&ctx) == 16U);
    assert(ag32_dbg_fpga_set_pin_mux_ext(&ctx, 15U, 12U, 13U, 14U, 4U, AGPX_PAD_DISABLED, AGPX_PAD_DISABLED));
    assert(mock.PIN_MUX_EXT0 == agpx_pin_mux_ext0(15U, 12U, 13U, 14U));
    assert(mock.PIN_MUX_EXT1 == agpx_pin_mux_ext1(4U, AGPX_PAD_DISABLED, AGPX_PAD_DISABLED));

    /* Binary-patchable AG32PINS config CRC32 & physical-pin-to-pad lookup */
    const uint8_t l48_pads[16] = { 10U, 11U, 12U, 13U, 14U, 15U, 16U, 17U, 18U, 19U, 21U, 22U, 35U, 38U, 39U, 29U };
    assert(ag32_pin_to_pad(l48_pads, 16U, 21U, 0U) == 10U);
    assert(ag32_pin_to_pad(l48_pads, 16U, 39U, 0U) == 14U);
    assert(ag32_pin_to_pad(l48_pads, 16U, 0U,  0U) == AGPX_PAD_DISABLED);
    ag32_pin_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.magic0     = AG32_PINCFG_MAGIC0;
    cfg.magic1     = AG32_PINCFG_MAGIC1;
    cfg.version    = AG32_PINCFG_VERSION;
    cfg.package_id = AG32_PKG_ID_L48;
    cfg.num_pads   = 16U;
    cfg.pin_swclk  = 21U;
    cfg.pin_swdio  = 22U;
    assert(ag32_pincfg_valid(&cfg)); /* crc32 == 0 default accepted */
    cfg.crc32 = ag32_pincfg_crc32((const uint8_t *)&cfg, offsetof(ag32_pin_config_t, crc32));
    assert(ag32_pincfg_valid(&cfg));
    cfg.pin_swclk = 10U;
    assert(!ag32_pincfg_valid(&cfg)); /* corrupted byte rejected */

    /* Fast single-word SWD path: write OK, read OK (2 RX words), and read WAIT abort (1 RX word) */
    uint32_t swd_w = 0x12345678UL;
    uint8_t swd_ack = 0U;
    mock.STAT     = 0U;
    mock.FIFO_LVL = 0x000100FFUL;
    mock.RSP_POP  = 0xA5000011UL; /* words=1, ack=OK(1) */
    assert(ag32_dbg_fpga_swd_xfer_word(&ctx, 0xBBU, false, &swd_w, &swd_ack));
    assert(swd_ack == 1U);

    mock.FIFO_LVL = 0x000200FFUL;
    mock.RSP_POP  = 0xA5000011UL;
    swd_w = 0U;
    swd_ack = 0U;
    assert(ag32_dbg_fpga_swd_xfer_word(&ctx, 0x9FU, true, &swd_w, &swd_ack));
    assert(swd_ack == 1U && swd_w == 0xA5000011UL);

    mock.FIFO_LVL = 0x000100FFUL;
    mock.RSP_POP  = 0xA5000002UL; /* words=0, ack=WAIT(2) */
    swd_ack = 0U;
    assert(!ag32_dbg_fpga_swd_xfer_word(&ctx, 0x9FU, true, &swd_w, &swd_ack));
    assert(swd_ack == 2U);

    /* Zero-stat pipelined read path (ack == NULL): 1 RX word only, flag_push_stat=0 */
    mock.FIFO_LVL = 0x000100FFUL;
    mock.RSP_POP  = 0xCAFEBABEUL;
    swd_w = 0U;
    assert(ag32_dbg_fpga_swd_xfer_word(&ctx, 0x9FU, true, &swd_w, NULL));
    assert(swd_w == 0xCAFEBABEUL);
    assert(mock.CMD_PUSH == agpx_cmd_swd_xfer(1U, 0U, 0U, 0x9FU, 1U));
}

int main(void)
{
    test_magic_probe_and_fallback_detection();
    test_command_word_encoding_and_pins();
#if PROBEX_ENABLE_CJTAG
    test_cjtag_oscan1_wire_protocol();
#endif
    printf("ag32_fpga_stream_test: ALL PASS\n");
    return 0;
}
