/* SPDX-License-Identifier: BSD-3-Clause
 * Host protocol engine with pipe-backed USB endpoints and deterministic DMA. */
#include "swo_rx_model.h"
#include <stdlib.h>
#include <string.h>

static const char *mode;
static uint8_t packet[PROBER_MAX_FRAME_SIZE];
static size_t consumed, available;
static bool ready, submitted;

/* Route only the ARM entry to the instrumented SWO handler. Control, parser,
 * dispatch, response queue and after-reply session reset run unmodified. */
static probex_status_t dispatch_swo(probex_session_t *, const tunnel_frame_t *, tunnel_reply_t *);
#define tunnel_arm_handle dispatch_swo
#include "tunnel_dispatch.c"
#undef tunnel_arm_handle
#include "akalink_swo_cdc.h"

size_t probex_usb_vendor_rx_peek(uint8_t **data)
{
    *data = packet + consumed;
    return available - consumed;
}

void probex_usb_vendor_rx_consume(size_t size)
{
    consumed += size;
    assert(consumed <= available);
}

void probex_usb_vendor_rx_flush(void) { consumed = available; }
bool probex_usb_vendor_tx_ready(void) { return ready; }

bool probex_usb_vendor_submit_slot(probex_vendor_tx_slot_t *slot, probex_bootloader_t reboot)
{
    assert(ready && !submitted && reboot == PROBEX_BOOTLOADER_NONE);
    assert(probex_vendor_tx_slot_pending() == slot);
    const probex_vendor_tx_usb_transfer_t tx = probex_vendor_tx_slot_prepare_usb(slot);
    assert(tx.frame && tx.length >= PROBER_FRAME_HEADER_SIZE);
    if (tx.frame[0] == PROBER_TUNNEL_CONTROL && tx.frame[6] == CONTROL_OP_RESET_SESSION) {
        assert(s_session.hello_complete && s_pending_reset_session == RESET_AFTER_REPLY && probex_swo_owned());
        assert(!s_session_reset_requested && !tx.frame[7]);
    }
    if (fwrite(tx.frame, 1, tx.length, stdout) != tx.length || fflush(stdout))
        exit(1);
    submitted = true;
    return probex_vendor_tx_slot_release_usb_hw(slot);
}

static void receive_bytes(unsigned count)
{
    assert(pin && !halted && swo.state == 1);
    assert(produced - s_uart_rx_consumed_bytes + count <= CDC_UART_RX_DMA_BUFFER_SIZE);
    for (unsigned i = 0; i < count; ++i)
        s_uart_rx_dma_buffer[produced++ & (CDC_UART_RX_DMA_BUFFER_SIZE - 1U)] = (uint8_t)i;
}

static probex_status_t dispatch_swo(probex_session_t *session, const tunnel_frame_t *frame, tunnel_reply_t *reply)
{
    assert(frame->tunnel_id == PROBER_TUNNEL_ARM && frame->opcode == ARM_OP_SWO && frame->body_length == 5U);
    const uint8_t op = frame->body[0];
    if (op == SWO_READ && swo.state == 1) {
        receive_bytes(CDC_UART_RX_DMA_BUFFER_SIZE);
        if (!strcmp(mode, "dma") || !strcmp(mode, "dma-release"))
            s_uart_rx_dma_fault = true;
    }
    if (op == SWO_STOP)
        receive_bytes(!strcmp(mode, "short-tail") ? 100U : 101U);
    if (op == SWO_RELEASE && (!strcmp(mode, "release") || !strcmp(mode, "dma-release"))) {
        /* Inject a stale ID without pre-scheduling CDC cleanup. Only the
         * real RESET_SESSION path should request that cleanup. */
        assert(probex_load_le32(frame->body + 1) == swo.id);
        uint8_t stale[5] = {SWO_RELEASE};
        probex_store_le32(stale + 1, swo.id + 1U);
        tunnel_frame_t request = *frame;
        request.body = stale;
        const probex_status_t rc = handle_swo(session, &request, reply);
        assert(rc == PROBER_STATUS_INVALID_STATE && probex_swo_owned());
        return rc;
    }
    const probex_status_t status = handle_swo(session, frame, reply);
    if (status != PROBER_STATUS_OK)
        return status;

    /* Corrupt only the frozen READ reply, before the real TX queue frames it. */
    if (op == SWO_READ && swo.state == 2 && reply->body_length > SWO_HEADER) {
        if (!strcmp(mode, "offset"))
            probex_store_le32(reply->body + 12, probex_load_le32(reply->body + 12) + 1U);
        if (!strcmp(mode, "lost-byte") && probex_load_le32(reply->body + 16) == 0U) {
            assert(reply->body_length == SWO_HEADER + 101U);
            --reply->body_length;
        }
    }
    return status;
}

static void poll_cdc(void)
{
    const unsigned before = resumes;
    const bool reset = s_session_reset_requested;
    const unsigned polls = cdc_polls;
    cdc_uart_bridge_poll(NULL);
    assert(!locked && !s_session_reset_requested);
    if (reset) {
        assert(resumes == before + 1 && !probex_swo_owned() && !pin && !halted);
        assert(!s_uart_rx_dma_fault && baud == 115200U && !s_uart_rx_discard_pending);
        assert(s_uart_rx_consumed_bytes == produced && cdc_dtr == s_dtr);
        assert(cdc_polls == polls + (s_dtr && s_configured));
    }
}

/* Test pipe events are out of band. No event byte enters the frame parser. */
static void host_event(int event)
{
    const unsigned before = cdc_polls;
    switch (event) {
    case '+':
    case '-':
        usbd_cdc_acm_set_dtr(0, 0, event == '+');
        assert(s_dtr == (event == '+'));
        poll_cdc();
        if (probex_swo_owned()) {
            assert(pin && !cdc_dtr && cdc_polls == before);
        } else {
            assert(cdc_dtr == s_dtr && cdc_polls == before + s_dtr);
        }
        break;
    case 'P': /* A previously deferred DTR must already be effective. */
        assert(!probex_swo_owned() && cdc_dtr && cdc_uart_bridge_is_open());
        poll_cdc();
        assert(cdc_polls == before + 1);
        break;
    case 'D':
        assert(pin && s_dtr && !cdc_dtr && s_session.hello_complete);
        if (swo.state == 1)
            receive_bytes(37U); /* Unread SWO must not leak into CDC. */
        assert(produced != s_uart_rx_consumed_bytes);
        usb_event_handler(0, USBD_EVENT_DISCONNECTED);
        assert(parked && !s_configured && !s_dtr && s_session_reset_requested);
        assert(s_usb_session == USB_SESSION_QUARANTINED && probex_usb_protocol_reset_pending());
        usbd_cdc_acm_set_dtr(0, 0, true); /* stale control transfer */
        assert(!s_dtr && s_diagnostics.usb_disconnects == 1);
        probex_protocol_engine_poll(NULL);
        assert(!s_session.hello_complete && !s_session.nonce && !probex_usb_protocol_reset_pending());
        poll_cdc();
        assert(!cdc_dtr && !cdc_uart_bridge_is_open() && before == cdc_polls);
        break;
    case 'C':
        assert(!s_configured && s_usb_session == USB_SESSION_QUARANTINED);
        probex_usb_on_hw_bus_reset();
        usb_event_handler(0, USBD_EVENT_CONFIGURED);
        assert(s_vendor_rx_reset_pending && s_protocol_reset_requested);
        probex_protocol_engine_poll(NULL);
        assert(!s_protocol_reset_requested && s_usb_session == USB_SESSION_CONFIGURED);
        /* Simulate USB controller endpoint rearming after engine reset. */
        s_vendor_rx_reset_pending = false;
        s_configured = true;
        poll_cdc();
        assert(!cdc_uart_bridge_is_open() && !cdc_dtr && before == cdc_polls);
        break;
    default:
        abort();
    }
    if (putchar(event) == EOF || fflush(stdout))
        exit(1);
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    mode = argv[1];
    board.profile_id = (uint8_t)atoi(argv[2]);
    s_uart_rx_produced = s_uart_rx_consumed_bytes = produced = UINT32_MAX - 511U;
    probex_protocol_engine_init();
    unsigned turns = 0;
    for (;;) {
        int event = getchar();
        if (event == EOF)
            break;
        if (event != 'F') {
            host_event(event);
            continue;
        }
        assert(s_configured);
        const size_t header = fread(packet, 1, PROBER_FRAME_HEADER_SIZE, stdin);
        assert(header == PROBER_FRAME_HEADER_SIZE);
        const size_t body = probex_load_le16(packet + 4);
        if (body > 5U || fread(packet + header, 1, body, stdin) != body)
            return 1;
        const bool reset = packet[0] == PROBER_TUNNEL_CONTROL && packet[6] == CONTROL_OP_RESET_SESSION;
        consumed = 0;
        submitted = false;
        ready = !reset;
        if (++turns % 2 == 0) {
            available = 3U;
            probex_protocol_engine_poll(NULL);
            assert(consumed == available && !submitted);
            poll_cdc();
        }
        available = header + body;
        probex_protocol_engine_poll(NULL);
        assert(consumed == available);
        if (reset) {
            assert(!submitted && s_session.hello_complete && s_pending_reset_session == RESET_AFTER_REPLY);
            assert(probex_swo_owned() && !s_session_reset_requested);
            poll_cdc();
            assert(probex_swo_owned());
            ready = true;
            probex_protocol_engine_poll(NULL);
            assert(!s_session.hello_complete && !s_session.nonce && !s_session.reset_after_response);
            assert(probex_swo_owned() && s_session_reset_requested);
            mode = "normal"; /* Retry on this same engine without further injection. */
        }
        assert(submitted && !s_session.session_faults);
        poll_cdc();
    }
    assert(!probex_swo_owned() && !pin && !locked);
    if (board.profile_id != AKALINK_LITE)
        assert(!baud && !polled);
    return 0;
}
