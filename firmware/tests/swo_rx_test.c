/* SPDX-License-Identifier: BSD-3-Clause */
#include "swo_rx_model.h"

void cdc_uart_bridge_reset(void)
{
    s_session_reset_requested = true;
}

static probex_session_t session = {.hello_complete = true, .host_max_rx_body = PROBER_MAX_WIRE_PAYLOAD};
static tunnel_reply_t reply;
static uint8_t *const out = reply.body;

static unsigned command(unsigned op, unsigned arg)
{
    uint8_t body[5] = {op};
    probex_store_le32(body + 1, arg);
    tunnel_frame_t request = {.tunnel_id = 0x03, .opcode = 0x11, .body = body, .body_length = sizeof(body)};
    unsigned rc = handle_swo(&session, &request, &reply);
    assert(!locked && reply.opcode == 0x11 && reply.status == rc);
    if (rc)
        assert(!reply.body_length);
    else
        assert(out[0] == 1 && out[1] == op && probex_load_le32(out + 20) == 8192);
    return rc;
}
int main(void)
{
    assert(PROBER_TUNNEL_ARM == 0x03 && ARM_OP_SWO == 0x11);
    assert(handle_swo(&session, &(tunnel_frame_t){.body_length = 4}, &reply) == PROBER_STATUS_LENGTH_MISMATCH);
    s_uart_dma_polled = true;
    for (unsigned profile = 0; profile <= 7; profile++) {
        if (profile == AKALINK_LITE)
            continue;
        board.profile_id = profile;
        for (unsigned op = 0; op <= SWO_RELEASE; op++)
            assert(command(op, 2000000) == PROBER_STATUS_UNAVAILABLE);
    }
    assert(!polled && !pin && !baud);
    board.profile_id = AKALINK_LITE;
    s_uart_dma_polled = false;
    jtag = true;
    assert(!command(SWO_CAPS, 0));
    assert(command(SWO_START, 2000000) == PROBER_STATUS_RESOURCE_CONFLICT);
    jtag = false;
    conflict = true;
    assert(command(SWO_START, 2000000) == PROBER_STATUS_RESOURCE_CONFLICT);
    conflict = false;
    s_uart_rx_loan_length = true;
    assert(command(SWO_START, 2000000) == PROBER_STATUS_BUSY);
    s_uart_rx_loan_length = false;
    s_uart_tx_dma_active = true;
    assert(command(SWO_START, 2000000) == PROBER_STATUS_BUSY);
    s_uart_tx_dma_active = false;
    assert(!command(SWO_CAPS, 0) && !pin && probex_load_le32(out + 8) == 8000000);
    assert(command(SWO_START, 0) == PROBER_STATUS_INVALID_ARGUMENT);
    assert(command(SWO_START, 8000001) == PROBER_STATUS_INVALID_ARGUMENT);
    assert(command(SWO_RELEASE + 1, 0) == PROBER_STATUS_INVALID_ARGUMENT);
    session.host_max_rx_body = SWO_HEADER;
    assert(command(SWO_START, 2000000) == PROBER_STATUS_OVERFLOW);
    session.host_max_rx_body = PROBER_MAX_WIRE_PAYLOAD;
    s_dtr = true;
    assert(command(SWO_START, 2000000) == PROBER_STATUS_BUSY && !pin);
    s_dtr = false;
    produced = UINT32_MAX - 512;
    assert(!command(SWO_START, 2000000) && pin && probex_load_le32(out + 8) == 2000000);
    unsigned id = probex_load_le32(out + 4);
    assert(id && command(SWO_READ, id + 1) == PROBER_STATUS_INVALID_STATE);
    assert(!command(SWO_READ, id) && reply.body_length == 24);
    tc_pending = true;
    assert(!command(SWO_READ, id) && polled == 1 && !tc_pending);
    assert(probex_swo_owned() && command(SWO_START, 2000000) == PROBER_STATUS_BUSY);
    s_dtr = true; /* DTR asserted during capture is replayed on release. */
    unsigned consumed = 0;
    s_uart_dma_polled = true;
    for (unsigned block = 0; block < 2048; block++) {
        for (unsigned i = 0; i < 8192; i++) {
            s_uart_rx_dma_buffer[produced++ & 8191] = (uint8_t)(i + block);
        }
        unstable = true;
        assert(command(SWO_READ, id) == PROBER_STATUS_BUSY);
        unstable = false;
        assert(!command(SWO_STATUS, id) && probex_load_le32(out + 16) == 8192);
        if (block == 2047) {
            assert(!command(SWO_STOP, id) && out[3] == 2);
            produced += 5;
        }
        for (unsigned part = 0; part < 2; part++) {
            assert(!command(SWO_READ, id) && reply.body_length == SWO_HEADER + SWO_MAX_CHUNK && !out[2]);
            assert(probex_load_le32(out + 12) == consumed && probex_load_le32(out + 16) == 4096 * (1 - part));
            for (unsigned i = 0; i < 4096; i++)
                assert(out[SWO_HEADER + i] == (uint8_t)(i + block));
            consumed += 4096;
        }
    }
    assert(polled && !command(SWO_READ, id) && reply.body_length == 24);
    assert(!command(SWO_STOP, id) && out[3] == 2 && !probex_load_le32(out + 16));
    assert(halted && probex_swo_owned() && pin && !cdc_dtr);
    conflict = true;
    assert(!command(SWO_RELEASE, id) && !pin && baud == 115200);
    assert(!halted && !probex_swo_owned() && cdc_dtr && out[3] == 0);
    conflict = s_dtr = false;
    assert(command(SWO_START, 2000000) == PROBER_STATUS_BUSY);
    s_session_reset_requested = false; /* foreground CDC reset completed */
    assert(!command(SWO_START, 2000000) && swo.id != id);
    id = swo.id;
    /* Repeat the same DMA pattern for a full 32-bit capture offset.
     * Shorten the last transfer to exercise a split read across zero. */
    for (uint64_t offset = 0; offset < (UINT64_C(1) << 32); offset += SWO_MAX_CHUNK) {
        const unsigned n = offset + SWO_MAX_CHUNK > UINT32_MAX ? SWO_MAX_CHUNK - 2 : SWO_MAX_CHUNK;
        produced += n;
        assert(!command(SWO_READ, id) && reply.body_length == SWO_HEADER + n && !out[2]);
        assert(probex_load_le32(out + 12) == offset && !probex_load_le32(out + 16));
    }
    produced += 5;
    session.host_max_rx_body = SWO_HEADER + 3;
    assert(!command(SWO_READ, id) && probex_load_le32(out + 12) == UINT32_MAX - 1);
    assert(reply.body_length == SWO_HEADER + 3 && probex_load_le32(out + 16) == 2);
    assert(!command(SWO_READ, id) && probex_load_le32(out + 12) == 1);
    ++s_stats.uart_rx_overrun_errors;
    ++s_stats.uart_rx_framing_errors;
    s_uart_rx_dma_fault = true;
    assert(!command(SWO_STATUS, swo.id) && out[2] == 7);
    probex_swo_reset();
    assert(s_session_reset_requested);
    assert(command(SWO_READ, id) == PROBER_STATUS_INVALID_STATE);
    uart_lock();
    swo_release();
    uart_unlock(1);
    assert(!pin && baud == 115200 && !swo.state && !s_uart_rx_dma_fault);
    s_session_reset_requested = false;
    assert(!command(SWO_START, 2000000) && swo.id != id);
    assert(!command(SWO_RELEASE, swo.id));
    puts("PASS SWO DMA model: 16 MiB pattern + 4 GiB stream, ring and uint32 wrap, BUSY, frozen tail, errors, reset and CDC restore");
}
