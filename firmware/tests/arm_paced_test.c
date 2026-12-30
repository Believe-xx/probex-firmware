/* SPDX-License-Identifier: BSD-3-Clause */
/* Exercise the HPM timer ISR, stream and scheduler together on a host.
 * The timer and SWD port are synchronous here. No hardware timing is inferred. */
#include <assert.h>
#include "probex_pal.h"

typedef int UART_Type, DMA_Type, DMAMUX_Type, clock_name_t, hpm_stat_t, GPIO_Type;
struct cdc_line_coding;
#define PROBER_BOARD_CPU_CLOCK_HZ 360000000U
#define ATTR_ALWAYS_INLINE __attribute__((always_inline))
#define CONFIG_USB_ALIGN_SIZE 4
#define USB_USBSTS_URI_MASK 1U
static struct { unsigned USBSTS; } usb;
#define HPM_USB0 (&usb)
static unsigned now;
#define probex_pal_cycles_now() ((uint64_t)now)
#define probex_pal_cycles32_now() (now++)
#include "arm_paced.c"

static unsigned polls, posts, fail_at, loss_at;
static probex_timed_swd_result_t failure;
static bool restore_error, voltage_ok;

static void board_poll(probex_rt_poll_t poll)
{
    assert(poll == arm_paced_poll);
    if (++polls == loss_at) {
        voltage_ok = false;
        arm_paced_reset(); /* Model the session reset on loss of VTref. */
    }
}

static void led_poll(probex_rt_poll_t poll) { assert(!arm_paced_active()); }
bool probex_usb_protocol_reset_pending(void) { return false; }
bool probex_usb_vendor_tx_ready(void) { return true; }
bool probex_vendor_tx_frame_owned(const uint8_t *frame) { return false; }
bool probex_vendor_tx_slot_bind_frame(probex_vendor_tx_slot_t *slot, uint8_t *frame, uint16_t len) { return true; }
bool arm_jtag_selected(void) { return false; }
bool arm_jtag_active(void) { return false; }
bool arm_jtag_timer_read(unsigned lane, uint32_t *word) { assert(false); }
probex_status_t arm_jtag_timer_begin(uint8_t ap, uint32_t addr, bool banked) { assert(false); }
debug_transport_status_t debug_transport_get_status(void) { return (debug_transport_status_t){0}; }
void debug_transport_release(void) { assert(false); }
#ifdef PROBEX_LITE_FGPIO_PACED
#include "lite_debug_clocks.h"
#define TEST_KERNELS(X) LITE_DEBUG_SHORT_PHASE_CLOCKS(X)
#else
#define TEST_KERNELS(X) X(20, 9, 0) X(30, 6, 0)
#endif
static const struct { unsigned hz, cycles; } kernels[] = {
#define KERNEL(mhz, half, odd) { (mhz) * 1000000U, 2U * (half) - (odd) },
    TEST_KERNELS(KERNEL)
#undef KERNEL
};

bool probex_swd_rate_supported(uint32_t hz)
{
    for (unsigned i = 0U; i < sizeof(kernels) / sizeof(kernels[0]); ++i)
        if (hz == kernels[i].hz)
            return true;
    return hz == 1000000U || hz == 10000000U;
}
bool probex_swd_sequence(unsigned n, bool drive, uint64_t tx, uint64_t *rx) { return true; }
bool probex_board_voltage_matched_for_debug(void) { return voltage_ok; }
void probex_hpm_set_sampling_irq_active(bool active) {}
void probex_hpm_usb_set_deferred(bool deferred) {}
uint32_t probex_hpm_swd_post_cycles(uint32_t hz)
{
    return (uint32_t)(54ULL * PROBER_BOARD_CPU_CLOCK_HZ / hz) + 700U;
}
unsigned probex_hpm_swd_compact_tail(uint32_t hz, unsigned us, bool apv2)
{
    for (unsigned i = 0U; i < sizeof(kernels) / sizeof(kernels[0]); ++i)
        if (hz == kernels[i].hz)
            return probex_paced_swd_tail(kernels[i].cycles, 32U, us, PROBER_BOARD_CPU_CLOCK_HZ, apv2);
    return 0U;
}
bool probex_hpm_swd_timed_transfer(unsigned req, uint32_t *word) { assert(false); }

probex_timed_swd_result_t probex_hpm_swd_timed_post(unsigned lane, uint32_t *word)
{
    assert(voltage_ok);
    if (s_capture.apv2)
        assert(lane == 1U + posts % 3U);
    *word = posts++; /* A posted read returns the preceding result. */
    return posts == fail_at ? failure : PROBEX_TIMED_SWD_OK;
}

probex_timed_swd_result_t probex_hpm_swd_timed_word(unsigned lane, uint32_t *word, unsigned tail)
{
    assert(lane == posts % 2U && tail == 11U);
    return probex_hpm_swd_timed_post(lane, word);
}

bool probex_hpm_swd_finish_timed_read(unsigned lane, probex_timed_swd_result_t result) { return true; }
bool hpm_paced_timer_prepare(hpm_paced_timer_id_t id, uint32_t us, uint32_t *ticks) { *ticks = us; return true; }
void hpm_paced_timer_start(hpm_paced_timer_id_t id, hpm_paced_tick_fn_t cb, void *ctx) {}
void hpm_paced_timer_stop(hpm_paced_timer_id_t id) {}
void arm_dap_close_batch(void) {}
probex_status_t arm_dap_sample_apv2_begin(arm_dap_apv2_window_t *w, uint32_t hz, uint64_t base,
                                         uint32_t addr, bool banked)
{
    assert(hz == 1000000U && base == 0x4000U && addr == 0x20000004U && banked);
    return PROBER_STATUS_OK;
}
probex_status_t arm_dap_sample_apv2_end(arm_dap_apv2_window_t *w, uint32_t base)
{
    assert(base == 0x4000U);
    return PROBER_STATUS_OK;
}
probex_status_t arm_dap_sample_begin(uint32_t hz, uint8_t ap, uint32_t addr) { return PROBER_STATUS_OK; }
probex_status_t arm_dap_sample_banked_begin(uint32_t hz, uint8_t ap, uint32_t addr) { return PROBER_STATUS_OK; }
probex_status_t arm_dap_sample_regions_begin(uint32_t hz, uint8_t ap) { assert(false); }
probex_status_t arm_dap_sample_regions(const arm_dap_sample_window_t *w, unsigned n, uint8_t *data) { assert(false); }
probex_status_t arm_dap_sample_post(uint8_t *previous) { assert(false); }
probex_status_t arm_dap_sample_end(uint8_t ap, bool park)
{
    return restore_error ? PROBER_STATUS_IO_FAULT : PROBER_STATUS_OK;
}
probex_status_t arm_dap_sample_flush(uint8_t data[4])
{
    assert(voltage_ok);
    probex_store_le32(data, posts);
    return PROBER_STATUS_OK;
}

static void run(unsigned words, unsigned fail, probex_timed_swd_result_t result)
{
    polls = posts = now = 0U;
    fail_at = fail;
    failure = result;
    voltage_ok = true;
    uint8_t body[19] = {0};
    probex_store_le32(body, words == 1U ? 10000000U : 20000000U);
    probex_store_le16(body + 5U, 65535U);
    probex_store_le32(body + 7U, words == 1U ? 32U : 12U);
    probex_store_le32(body + 13U, 0x20000000U);
    probex_store_le16(body + 17U, 4U * words);
    const probex_session_t session = {.hello_complete = true, .host_max_rx_body = 8180U};
    const tunnel_frame_t request = {.body = body, .body_length = sizeof(body)};
    tunnel_reply_t reply;
    assert(arm_paced_start(&session, &request, &reply) == PROBER_STATUS_OK);
    assert(s_capture.timer_word && s_capture.timer_post == (words == 1U));
    start_timer();
    probex_task_t tasks[] = {{.run = board_poll, .wcet_us = 15}, {.run = led_poll, .wcet_us = 40}};
    while (!s_capture.timer_done) {
        if (s_capture.due)
            now = (unsigned)s_capture.due - s_capture.lead;
        capture_timer_event(NULL);
        if (s_capture.timer_done)
            break;
        probex_sched_run(tasks, 2U, probex_stream_rt_source(), cycles_per_us);
        if (loss_at && polls == loss_at) {
            capture_timer_event(NULL);
            assert(!probex_stream_is_active() && posts == loss_at);
            return;
        }
        if (arm_paced_ready())
            assert(arm_paced_take(NULL, &reply) == PROBER_STATUS_OK);
    }
    arm_paced_poll(true);
    while (arm_paced_ready())
        arm_paced_take(NULL, &reply);
    assert(!loss_at && !probex_stream_is_active());
    if (!fail) {
        assert(reply.status == PROBER_STATUS_OK && s_capture.sent == 65535U && polls == posts - 1U);
        return;
    }
    const bool wait = result == PROBEX_TIMED_SWD_WAIT;
    assert(reply.status == (wait ? PROBER_STATUS_BUSY : PROBER_STATUS_IO_FAULT));
    assert(posts == fail && reply.body_length == 8U && reply.body[3] == result);
    assert(probex_load_le16(reply.body + 4U) == (fail - wait) / words);
    assert(reply.body[6] == (restore_error ? PROBER_STATUS_IO_FAULT : PROBER_STATUS_OK));
    assert(reply.body[7] == (fail - 1U) % words);
    assert(s_capture.sent == (wait ? (fail - 1U) / words : 0U));
}

static void foreground_apv2(unsigned total)
{
    posts = now = fail_at = 0U;
    voltage_ok = true;
    uint8_t body[27] = {0};
    probex_store_le32(body, 1000000U);
    probex_store_le16(body + 5U, total);
    probex_store_le32(body + 7U, 3000U);
    probex_store_le32(body + 13U, 0x20000004U);
    probex_store_le16(body + 17U, 12U);
    probex_store_le64(body + 19U, 0x4000U);
    const probex_session_t session = {.hello_complete = true, .host_max_rx_body = 8180U};
    const tunnel_frame_t request = {.body = body, .body_length = sizeof(body)};
    tunnel_reply_t reply;
    assert(arm_paced_start(&session, &request, &reply) == PROBER_STATUS_OK);
    assert(!arm_paced_timer_mode() && s_capture.period == 1000U * cycles_per_us);
    start_timer();
    for (unsigned i = 0; i < 6U; ++i) {
        if (i)
            now = (unsigned)s_capture.due - s_capture.lead;
        capture_timer_event(NULL);
        assert(posts == i); /* The timer IRQ never touches SWD. */
        arm_paced_poll(false);
        assert(posts == i + 1U && s_capture.issued == (i + 1U) / 3U);
    }
    if (!total)
        assert(arm_paced_stop_continuous() == PROBER_STATUS_OK);
    const uint8_t *records = s_records.normal[0].frame + sample_offset;
    for (unsigned i = 0; i < 6U; ++i)
        assert(probex_load_le32(records + (i / 3U) * 20U + 8U + (i % 3U) * 4U) == i + 1U);
    assert(probex_load_le64(records + 20U) - probex_load_le64(records) == 3000U * cycles_per_us);
    assert(arm_paced_ready());
    assert(arm_paced_take(NULL, &reply) == (total ? PROBER_STATUS_OK : PROBER_STATUS_CANCELLED));
    assert(!arm_paced_active());
}

static void compact_periods(void)
{
    const probex_session_t session = {.hello_complete = true, .host_max_rx_body = 8180U};
    uint8_t body[19] = {0};
    const tunnel_frame_t request = {.body = body, .body_length = sizeof(body)};
    tunnel_reply_t reply;
    voltage_ok = true;
    probex_store_le16(body + 5U, 512U);
    probex_store_le32(body + 13U, 0x20000000U);
    for (unsigned words = 1U; words <= 4U; ++words) {
        probex_store_le16(body + 17U, words * 4U);
        for (unsigned i = 0U; i < sizeof(kernels) / sizeof(kernels[0]); ++i) {
            probex_store_le32(body, kernels[i].hz);
            for (unsigned tick = 5U; tick <= 32U; ++tick) {
                if (!probex_hpm_swd_compact_tail(kernels[i].hz, tick, false))
                    continue;
                probex_store_le32(body + 7U, words * tick);
                assert(arm_paced_start(&session, &request, &reply) == PROBER_STATUS_OK);
                assert(s_capture.timer_word && !s_capture.timer_post);
                assert(s_capture.timer_tick_cycles == tick * cycles_per_us);
                assert(s_capture.period == words * tick * cycles_per_us);
                arm_paced_reset();
            }
        }
    }
}

int main(void)
{
    compact_periods();
    foreground_apv2(2U);
    foreground_apv2(0U);
    run(1, 0, PROBEX_TIMED_SWD_OK);
    loss_at = 10;
    run(1, 0, PROBEX_TIMED_SWD_OK);
    loss_at = 0;
    run(1, 1, PROBEX_TIMED_SWD_PARITY);
    run(2, 1, PROBEX_TIMED_SWD_PARITY);
    run(2, 2, PROBEX_TIMED_SWD_PARITY);
    run(1, 2, PROBEX_TIMED_SWD_WAIT);
    restore_error = true;
    run(1, 2, PROBEX_TIMED_SWD_WAIT);
    return 0;
}
