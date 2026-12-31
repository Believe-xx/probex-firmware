/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
/* Direct, open-drain SDI and bare-wire RVSWD for ESP32-C6. */
#include "board_hal.h"
#include "board_pins.h"
#if CONFIG_PROBEX_TWOWIRE_SPI
#include "esp_twowire_spi.h"
#else
#include "driver/dedic_gpio.h"
#include "hal/dedic_gpio_cpu_ll.h"
#endif
#include "driver/gpio.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_rx.h"
#include "driver/rmt_tx.h"
#include "esp_cpu.h"
#include "esp_gpio_fast.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "probex_pal.h"
#include "probex_pin_arbiter.h"
#include "probex_usb.h"
#include "wch_rvswd.h"
#include "wch_sdi.h"

#include <string.h>

#define WCH_RMT_RES_HZ 80000000U /* 12.5 ns tick */

enum esp_wch_wire { WCH_PARKED = 0, WCH_SDI, WCH_RVSWD };

static volatile enum esp_wch_wire s_owner;
static uint32_t s_rvswd_half;
static bool s_rvswd_narrow;

/* The GPIO matrix inverts TX so a stopped channel (0) releases the
 * open-drain pad, including before the first transfer. RX sees the pad. */
enum { SDI_PULL_LOW = 1, SDI_RELEASE = 0 };

typedef struct {
    uint32_t resolution_hz, idle_ns;
    uint16_t short_low, long_low, threshold, end_high;
    uint16_t reset_half, reset_high_half;
    uint16_t slots[WCH_SDI_FRAME_SLOTS];
} sdi_timing_t;
static sdi_timing_t s_sdi;

static void sdi_set_timing(uint32_t hz)
{
    /* Keep 256T within the 15-bit RMT duration field. At 100 and 500 kHz
     * divide the 80 MHz source by 10 and 2 respectively. */
    const uint32_t res = hz < 1000000U ? 80U * hz : WCH_RMT_RES_HZ;
    s_sdi.resolution_hz = res;
    s_sdi.short_low = esp_ceil_div_u32(9U * res, 8U * hz);
    s_sdi.long_low = esp_ceil_div_u32(7U * res, hz);
    s_sdi.threshold = esp_ceil_div_u32(4U * res, hz);
    s_sdi.end_high = esp_ceil_div_u32(20U * res, hz);
    s_sdi.reset_half = (256ULL * res + hz - 1U) / hz;
    s_sdi.reset_high_half = esp_ceil_div_u32(18U * res, hz);
    /* RX starts before TX. Leave time for driver submission at fast rates. */
    s_sdi.idle_ns = (64000000000ULL + hz - 1U) / hz;
    if (s_sdi.idle_ns < 40000U) s_sdi.idle_ns = 40000U;

    /* Round cumulative 12T boundaries up once at setup. Fractional ticks
     * carry across slots instead of making 9 MHz identical to 10 MHz. */
    const uint32_t whole = 12U * res / hz;
    const uint32_t remainder = 12U * res % hz;
    uint32_t carry = hz - 1U;
    for (unsigned i = 0; i < WCH_SDI_FRAME_SLOTS; ++i) {
        carry += remainder;
        s_sdi.slots[i] = whole + (carry >= hz);
        if (carry >= hz) carry -= hz;
    }
}

static bool s_rmt_active;
static rmt_channel_handle_t s_rmt_tx;
static rmt_channel_handle_t s_rmt_rx;
static rmt_encoder_handle_t s_rmt_copy_enc;
static SemaphoreHandle_t s_rmt_rx_sem;
static volatile size_t s_rmt_rx_count;
static rmt_symbol_word_t s_rmt_rx_syms[48];
static rmt_symbol_word_t s_rmt_tx_syms[42]; /* IDF may own input until TX stops. */

static bool IRAM_ATTR rmt_rx_done_cb(rmt_channel_handle_t rx_chan,
                                     const rmt_rx_done_event_data_t *edata,
                                     void *user_ctx)
{
    (void)rx_chan; (void)user_ctx;
    s_rmt_rx_count = edata->num_symbols;
    BaseType_t woken = pdFALSE;
    if (s_rmt_rx_sem) xSemaphoreGiveFromISR(s_rmt_rx_sem, &woken);
    return woken == pdTRUE;
}

static void sdi_rmt_deinit(void)
{
    s_rmt_active = false;
    if (s_rmt_tx) { (void)rmt_disable(s_rmt_tx); (void)rmt_del_channel(s_rmt_tx); s_rmt_tx = NULL; }
    if (s_rmt_rx) { (void)rmt_disable(s_rmt_rx); (void)rmt_del_channel(s_rmt_rx); s_rmt_rx = NULL; }
    if (s_rmt_copy_enc) { (void)rmt_del_encoder(s_rmt_copy_enc); s_rmt_copy_enc = NULL; }
    (void)gpio_output_disable(ESP_PIN_TMS);
    (void)gpio_od_disable(ESP_PIN_TMS);
    (void)gpio_pullup_dis(ESP_PIN_TMS);
}

static bool sdi_rmt_init(void)
{
    if (!s_rmt_rx_sem) s_rmt_rx_sem = xSemaphoreCreateBinary();
    if (!s_rmt_rx_sem) return false;

    esp_fast_gpio_setup_input(ESP_PIN_TMS);
    (void)gpio_set_level(ESP_PIN_TMS, 1);
    (void)gpio_pullup_en(ESP_PIN_TMS);
    (void)gpio_od_enable(ESP_PIN_TMS);
    rmt_tx_channel_config_t tx_cfg = {
        .gpio_num = (gpio_num_t)ESP_PIN_TMS,
        .clk_src = RMT_CLK_SRC_DEFAULT, /* 80 MHz PLL_F80M on ESP32-C6 */
        .resolution_hz = s_sdi.resolution_hz,
        .mem_block_symbols = 48,
        .trans_queue_depth = 2,
        .flags = {.invert_out = 1, .init_level = SDI_RELEASE},
    };
    if (rmt_new_tx_channel(&tx_cfg, &s_rmt_tx) != ESP_OK) {
        goto fail;
    }
    /* gpio_config(OUTPUT) here would detach the TX matrix signal. */
    rmt_rx_channel_config_t rx_cfg = {
        .gpio_num = (gpio_num_t)ESP_PIN_TMS,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = s_sdi.resolution_hz,
        .mem_block_symbols = 48,
    };
    if (rmt_new_rx_channel(&rx_cfg, &s_rmt_rx) != ESP_OK) {
        goto fail;
    }
    rmt_rx_event_callbacks_t cbs = {.on_recv_done = rmt_rx_done_cb};
    rmt_copy_encoder_config_t enc_cfg = {};
    if (rmt_rx_register_event_callbacks(s_rmt_rx, &cbs, NULL) != ESP_OK ||
        rmt_new_copy_encoder(&enc_cfg, &s_rmt_copy_enc) != ESP_OK ||
        rmt_enable(s_rmt_rx) != ESP_OK || rmt_enable(s_rmt_tx) != ESP_OK) goto fail;
    s_rmt_active = true;
    return true;
fail:
    sdi_rmt_deinit();
    return false;
}

static inline bool wch_active(enum esp_wch_wire wire)
{
    return s_owner == wire && !probex_usb_protocol_reset_pending();
}

#if CONFIG_PROBEX_TWOWIRE_SPI
static esp_twowire_spi_t s_rv_spi;
#else
/* Dedicated GPIO uses CPU-local CSRs on the single-core C6. Reserve
 * channels through IDF and touch only the assigned bits, including OE. */
static dedic_gpio_bundle_handle_t s_rv_bundle;
static uint32_t s_rv_clk, s_rv_out, s_rv_in;

static inline IRAM_ATTR void rvswd_output(bool enable)
{
#if CONFIG_IDF_TARGET_ESP32S3
    esp_fast_gpio_output(ESP_PIN_TMS, enable);
#else
    if (enable) RV_SET_CSR(CSR_GPIO_OEN_USER, s_rv_out);
    else RV_CLEAR_CSR(CSR_GPIO_OEN_USER, s_rv_out);
#endif
}

static inline IRAM_ATTR void rvswd_data(bool high)
{
#if CONFIG_IDF_TARGET_ESP32S3
    dedic_gpio_cpu_ll_write_mask(s_rv_out, high ? s_rv_out : 0U);
#else
    if (high) RV_SET_CSR(CSR_GPIO_OUT_USER, s_rv_out);
    else RV_CLEAR_CSR(CSR_GPIO_OUT_USER, s_rv_out);
#endif
}

static inline IRAM_ATTR void rvswd_clock(bool high)
{
#if CONFIG_IDF_TARGET_ESP32S3
    dedic_gpio_cpu_ll_write_mask(s_rv_clk, high ? s_rv_clk : 0U);
#else
    if (high) RV_SET_CSR(CSR_GPIO_OUT_USER, s_rv_clk);
    else RV_CLEAR_CSR(CSR_GPIO_OUT_USER, s_rv_clk);
#endif
}

static bool rvswd_init(void)
{
    const int pins[] = {ESP_PIN_TCK, ESP_PIN_TMS};
    const dedic_gpio_bundle_config_t cfg = {
        .gpio_array = pins, .array_size = 2, .flags = {.in_en = 1, .out_en = 1},
    };
    /* Bundle creation enables both outputs. Hold the pads until CLK is high
     * and DATA is released to avoid a low pulse during mux selection. */
    esp_fast_gpio_setup_input(ESP_PIN_TMS);
    esp_fast_gpio_setup_bidir(ESP_PIN_TCK, true, true);
    if (gpio_hold_en(ESP_PIN_TMS) != ESP_OK) goto fail;
    if (gpio_hold_en(ESP_PIN_TCK) != ESP_OK) goto release_data;
    if (dedic_gpio_new_bundle(&cfg, &s_rv_bundle) != ESP_OK) goto release_clock;
    uint32_t out, in;
    dedic_gpio_get_out_offset(s_rv_bundle, &out);
    dedic_gpio_get_in_offset(s_rv_bundle, &in);
    s_rv_clk = 1U << out;
    s_rv_out = 2U << out;
    s_rv_in = 2U << in;
#if CONFIG_IDF_TARGET_ESP32S3
    /* Xtensa dedicated GPIO lacks a dedicated OEN instruction; switch DATA
     * pad OE control back to GPIO_ENABLE while keeping dedicated OUT routing. */
    GPIO.func_out_sel_cfg[ESP_PIN_TMS].oen_sel = 1;
#endif
    rvswd_output(false);
    rvswd_clock(true);
    gpio_hold_dis(ESP_PIN_TCK);
    gpio_hold_dis(ESP_PIN_TMS);
    return true;
release_clock:
    gpio_hold_dis(ESP_PIN_TCK);
release_data:
    gpio_hold_dis(ESP_PIN_TMS);
fail:
    esp_fast_gpio_output(ESP_PIN_TCK, false);
    return false;
}

#endif

static probex_status_t wch_start(enum esp_wch_wire wire, uint32_t bit_hz, bool narrow)
{
    if (ESP_PIN_DATA_NOE >= 0) return PROBER_STATUS_UNAVAILABLE;
    if (!probex_board_voltage_matched_for_debug()) return PROBER_STATUS_SAFETY_INTERLOCK;
    if (probex_pin_require(PROBEX_PIN_WCH) != PROBER_STATUS_OK) return PROBER_STATUS_RESOURCE_CONFLICT;
    const uint32_t hz = probex_pal_cycles_hz();
    if (!hz || !bit_hz) return PROBER_STATUS_UNAVAILABLE;

    const uint32_t irq = probex_pal_irq_lock();
    if (probex_usb_protocol_reset_pending()) {
        probex_pal_irq_unlock(irq);
        return PROBER_STATUS_CANCELLED;
    }
    if (s_owner != WCH_PARKED) {
        probex_pal_irq_unlock(irq);
        return PROBER_STATUS_RESOURCE_CONFLICT;
    }
    s_owner = wire;
    probex_pal_irq_unlock(irq);

    if (wire == WCH_SDI) {
        esp_fast_gpio_setup_input(ESP_PIN_TCK);
        sdi_set_timing(bit_hz);
        if (!sdi_rmt_init()) {
            s_owner = WCH_PARKED;
            return PROBER_STATUS_UNAVAILABLE;
        }
    } else {
        s_rvswd_half = esp_ceil_div_u32(hz, 2U * bit_hz);
        s_rvswd_narrow = narrow;
#if CONFIG_PROBEX_TWOWIRE_SPI
        /* Keep FSPID idle level HIGH (d_pol=1) so Phase 1/2 end cleanly without
         * a spurious mid-frame START, and Phase 3 (110) ends with a STOP edge. */
        if (!tw_open(&s_rv_spi, bit_hz, true)) {
#else
        if (!rvswd_init()) {
#endif
            s_owner = WCH_PARKED;
            return PROBER_STATUS_UNAVAILABLE;
        }
#if CONFIG_PROBEX_TWOWIRE_SPI && CONFIG_IDF_TARGET_ESP32S3
        /* Enable weak internal pull-up on SWDIO to speed up open-drain rise, and
         * delay FSPID (dout0) by 1 SPI module clock after FSPICLK falling edge so
         * SWDIO never transitions before SWCLK falls (prevents false START/STOP). */
        gpio_ll_pullup_en(&GPIO, (gpio_num_t)ESP_PIN_TMS);
        SPI_LL_GET_HW(SPI2_HOST)->dout_mode.dout0_mode = 1;
        tw_apply();
        (void)tw_updated(&s_rv_spi);
#endif
    }
    return PROBER_STATUS_OK;
}

static void wch_stop(enum esp_wch_wire wire)
{
    const uint32_t irq = probex_pal_irq_lock();
    if (s_owner != wire) {
        probex_pal_irq_unlock(irq);
        return;
    }
    s_owner = WCH_PARKED;
    probex_pal_irq_unlock(irq);

    if (s_rmt_active) sdi_rmt_deinit();
#if CONFIG_PROBEX_TWOWIRE_SPI
    tw_close(&s_rv_spi);
#else
    if (s_rv_bundle) {
        rvswd_output(false);
        (void)dedic_gpio_del_bundle(s_rv_bundle);
        s_rv_bundle = NULL;
    }
#endif
    esp_fast_gpio_output(ESP_PIN_TMS, false);
    esp_fast_gpio_output(ESP_PIN_TCK, false);
#if ESP_PIN_DATA_NOE >= 0
    esp_fast_gpio_set(ESP_PIN_DATA_NOE, true);
#endif
}

void esp_wch_emergency_disable(void)
{
    wch_stop(s_owner);
}

static bool sdi_host_bit(unsigned slot, uint8_t address, bool write, bool bypass, uint32_t payload)
{
    const unsigned hdr = bypass ? 1U : WCH_SDI_HEADER_SLOTS;
    if (slot == 0U) return !bypass;
    if (slot < hdr) return (slot == 8U) ? write : (((address >> (7U - slot)) & 1U) != 0U);
    return !write || (((payload >> (31U - (slot - hdr))) & 1U) != 0U);
}

static probex_status_t sdi_exchange_rmt(uint8_t address, uint32_t payload, uint32_t *read, bool bypass)
{
    const unsigned hdr = bypass ? 1U : WCH_SDI_HEADER_SLOTS;
    const unsigned total_bits = hdr + 32U;
    rmt_symbol_word_t *tx_syms = s_rmt_tx_syms;
    for (unsigned slot = 0; slot < total_bits; ++slot) {
        const bool short_p = sdi_host_bit(slot, address, !read, bypass, payload);
        const uint16_t low = short_p ? s_sdi.short_low : s_sdi.long_low;
        tx_syms[slot] = (rmt_symbol_word_t){
            .level0 = SDI_PULL_LOW, .duration0 = low, .level1 = SDI_RELEASE,
            .duration1 = (slot + 1U == total_bits) ? s_sdi.end_high : s_sdi.slots[slot] - low,
        };
    }

    if (read) {
        (void)xSemaphoreTake(s_rmt_rx_sem, 0);
        s_rmt_rx_count = 0U;
        rmt_receive_config_t rcfg = {
            .signal_range_min_ns = 30U,
            .signal_range_max_ns = s_sdi.idle_ns,
        };
        if (rmt_receive(s_rmt_rx, s_rmt_rx_syms, sizeof(s_rmt_rx_syms), &rcfg) != ESP_OK) {
            return PROBER_STATUS_IO_FAULT;
        }
    }

    rmt_transmit_config_t tcfg = {.flags.eot_level = SDI_RELEASE};
    if (rmt_transmit(s_rmt_tx, s_rmt_copy_enc, tx_syms, total_bits * sizeof(tx_syms[0]), &tcfg) != ESP_OK ||
        rmt_tx_wait_all_done(s_rmt_tx, 50) != ESP_OK) {
        return PROBER_STATUS_IO_FAULT;
    }

    if (read) {
        if (xSemaphoreTake(s_rmt_rx_sem, pdMS_TO_TICKS(50)) != pdTRUE) return PROBER_STATUS_TIMEOUT;
        const size_t count = s_rmt_rx_count;
        if (count > sizeof(s_rmt_rx_syms) / sizeof(s_rmt_rx_syms[0])) return PROBER_STATUS_IO_FAULT;
        /* RX may begin with idle high. Consume actual low pulses. */
        unsigned lows = 0;
        uint32_t val = 0;
        for (size_t i = 0; i < count; ++i) {
            const rmt_symbol_word_t r = s_rmt_rx_syms[i];
            for (unsigned half = 0; half < 2; ++half) {
                unsigned dur = half ? r.duration1 : r.duration0;
                unsigned high = half ? r.level1 : r.level0;
                if (!dur || high) continue;
                if (lows >= total_bits || dur >= s_sdi.slots[lows]) return PROBER_STATUS_IO_FAULT;
                const bool bit = dur < s_sdi.threshold;
                /* A slow pull-up can turn every short pulse into a zero.
                 * Verify the known request before accepting any reply. */
                if (lows < hdr) {
                    if (bit != sdi_host_bit(lows, address, false, bypass, 0U)) return PROBER_STATUS_IO_FAULT;
                    /* BYPASS has only a long header pulse. Reject a rise
                     * delay that would stretch a short pulse past 4T. */
                    if (bypass && dur + s_sdi.short_low >= (unsigned)s_sdi.long_low + s_sdi.threshold)
                        return PROBER_STATUS_IO_FAULT;
                } else {
                    val = (val << 1) | bit;
                }
                ++lows;
            }
        }
        if (lows != total_bits) return PROBER_STATUS_IO_FAULT;
        *read = val;
    }
    return PROBER_STATUS_OK;
}

static probex_status_t sdi_exchange(uint8_t address, uint32_t payload, uint32_t *read, bool bypass)
{
    /* Keep servicing the transport between long sub-MHz frames. */
    if (s_sdi.resolution_hz < WCH_RMT_RES_HZ) probex_usb_poll_during_transfer();
    if (!wch_active(WCH_SDI)) return PROBER_STATUS_CANCELLED;
    const probex_status_t st = sdi_exchange_rmt(address, payload, read, bypass);
    if (st != PROBER_STATUS_OK) wch_stop(WCH_SDI);
    return st;
}

probex_status_t probex_wch_sdi_start(uint32_t reference_hz)
{
    if (!wch_sdi_clock_supported(reference_hz)) return PROBER_STATUS_INVALID_ARGUMENT;
    return wch_start(WCH_SDI, reference_hz, false);
}
void probex_wch_sdi_stop(void) { wch_stop(WCH_SDI); }
void probex_wch_sdi_set_frame_delay(uint32_t delay_us) { (void)delay_us; }

probex_status_t probex_wch_sdi_reset(void)
{
    if (!wch_active(WCH_SDI)) return PROBER_STATUS_CANCELLED;
    s_rmt_tx_syms[0] = (rmt_symbol_word_t){
        .level0 = SDI_PULL_LOW, .duration0 = s_sdi.reset_half,
        .level1 = SDI_PULL_LOW, .duration1 = s_sdi.reset_half,
    };
    s_rmt_tx_syms[1] = (rmt_symbol_word_t){
        .level0 = SDI_RELEASE, .duration0 = s_sdi.reset_high_half,
        .level1 = SDI_RELEASE, .duration1 = s_sdi.reset_high_half,
    };
    rmt_transmit_config_t cfg = {.flags.eot_level = SDI_RELEASE};
    if (rmt_transmit(s_rmt_tx, s_rmt_copy_enc, s_rmt_tx_syms, 2 * sizeof(*s_rmt_tx_syms), &cfg) != ESP_OK ||
        rmt_tx_wait_all_done(s_rmt_tx, 50) != ESP_OK) {
        wch_stop(WCH_SDI);
        return PROBER_STATUS_IO_FAULT;
    }
    return PROBER_STATUS_OK;
}

probex_status_t probex_wch_sdi_frame(uint8_t address, uint32_t payload, uint32_t *read, uint32_t *status_data)
{
    if (address >= 0x80U) return PROBER_STATUS_INVALID_ARGUMENT;
    const probex_status_t st = sdi_exchange(address, payload, read, false);
    return (st == PROBER_STATUS_OK && status_data) ? sdi_exchange(0x16U, 0U, status_data, false) : st;
}
probex_status_t probex_wch_sdi_bypass_read(uint32_t *read) { return read ? sdi_exchange(0U, 0U, read, true) : PROBER_STATUS_INVALID_ARGUMENT; }
probex_status_t probex_wch_sdi_bypass_write(uint32_t payload) { return sdi_exchange(0U, payload, NULL, true); }

probex_status_t probex_wch_sdi_data0_batch(uint32_t *read, const uint8_t *write, size_t words, uint32_t *abstractcs)
{
    if (words > WCH_SDI_BATCH_WORDS || (words && (read != NULL) == (write != NULL))) return PROBER_STATUS_INVALID_ARGUMENT;
    for (size_t i = 0; i < words; ++i) {
        const probex_status_t st = sdi_exchange(0x04U, write ? probex_load_le32(write + 4U * i) : 0U, read ? &read[i] : NULL, false);
        if (st != PROBER_STATUS_OK) return st;
    }
    return abstractcs ? sdi_exchange(0x16U, 0U, abstractcs, false) : PROBER_STATUS_OK;
}

/* RVSWD short frames on a shared, directly connected DATA pin. */
probex_status_t probex_wch_rvswd_start(uint32_t clock_hz, bool narrow_reply)
{
    if (!wch_rvswd_clock_supported(clock_hz)) return PROBER_STATUS_INVALID_ARGUMENT;
    return wch_start(WCH_RVSWD, clock_hz, narrow_reply);
}
void probex_wch_rvswd_stop(void) { wch_stop(WCH_RVSWD); }

#if CONFIG_PROBEX_TWOWIRE_SPI
static bool rvswd_wake_spi(unsigned clocks)
{
    spi_dev_t *hw = SPI_LL_GET_HW(SPI2_HOST);
    while (clocks) {
        const unsigned n = clocks > 512U ? 512U : clocks;
        const unsigned cmd = (n & 7U) == 1U; /* Avoid a one-bit data remainder. */
#if CONFIG_IDF_TARGET_ESP32S3
        const typeof(hw->user) user = {.sio = 1, .usr_mosi = n > cmd, .usr_command = cmd};
#else
        const spi_user_reg_t user = {.sio = 1, .usr_mosi = n > cmd, .usr_command = cmd};
#endif
        hw->user.val = user.val;
        if (cmd) {
            spi_ll_set_command_bitlen(hw, 1);
            spi_ll_set_command(hw, 1, 1, false);
        }
        if (n > cmd) {
            hw->ms_dlen.val = n - cmd - 1U;
#if CONFIG_IDF_TARGET_ESP32S3
            for (unsigned i = 0; i < (n - cmd + 31U) / 32U; ++i) hw->data_buf[i] = UINT32_MAX;
#else
            for (unsigned i = 0; i < (n - cmd + 31U) / 32U; ++i) hw->data_buf[i].val = UINT32_MAX;
#endif
        }
        if (!tw_start(&s_rv_spi)) return false;
        clocks -= n;
    }
    return true;
}

static inline IRAM_ATTR void rvswd_wait_pullup(uint32_t min_cycles)
{
    const uint32_t start = probex_pal_cycles32_now();
    const uint32_t min_end = start + min_cycles;
    /* Cap wait at ~1.2 us (288 cycles at 240 MHz) in case the target drives low. */
    const uint32_t max_end = start + (min_cycles > 288U ? min_cycles : 288U);
    while ((int32_t)(probex_pal_cycles32_now() - min_end) < 0) {}
    while (!esp_fast_gpio_get(ESP_PIN_TMS) &&
           (int32_t)(probex_pal_cycles32_now() - max_end) < 0) {}
}

static IRAM_ATTR bool rvswd_frame_spi(const uint8_t *symbols, const uint32_t *payload, wch_rvswd_capture_t *result)
{
    unsigned header = 0;
    for (unsigned i = 0; i < 9U; ++i) header = (header << 1) | symbols[i];
    spi_dev_t *hw = SPI_LL_GET_HW(SPI2_HOST);
    const uint32_t half = s_rvswd_half;
    const bool fast_clock = half < 40U; /* >= 5 MHz at 240 MHz CPU */

    /* SPI2 mode 3 with d_pol=1 drives bit 0 onto FSPID as soon as cmd.usr=1,
     * before the first FSPICLK falling edge. On targets with an asynchronous
     * START/STOP detector (e.g. CH585M):
     * 1) Starting any SPI2 TX phase on a '0' bit creates a mid-frame START.
     * 2) Ending SPI2 TX on a '0' bit at >= 5 MHz releases SWDIO with too short
     *    a low phase for a weak pull-up to reach VIH before SWCLK rises (STOP).
     * Guarantee zero glitches by clocking GPIO until (last==1 && next==1) before
     * SPI2 TX, always clocking read slots 12-13 in GPIO, and releasing any '0'
     * parity bit while TCK=0 with a bounded pull-up settle wait at >= 5 MHz. */
    unsigned p1_gpio = 9U;
    if (!fast_clock || (header & 1U) != 0U) {
        for (unsigned g = 1U; g <= 8U; ++g) {
            if (((header >> (9U - g)) & 1U) != 0U && ((header >> (8U - g)) & 1U) != 0U) {
                p1_gpio = g;
                break;
            }
        }
    }
    const unsigned p1_spi = 9U - p1_gpio;
    const unsigned p1_hdr = header & ((1U << p1_spi) - 1U);
    const bool p1_extra_rel = (p1_spi == 0U) && ((header & 1U) == 0U);
    const unsigned p1_rx = p1_extra_rel ? 2U : 3U;

    /* Generate RVSWD START condition: DATA 1->0 while CLK=1. */
    esp_fast_gpio_set(ESP_PIN_TMS, false);
    esp_fast_gpio_output(ESP_PIN_TMS, true);
    tw_route(ESP_PIN_TMS, SIG_GPIO_OUT_IDX, true);
    tw_configure(p1_hdr, p1_spi, NULL, p1_rx);
    if (!s_rv_spi.device || s_rv_spi.faulted || !tw_sync(&s_rv_spi)) {
        esp_fast_gpio_output(ESP_PIN_TMS, false);
        return false;
    }

    uint32_t start_hold = 4U * half;
    if (start_hold < 96U) start_hold = 96U;
    esp_delay_cycles(start_hold);

    /* Phase 1 GPIO prefix + SPI2 remainder + 3 turnaround clocks. */
    esp_fast_gpio_set(ESP_PIN_TCK, false);
    esp_fast_gpio_output(ESP_PIN_TCK, true);
    tw_route(ESP_PIN_TCK, SIG_GPIO_OUT_IDX, true);
    for (unsigned b = 0; b < p1_gpio; ++b) {
        if (b > 0U) esp_fast_gpio_set(ESP_PIN_TCK, false);
        esp_fast_gpio_set(ESP_PIN_TMS, ((header >> (8U - b)) & 1U) != 0U);
        esp_delay_cycles(half);
        if (b + 1U == p1_gpio && !p1_extra_rel) {
            tw_route(ESP_PIN_TCK, FSPICLK_OUT_IDX, false);
        } else {
            esp_fast_gpio_set(ESP_PIN_TCK, true);
        }
        esp_delay_cycles(half);
    }
    if (p1_extra_rel) {
        esp_fast_gpio_set(ESP_PIN_TCK, false);
        esp_fast_gpio_output(ESP_PIN_TMS, false); /* Release while TCK=0: no STOP glitch. */
        rvswd_wait_pullup(half);
        tw_route(ESP_PIN_TCK, FSPICLK_OUT_IDX, false);
        esp_delay_cycles(half);
    }
    if (p1_spi > 0U) {
        tw_data_enable(true);
    }
    esp_fast_gpio_output(ESP_PIN_TMS, false);
    if (!tw_trigger(&s_rv_spi, false)) return false;

    /* Prepare Phase 2 registers while Phase 1 completes. */
    const bool early = !payload && symbols[13] == WCH_RVSWD_RELEASE;
    const bool narrow = !payload && !early && s_rvswd_narrow;
    uint64_t tx35 = 0U;
    unsigned p2_gpio = 0U;
    unsigned p2_spi = 0U;
    unsigned p2_tail_zeros = 0U;
    bool p2_extra_rel = false;
    if (payload) {
        tx35 = (1ULL << 33U) | ((uint64_t)(*payload) << 1U) | (symbols[46] & 1U);
        /* At >= 5 MHz when parity == 0, peel off trailing 0 bits so SPI2 ends on
         * a '1' bit (matching d_pol=1) and GPIO releases the final '0' while TCK=0. */
        if (fast_clock && (tx35 & 1U) == 0U) {
            while (p2_tail_zeros < 33U && ((tx35 >> p2_tail_zeros) & 1U) == 0U) {
                ++p2_tail_zeros;
            }
        }
        const unsigned tx_end = 35U - p2_tail_zeros; /* bit index after last SPI bit */
        p2_gpio = tx_end;
        for (unsigned g = 2U; g < tx_end; ++g) {
            if (((tx35 >> (35U - g)) & 1U) != 0U && ((tx35 >> (34U - g)) & 1U) != 0U) {
                p2_gpio = g;
                break;
            }
        }
        p2_spi = tx_end - p2_gpio;
        if (p2_tail_zeros > 0U) {
            /* SPI2 sends middle burst only (rx=0); GPIO will clock trailing 0s + 3 status slots. */
            if (p2_spi == 0U) {
                p2_gpio = 35U;
                p2_tail_zeros = 0U;
                p2_extra_rel = true;
                tw_configure(0U, 0U, NULL, 2U);
            } else if (p2_spi <= 16U) {
                tw_configure((unsigned)((tx35 >> p2_tail_zeros) & ((1ULL << p2_spi) - 1U)), p2_spi, NULL, 0U);
            } else {
                const unsigned abits = p2_spi - 1U;
                const uint32_t aval = (uint32_t)(((tx35 >> p2_tail_zeros) & ((1ULL << abits) - 1U)) << (32U - abits));
                hw->user1.usr_addr_bitlen = abits - 1U;
                tw_configure(1U, 1U, &aval, 0U);
            }
        } else {
            p2_extra_rel = (p2_spi == 0U) && ((tx35 & 1U) == 0U);
            const unsigned p2_rx = p2_extra_rel ? 2U : 3U;
            if (p2_spi == 0U) {
                tw_configure(0U, 0U, NULL, p2_rx);
            } else if (p2_spi <= 16U) {
                tw_configure((unsigned)(tx35 & ((1ULL << p2_spi) - 1U)), p2_spi, NULL, p2_rx);
            } else {
                const unsigned abits = p2_spi - 1U; /* 16..32 */
                const uint32_t aval = (uint32_t)(tx35 & ((1ULL << abits) - 1U)) << (32U - abits);
                hw->user1.usr_addr_bitlen = abits - 1U;
                tw_configure(1U, 1U, &aval, p2_rx);
            }
        }
    } else {
        tw_configure(0U, 0U, NULL, 36U);
    }

    if (!tw_wait(&s_rv_spi)) return false;
    if (!tw_sync(&s_rv_spi)) return false;

    /* Phase 2 GPIO prefix: always lower TCK before driving slot 12 = 0. */
    uint8_t gpio_s0 = 0U;
    uint8_t gpio_status3 = 0U;
    esp_fast_gpio_set(ESP_PIN_TCK, false);
    esp_fast_gpio_output(ESP_PIN_TCK, true);
    tw_route(ESP_PIN_TCK, SIG_GPIO_OUT_IDX, true);
    esp_delay_cycles(4U);
    esp_fast_gpio_set(ESP_PIN_TMS, false);
    esp_fast_gpio_output(ESP_PIN_TMS, true);
    tw_route(ESP_PIN_TMS, SIG_GPIO_OUT_IDX, true);

    if (payload) {
        for (unsigned b = 0; b < p2_gpio; ++b) {
            if (b > 0U) {
                esp_fast_gpio_set(ESP_PIN_TCK, false);
                esp_fast_gpio_set(ESP_PIN_TMS, ((tx35 >> (34U - b)) & 1U) != 0U);
            }
            esp_delay_cycles(half);
            if (b + 1U == p2_gpio && !p2_extra_rel) {
                tw_route(ESP_PIN_TCK, FSPICLK_OUT_IDX, false);
            } else {
                esp_fast_gpio_set(ESP_PIN_TCK, true);
            }
            esp_delay_cycles(half);
        }
        if (p2_extra_rel) {
            esp_fast_gpio_set(ESP_PIN_TCK, false);
            esp_fast_gpio_output(ESP_PIN_TMS, false);
            rvswd_wait_pullup(half);
            tw_route(ESP_PIN_TCK, FSPICLK_OUT_IDX, false);
            esp_delay_cycles(half / 2U);
            gpio_s0 = esp_fast_gpio_get(ESP_PIN_TMS) ? 1U : 0U;
            esp_delay_cycles(half - half / 2U);
        }
        if (p2_spi > 0U) {
            tw_data_enable(true);
        }
        esp_fast_gpio_output(ESP_PIN_TMS, false);
    } else {
        /* Slot 12 = 0 */
        esp_delay_cycles(half);
        esp_fast_gpio_set(ESP_PIN_TCK, true);
        esp_delay_cycles(half);
        /* Slot 13 = 1 (or early release while TCK=0) */
        esp_fast_gpio_set(ESP_PIN_TCK, false);
        if (early) {
            esp_fast_gpio_output(ESP_PIN_TMS, false);
        } else {
            esp_fast_gpio_set(ESP_PIN_TMS, true);
        }
        esp_delay_cycles(half);
        tw_route(ESP_PIN_TCK, FSPICLK_OUT_IDX, false);
        if (narrow) {
            esp_fast_gpio_output(ESP_PIN_TMS, false);
        } else {
            esp_delay_cycles(half);
            esp_fast_gpio_output(ESP_PIN_TMS, false);
        }
    }

    if (!tw_trigger(&s_rv_spi, false)) return false;

    if (p2_tail_zeros > 0U) {
        if (!tw_wait(&s_rv_spi)) return false;
        /* Clock trailing 0 bits (ending on parity=0) + 3 status slots in GPIO. */
        esp_fast_gpio_set(ESP_PIN_TCK, false);
        esp_fast_gpio_output(ESP_PIN_TCK, true);
        tw_route(ESP_PIN_TCK, SIG_GPIO_OUT_IDX, true);
        esp_delay_cycles(4U);
        esp_fast_gpio_set(ESP_PIN_TMS, false);
        esp_fast_gpio_output(ESP_PIN_TMS, true);
        tw_route(ESP_PIN_TMS, SIG_GPIO_OUT_IDX, true);
        for (unsigned z = 0; z < p2_tail_zeros; ++z) {
            if (z > 0U) esp_fast_gpio_set(ESP_PIN_TCK, false);
            esp_delay_cycles(half);
            esp_fast_gpio_set(ESP_PIN_TCK, true);
            esp_delay_cycles(half);
        }
        for (unsigned s = 0; s < 3U; ++s) {
            esp_fast_gpio_set(ESP_PIN_TCK, false);
            if (s == 0U) {
                esp_fast_gpio_output(ESP_PIN_TMS, false);
                rvswd_wait_pullup(half);
            } else {
                esp_delay_cycles(half);
            }
            if (s == 2U) {
                tw_route(ESP_PIN_TCK, FSPICLK_OUT_IDX, false);
            } else {
                esp_fast_gpio_set(ESP_PIN_TCK, true);
            }
            esp_delay_cycles(half / 2U);
            gpio_status3 = (uint8_t)((gpio_status3 << 1U) | (esp_fast_gpio_get(ESP_PIN_TMS) ? 1U : 0U));
            esp_delay_cycles(half - half / 2U);
        }
    }

    /* Stage Phase 3 (110 + STOP). Reconnect FSPID when Phase 2 left TMS on GPIO. */
    const bool reconnect = (!payload || p2_spi == 0U || p2_tail_zeros > 0U);
#if CONFIG_IDF_TARGET_ESP32S3
    hw->user2.val = (typeof(hw->user2)){
        .usr_command_bitlen = 2, .usr_command_value = 0xc0, .mst_rempty_err_end_en = 1,
    }.val;
    if (p2_tail_zeros == 0U && !tw_wait(&s_rv_spi)) return false;
    hw->user.val = (typeof(hw->user)){.sio = 1, .usr_command = 1}.val;
    if (!tw_sync(&s_rv_spi) || !tw_trigger(&s_rv_spi, reconnect) || !tw_wait(&s_rv_spi) ||
        tw_cancelled(&s_rv_spi)) return false;
    const uint32_t low = hw->data_buf[0];
    const uint8_t hi = payload ? 0 : hw->data_buf[1];
#else
    hw->user2.val = (spi_user2_reg_t){
        .usr_command_bitlen = 2, .usr_command_value = 0xc0, .mst_rempty_err_end_en = 1,
    }.val;
    if (p2_tail_zeros == 0U && !tw_wait(&s_rv_spi)) return false;
    hw->user.val = (spi_user_reg_t){.sio = 1, .usr_command = 1}.val;
    if (!tw_sync(&s_rv_spi) || !tw_trigger(&s_rv_spi, reconnect) || !tw_wait(&s_rv_spi) ||
        tw_cancelled(&s_rv_spi)) return false;
    const uint32_t low = hw->data_buf[0].val;
    const uint8_t hi = payload ? 0 : hw->data_buf[1].val;
#endif
    if (payload) {
        result->payload = 0;
        if (p2_tail_zeros > 0U) {
            result->tail = (uint8_t)(gpio_status3 << 4U);
        } else if (p2_extra_rel) {
            result->tail = (uint8_t)((gpio_s0 << 6U) | ((low & 0xc0U) >> 2U));
        } else {
            result->tail = (uint8_t)((low & 0xe0U) >> 1U);
        }
    } else {
        result->payload = __builtin_bswap32(low);
        result->tail = hi & 0xf0U;
    }
    return true;
}

#else
/* Schedule both phases against one CPU cycle counter. Count loop overhead
 * inside the half-period. Rebase after stalls instead of catching up with
 * a runt pulse. Signed subtraction also handles a counter wrap mid-frame. */
static inline IRAM_ATTR uint32_t rvswd_edge(uint32_t deadline, uint32_t half)
{
    uint32_t now;
    do {
        now = esp_cpu_get_cycle_count();
    } while ((int32_t)(now - deadline) < 0);
    return now - deadline > half / 4U ? now : deadline;
}

static IRAM_ATTR probex_status_t rvswd_frame_gpio(const uint8_t *symbols,
                                                  const uint32_t *write_payload,
                                                  wch_rvswd_capture_t *capture)
{
    const unsigned clocks = WCH_RVSWD_SHORT_FRAME_SLOTS;
    probex_usb_poll_during_transfer();
    /* Expand MSB-first payload bits before masking interrupts. The final
     * low bit is the stop clock, followed by a rise of DATA with CLK high. */
    uint8_t slots[WCH_RVSWD_SHORT_FRAME_SLOTS + 1U];
    uint32_t tx = write_payload ? *write_payload : 0U;
    for (unsigned i = 0; i < clocks; ++i) {
        slots[i] = symbols[i];
        if (slots[i] == WCH_RVSWD_PAYLOAD_BIT) {
            slots[i] = (uint8_t)(tx >> 31U);
            tx <<= 1U;
        }
    }
    slots[clocks] = 0;
    const uint32_t irq = probex_pal_irq_lock();
    const uint32_t half = s_rvswd_half;
    const bool narrow = s_rvswd_narrow && !write_payload;
    uint32_t rx = 0;
    uint8_t tail = 0;
    /* WCH RVSWD START condition: pull DATA low while CLK is idle high. */
    rvswd_data(false);
    rvswd_output(true);
    uint32_t edge = esp_cpu_get_cycle_count() + 4U * half;
    for (unsigned slot = 0; slot <= clocks; ++slot) {
        if (!wch_active(WCH_RVSWD)) {
            /* A cancelled first slot may already have lost the bundle. */
            if (slot != 0U) rvswd_output(false);
            probex_pal_irq_unlock(irq);
            return PROBER_STATUS_CANCELLED;
        }
        const uint8_t sym = slots[slot];
        const bool input = sym == WCH_RVSWD_RELEASE;
        edge = rvswd_edge(edge, half);
        if (input) rvswd_output(false);
        rvswd_clock(false);
        if (!input) {
            rvswd_data(sym != 0);
            rvswd_output(true);
        }

        edge = rvswd_edge(edge + half, half);
        rvswd_clock(true);
        if (narrow && slot == 13U) rvswd_output(false);
        if (input && slot >= WCH_RVSWD_SHORT_TX_DATA_START && slot < 50U) {
            (void)rvswd_edge(edge + half / 3U, half);
            const bool high = (dedic_gpio_cpu_ll_read_in() & s_rv_in) != 0U;
            if (slot >= 46U) tail = (uint8_t)((tail << 1) | high);
            else rx = (rx << 1) | high;
        }
        edge += half;
    }
    (void)rvswd_edge(edge, half);
    rvswd_data(true);
    esp_delay_cycles(half);
    rvswd_output(false);
    probex_pal_irq_unlock(irq);
    *capture = (wch_rvswd_capture_t){.payload = rx, .tail = (uint8_t)(tail << 4U)};
    return PROBER_STATUS_OK;
}

#endif

IRAM_ATTR probex_status_t probex_wch_rvswd_run(const uint8_t *symbols, unsigned clocks, bool stop,
                                     const uint32_t *write_payload, wch_rvswd_capture_t *capture)
{
    if (symbols) {
        if (!capture || clocks != WCH_RVSWD_SHORT_FRAME_SLOTS || !stop) return PROBER_STATUS_INVALID_ARGUMENT;
    } else if (write_payload || capture || !clocks) {
        return PROBER_STATUS_INVALID_ARGUMENT;
    }
#if CONFIG_PROBEX_TWOWIRE_SPI
    probex_usb_poll_during_transfer();
    if (!wch_active(WCH_RVSWD)) return PROBER_STATUS_CANCELLED;
    wch_rvswd_capture_t staged;
    if (symbols) {
        tw_guard_begin(&s_rv_spi);
    } else {
        tw_data_enable(true);
        esp_delay_cycles(4U * s_rvswd_half);
    }
    const bool ok = symbols ? rvswd_frame_spi(symbols, write_payload, &staged) : rvswd_wake_spi(clocks);
    if (ok) {
        const uint32_t stop_hold = s_rvswd_half < 48U ? 48U : s_rvswd_half;
        esp_delay_cycles(stop_hold);
    }
    tw_data_enable(false);
    tw_guard_end(&s_rv_spi);
    if (!ok) {
        const bool fault = s_rv_spi.faulted;
        wch_stop(WCH_RVSWD);
        return fault ? PROBER_STATUS_IO_FAULT : PROBER_STATUS_CANCELLED;
    }
    if (!wch_active(WCH_RVSWD)) return PROBER_STATUS_CANCELLED;
    if (capture) *capture = staged;
    return PROBER_STATUS_OK;
#else
    if (!symbols) {
        const uint32_t irq = probex_pal_irq_lock();
        if (!wch_active(WCH_RVSWD)) { probex_pal_irq_unlock(irq); return PROBER_STATUS_CANCELLED; }
        rvswd_data(true);
        rvswd_output(true);
        const uint32_t half = s_rvswd_half;
        uint32_t edge = esp_cpu_get_cycle_count();
        for (unsigned i = 0; i < clocks; ++i) {
            edge = rvswd_edge(edge, half);
            rvswd_clock(false);
            edge = rvswd_edge(edge + half, half);
            rvswd_clock(true);
            edge += half;
        }
        (void)rvswd_edge(edge, half);
        rvswd_output(false);
        probex_pal_irq_unlock(irq);
        return PROBER_STATUS_OK;
    }
    return rvswd_frame_gpio(symbols, write_payload, capture);
#endif
}

probex_status_t probex_wch_rvswd_data1_triple(uint32_t data[2], bool write, bool allow_pullup_ack,
                                              uint32_t *abstractcs)
{
    (void)data; (void)write; (void)allow_pullup_ack; (void)abstractcs;
    /* Fall back to wch_rvswd_exchange() in wch_rvswd.c so early-release and
     * zero-ACK targets (CH32X035F8U6) share the single SPI2/GPIO wire path. */
    return PROBER_STATUS_UNAVAILABLE;
}
