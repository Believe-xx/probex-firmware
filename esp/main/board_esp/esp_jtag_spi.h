/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef PROBEX_ESP_JTAG_SPI_H
#define PROBEX_ESP_JTAG_SPI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_cpu.h"
#include "esp_gpio_fast.h"
#include "freertos/FreeRTOS.h"
#include "hal/spi_ll.h"
#include "probex_pal.h"
#include "probex_usb.h"
#include "soc/gpio_pins.h"
#include "soc/gpio_sig_map.h"

/* ESP32-S3 four-wire JTAG backend using SPI2 full-duplex FIFO (up to 512 bits
 * per launch) for constant-TMS runs (Shift-DR/Shift-IR/RTI/Reset) and fast
 * 240 MHz bank-0 GPIO for TMS transition edges. TCK and TDI stay on the GPIO
 * matrix for glitch-free single-write handoff while idling TCK low. */
#define ESP_JTAG_SPI_MAX_BITS 512U

typedef struct {
    spi_device_handle_t dev;
    uint32_t clk_hz;
    uint32_t timeout_cycles;
    int clk;
    int tdi;
    int tms;
    int tdo;
    bool initialized;
    bool gpio;
    bool faulted;
} esp_jtag_spi_t;

static inline IRAM_ATTR void esp_jtag_spi_select_gpio(esp_jtag_spi_t *w, bool gpio)
{
    if (w->gpio == gpio) {
        return;
    }
    if (gpio) {
        esp_fast_gpio_set(w->clk, false);
        GPIO.func_out_sel_cfg[w->clk].val = (typeof(GPIO.func_out_sel_cfg[0])){
            .func_sel = SIG_GPIO_OUT_IDX, .oen_sel = 1,
        }.val;
        GPIO.func_out_sel_cfg[w->tdi].val = (typeof(GPIO.func_out_sel_cfg[0])){
            .func_sel = SIG_GPIO_OUT_IDX, .oen_sel = 1,
        }.val;
        esp_fast_gpio_output(w->clk, true);
        esp_fast_gpio_output(w->tdi, true);
    } else {
        GPIO.func_out_sel_cfg[w->tdi].val = (typeof(GPIO.func_out_sel_cfg[0])){
            .func_sel = FSPID_OUT_IDX, .oen_sel = 0,
        }.val;
        GPIO.func_out_sel_cfg[w->clk].val = (typeof(GPIO.func_out_sel_cfg[0])){
            .func_sel = FSPICLK_OUT_IDX, .oen_sel = 0,
        }.val;
    }
    w->gpio = gpio;
}

static inline void esp_jtag_spi_deinit(esp_jtag_spi_t *w)
{
    if (!w) {
        return;
    }
    w->initialized = false;
    w->faulted = true;
    if (w->dev) {
        esp_fast_gpio_setup_input(w->clk);
        esp_fast_gpio_setup_input(w->tdi);
        esp_fast_gpio_setup_input(w->tms);
        esp_fast_gpio_setup_input(w->tdo);
        esp_rom_gpio_connect_in_signal(GPIO_MATRIX_CONST_ZERO_INPUT, FSPIQ_IN_IDX, false);
        spi_device_release_bus(w->dev);
        (void)spi_bus_remove_device(w->dev);
        (void)spi_bus_free(SPI2_HOST);
    }
    *w = (esp_jtag_spi_t){0};
}

static inline bool esp_jtag_spi_init(esp_jtag_spi_t *w, uint32_t hz,
                                     int clk, int tdi, int tms, int tdo)
{
    if (!w || !hz || clk < 0 || tdi < 0 || tms < 0 || tdo < 0 ||
        tdo == tdi || tdo == tms) {
        return false;
    }
    if (w->dev) {
        esp_jtag_spi_deinit(w);
    }

    const uint32_t apb = 80000000U;
    const uint32_t target_hz = apb / esp_ceil_div_u32(apb, hz);
    const spi_bus_config_t buscfg = {
        .mosi_io_num = -1,
        .miso_io_num = -1,
        .sclk_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 64,
        .flags = SPICOMMON_BUSFLAG_MASTER,
    };
    if (spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_DISABLED) != ESP_OK) {
        return false;
    }

    const spi_device_interface_config_t devcfg = {
        .mode = 0,
        .clock_source = SPI_CLK_SRC_APB,
        .clock_speed_hz = (int)target_hz,
        .spics_io_num = -1,
        .queue_size = 1,
        .flags = SPI_DEVICE_TXBIT_LSBFIRST | SPI_DEVICE_RXBIT_LSBFIRST | SPI_DEVICE_NO_DUMMY,
    };
    spi_device_handle_t dev = NULL;
    if (spi_bus_add_device(SPI2_HOST, &devcfg, &dev) != ESP_OK) {
        (void)spi_bus_free(SPI2_HOST);
        return false;
    }

    int actual_khz = 0;
    if (spi_device_get_actual_freq(dev, &actual_khz) != ESP_OK ||
        actual_khz != (int)(target_hz / 1000U) ||
        spi_device_acquire_bus(dev, portMAX_DELAY) != ESP_OK) {
        (void)spi_bus_remove_device(dev);
        (void)spi_bus_free(SPI2_HOST);
        return false;
    }

    *w = (esp_jtag_spi_t){
        .dev = dev,
        .clk_hz = hz,
        .timeout_cycles = probex_pal_cycles_hz() / 100U, /* 10 ms covers 512 bits @ 100 kHz */
        .clk = clk,
        .tdi = tdi,
        .tms = tms,
        .tdo = tdo,
        .initialized = true,
        .gpio = true,
        .faulted = false,
    };

    spi_dev_t *hw = SPI_LL_GET_HW(SPI2_HOST);
    spi_ll_set_data_pin_idle_level(hw, false);
    hw->user.cs_hold = 0;
    hw->user.cs_setup = 0;
    hw->cmd.val = (typeof(hw->cmd)){.update = 1}.val;
    const uint32_t start = esp_cpu_get_cycle_count();
    while (hw->cmd.update) {
        if (esp_cpu_get_cycle_count() - start >= w->timeout_cycles) {
            esp_jtag_spi_deinit(w);
            return false;
        }
    }

    esp_fast_gpio_setup_input(tdo);
    esp_rom_gpio_connect_in_signal(tdo, FSPIQ_IN_IDX, false);
    esp_fast_gpio_setup_bidir(clk, true, false);
    esp_fast_gpio_setup_bidir(tdi, true, false);
    esp_fast_gpio_setup_bidir(tms, true, false);
    return true;
}

static inline IRAM_ATTR bool esp_jtag_spi_shift(esp_jtag_spi_t *w, bool tms,
                                                const uint32_t *tx_words,
                                                uint32_t *rx_words,
                                                unsigned bits)
{
    if (!w || !w->initialized || w->faulted || bits < 2U || bits > ESP_JTAG_SPI_MAX_BITS ||
        (bits & 7U) == 1U || probex_usb_protocol_reset_pending()) {
        return false;
    }

    esp_fast_gpio_set(w->tms, tms);
    esp_jtag_spi_select_gpio(w, false);

    spi_dev_t *hw = SPI_LL_GET_HW(SPI2_HOST);
    const unsigned nwords = (bits + 31U) >> 5;
    if (tx_words) {
        for (unsigned i = 0; i < nwords; ++i) {
            hw->data_buf[i] = tx_words[i];
        }
    } else {
        for (unsigned i = 0; i < nwords; ++i) {
            hw->data_buf[i] = 0U;
        }
    }

    hw->user.val = (typeof(hw->user)){
        .doutdin = 1,
        .usr_mosi = 1,
        .usr_miso = (rx_words != NULL),
    }.val;
    hw->ms_dlen.val = bits - 1U;

    const uint32_t start = esp_cpu_get_cycle_count();
    hw->cmd.val = (typeof(hw->cmd)){.update = 1}.val;
    while (hw->cmd.update) {
        if (esp_cpu_get_cycle_count() - start >= w->timeout_cycles) {
            goto fault;
        }
    }
    hw->cmd.val = (typeof(hw->cmd)){.usr = 1}.val;
    while (hw->cmd.usr) {
        if (!hw->cmd.usr || !hw->cmd.usr) {
            break;
        }
        if (esp_cpu_get_cycle_count() - start >= w->timeout_cycles) {
            goto fault;
        }
    }

    if (rx_words) {
        for (unsigned i = 0; i < nwords; ++i) {
            rx_words[i] = hw->data_buf[i];
        }
    }
    return true;

fault:
    w->faulted = true;
    esp_jtag_spi_select_gpio(w, true);
    esp_fast_gpio_output(w->clk, false);
    esp_fast_gpio_output(w->tdi, false);
    esp_fast_gpio_output(w->tms, false);
    return false;
}

static inline IRAM_ATTR void esp_jtag_spi_pack_tdi(const uint8_t *cycles, size_t start,
                                                   size_t run, uint32_t *words)
{
    const size_t nwords = (run + 31U) >> 5;
    memset(words, 0, nwords * sizeof(uint32_t));
    for (size_t k = 0; k < run; ++k) {
        const size_t idx = start + k;
        const uint8_t sym = (cycles[idx >> 2] >> ((idx & 3U) * 2U)) & 3U;
        if (sym & 1U) {
            words[k >> 5] |= (1U << (k & 31U));
        }
    }
}

static inline IRAM_ATTR void esp_jtag_spi_unpack_tdo(const uint32_t *words, uint8_t *tdo,
                                                     size_t start, size_t run)
{
    for (size_t k = 0; k < run; ++k) {
        if ((words[k >> 5] >> (k & 31U)) & 1U) {
            const size_t dst = start + k;
            tdo[dst >> 3] |= (uint8_t)(1U << (dst & 7U));
        }
    }
}

#endif /* PROBEX_ESP_JTAG_SPI_H */
