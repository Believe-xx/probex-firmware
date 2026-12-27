/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Central board pinout table & binary-patchable Flash pin configuration
 * (`AG32PINS`) for AG32 ProbeX (AG32VF303 / AG32VF407, AGRV2K die).
 *
 * Two zero-Supra ways to customize debug pins:
 *   1. Zero-compiler binary patch (recommended):
 *        python firmware/ports/ag32/ag32_pinmap.py --in probex.bin --out custom.bin \
 *          --swclk PIN_21 --swdio PIN_22 --nrst PIN_14 --flash probe-rs
 *   2. Source/CMake override:
 *        Pass `-DAG32_PIN_SWCLK=21 -DAG32_PIN_SWDIO=22 ...` (0 = disabled/Hi-Z)
 *        or edit the defaults below.
 */
#ifndef PROBEX_AG32_BOARD_PINS_H
#define PROBEX_AG32_BOARD_PINS_H

#include "fpga_abi.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef PROBEX_AG32_HOST_TEST
#include "alta.h"

/* Default PL061 GPIO port used by the 0-LUT 200 MHz ITIM GPIO fallback backend. */
#ifndef AG32_DBG_GPIO_BANK
#define AG32_DBG_GPIO_BANK      8U
#endif
#ifndef AG32_DBG_GPIO_BASE
#define AG32_DBG_GPIO_BASE      ((uintptr_t)GPIO8)
#define AG32_DBG_GPIO_APB_MASK  APB_MASK_GPIO8
#endif

/* Bit assignments inside AG32_DBG_GPIO_BASE (PL061 8-bit port):
 *   bit 0: SWDIO / TMS   (L48: PIN_11 U4-6 | Q32: PIN_9  H6-5 | L100: PIN_44)
 *   bit 1: SWCLK / TCK   (L48: PIN_10 U4-5 | Q32: PIN_8  H6-4 | L100: PIN_41)
 *   bit 2: nSRST         (L48: PIN_14 U4-9 | Q32: PIN_12 H6-8 | L100: PIN_38)
 *   bit 3: TDI           (L48: PIN_12 U4-7 | Q32: PIN_10 H6-6 | L100: PIN_98)
 *   bit 4: TDO           (L48: PIN_13 U4-8 | Q32: PIN_11 H6-7 | L100: opt)
 */
#ifndef AG32_DBG_PIN_SWDIO_BIT
#define AG32_DBG_PIN_SWDIO_BIT  (1U << 0)
#endif
#ifndef AG32_DBG_PIN_SWCLK_BIT
#define AG32_DBG_PIN_SWCLK_BIT  (1U << 1)
#endif
#ifndef AG32_DBG_PIN_NRST_BIT
#define AG32_DBG_PIN_NRST_BIT   (1U << 2)
#endif
#ifndef AG32_DBG_PIN_TDI_BIT
#define AG32_DBG_PIN_TDI_BIT    (1U << 3)
#endif
#ifndef AG32_DBG_PIN_TDO_BIT
#define AG32_DBG_PIN_TDO_BIT    (1U << 4)
#endif

#endif /* PROBEX_AG32_HOST_TEST */

/* =========================================================================
 * Package Identity & Official Dev-Board Default Physical Pin Assignments
 *
 * Prebuilt bitstream `dbg_pad[]` crossbar pool by package:
 *
 *   AGRV2KL48 (48-pin, AG32VF303CCT6 / AG32VF407CCT6 official TCX board U4 2x20):
 *     pad[0..15] = PIN_{10,11,12,13,14,15,18,19,21,22,35,38,39,29,25,26}
 *     Default    = U4-5..10: SWCLK=10, SWDIO=11, TDI=12, TDO=13, nRST=14, nTRST=15, DIR=0(off)
 *     CDC-UART0  = Main header U4-11(PIN_16 TX) / U4-12(PIN_17 RX) [ROM ISP stays on J1 PIN_30/31]
 *     Fixed      = USB1(PIN_32/33), J1 SWD(PIN_34/37), W25Q16(PIN_40..46)
 *
 *   AGRV2KQ32 (32-pin, AG32VF303KCU6 official 2025 TCX board U4 2x20):
 *     pad[0..15] = PIN_{8,9,10,11,12,5,28,13,14,18,19,7,26,27,20,21}
 *     Default    = U4-7..11 + U4-5: SWCLK=8, SWDIO=9, TDI=10, TDO=11, nRST=12, nTRST=5, DIR=0(off)
 *     CDC-UART0  = Main header U4-19(PIN_29 TX) / U4-20(PIN_31 RX) [ROM ISP stays on J1 PIN_20/21]
 *     Fixed      = USB1(PIN_22/23), J1 SWD(PIN_24/25), HSE(PIN_2/3)
 *
 *   AGRV2KL100 (100-pin legacy 8-pad pool):
 *     pad[0..7]  = PIN_{4,3,2,7,15,1,5,16}
 * ========================================================================= */
#define AG32_PKG_ID_Q32         32U
#define AG32_PKG_ID_L48         48U
#define AG32_PKG_ID_L100        100U

#define AG32_MODE_ID_NONE       0U
#define AG32_MODE_ID_FPGA       1U
#define AG32_MODE_ID_ALLPINS    2U

#if defined(AG32_PKG_Q32)
#define AG32_PACKAGE_ID         AG32_PKG_ID_Q32
#define AG32_PACKAGE_NUM_PADS   16U
#define AG32_PAD_PIN_TABLE_INIT { 8U, 9U, 10U, 11U, 12U, 5U, 28U, 13U, 14U, 18U, 19U, 7U, 26U, 27U, 20U, 21U }
#define AG32_DEFAULT_PIN_SWCLK  8U
#define AG32_DEFAULT_PIN_SWDIO  9U
#define AG32_DEFAULT_PIN_TDI    10U
#define AG32_DEFAULT_PIN_TDO    11U
#define AG32_DEFAULT_PIN_NRST   12U
#define AG32_DEFAULT_PIN_NTRST  5U
#define AG32_DEFAULT_PIN_DIR    0U
#elif defined(AG32_PKG_L48)
#define AG32_PACKAGE_ID         AG32_PKG_ID_L48
#define AG32_PACKAGE_NUM_PADS   16U
#define AG32_PAD_PIN_TABLE_INIT { 10U, 11U, 12U, 13U, 14U, 15U, 18U, 19U, 21U, 22U, 35U, 38U, 39U, 29U, 25U, 26U }
#define AG32_DEFAULT_PIN_SWCLK  10U
#define AG32_DEFAULT_PIN_SWDIO  11U
#define AG32_DEFAULT_PIN_TDI    12U
#define AG32_DEFAULT_PIN_TDO    13U
#define AG32_DEFAULT_PIN_NRST   14U
#define AG32_DEFAULT_PIN_NTRST  15U
#define AG32_DEFAULT_PIN_DIR    0U
#else
#define AG32_PACKAGE_ID         AG32_PKG_ID_L100
#define AG32_PACKAGE_NUM_PADS   8U
#define AG32_PAD_PIN_TABLE_INIT { 4U, 3U, 2U, 7U, 15U, 1U, 5U, 16U }
#define AG32_DEFAULT_PIN_SWCLK  4U
#define AG32_DEFAULT_PIN_SWDIO  3U
#define AG32_DEFAULT_PIN_TDI    2U
#define AG32_DEFAULT_PIN_TDO    7U
#define AG32_DEFAULT_PIN_NRST   15U
#define AG32_DEFAULT_PIN_NTRST  1U
#define AG32_DEFAULT_PIN_DIR    5U
#endif

#if defined(AG32_MODE_FPGA)
#define AG32_BITSTREAM_MODE_ID  AG32_MODE_ID_FPGA
#elif defined(AG32_MODE_ALLPINS)
#define AG32_BITSTREAM_MODE_ID  AG32_MODE_ID_ALLPINS
#else
#define AG32_BITSTREAM_MODE_ID  AG32_MODE_ID_NONE
#endif

#ifndef AG32_PIN_SWCLK
#define AG32_PIN_SWCLK          AG32_DEFAULT_PIN_SWCLK
#endif
#ifndef AG32_PIN_SWDIO
#define AG32_PIN_SWDIO          AG32_DEFAULT_PIN_SWDIO
#endif
#ifndef AG32_PIN_TDI
#define AG32_PIN_TDI            AG32_DEFAULT_PIN_TDI
#endif
#ifndef AG32_PIN_TDO
#define AG32_PIN_TDO            AG32_DEFAULT_PIN_TDO
#endif
#ifndef AG32_PIN_NRST
#define AG32_PIN_NRST           AG32_DEFAULT_PIN_NRST
#endif
#ifndef AG32_PIN_NTRST
#define AG32_PIN_NTRST          AG32_DEFAULT_PIN_NTRST
#endif
#ifndef AG32_PIN_DIR
#define AG32_PIN_DIR            AG32_DEFAULT_PIN_DIR
#endif

/* Legacy pad-index defaults (still honored if explicitly overridden on older scripts) */
#ifndef AG32_FPGA_PAD_SWCLK
#define AG32_FPGA_PAD_SWCLK     0U
#endif
#ifndef AG32_FPGA_PAD_SWDIO
#define AG32_FPGA_PAD_SWDIO     1U
#endif
#ifndef AG32_FPGA_PAD_TDI
#define AG32_FPGA_PAD_TDI       2U
#endif
#ifndef AG32_FPGA_PAD_TDO
#define AG32_FPGA_PAD_TDO       3U
#endif
#ifndef AG32_FPGA_PAD_NRST
#define AG32_FPGA_PAD_NRST      4U
#endif
#ifndef AG32_FPGA_PAD_NTRST
#define AG32_FPGA_PAD_NTRST     5U
#endif
#ifndef AG32_FPGA_PAD_DIR
#define AG32_FPGA_PAD_DIR       6U
#endif

/* =========================================================================
 * Binary-Patchable 32-Byte Flash Pinout Block (`AG32PINS`)
 *
 * Embedded in `.flash.pincfg` so `ag32_pinmap.py` can remap any signal to any
 * crossbar pad (or 0-LUT GPIO bit) directly inside `probex.bin` without a
 * compiler or AGM Supra. `crc32 == 0` accepts the compile-time default; patched
 * images carry standard IEEE CRC32 over bytes [0..27].
 * ========================================================================= */
#define AG32_PINCFG_MAGIC0      0x32334741UL /* "AG32" */
#define AG32_PINCFG_MAGIC1      0x534E4950UL /* "PINS" */
#define AG32_PINCFG_VERSION     1U

typedef struct {
    uint32_t magic0;
    uint32_t magic1;
    uint8_t  version;
    uint8_t  package_id;
    uint8_t  bitstream_id;
    uint8_t  num_pads;
    uint8_t  pin_swclk;
    uint8_t  pin_swdio;
    uint8_t  pin_tdi;
    uint8_t  pin_tdo;
    uint8_t  pin_nrst;
    uint8_t  pin_ntrst;
    uint8_t  pin_dir;
    uint8_t  gpio_bank;
    uint8_t  gpio_swdio_bit;
    uint8_t  gpio_swclk_bit;
    uint8_t  gpio_nrst_bit;
    uint8_t  gpio_tdi_bit;
    uint8_t  gpio_tdo_bit;
    uint8_t  reserved[3];
    uint32_t crc32;
} ag32_pin_config_t;

_Static_assert(sizeof(ag32_pin_config_t) == 32U, "ag32_pin_config_t must be 32 bytes");

static inline uint32_t ag32_pincfg_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFUL;
    for (size_t i = 0U; i < len; ++i) {
        crc ^= (uint32_t)data[i];
        for (unsigned b = 0U; b < 8U; ++b) {
            crc = (crc & 1UL) ? ((crc >> 1) ^ 0xEDB88320UL) : (crc >> 1);
        }
    }
    return crc ^ 0xFFFFFFFFUL;
}

static inline bool ag32_pincfg_valid(const ag32_pin_config_t *cfg)
{
    if (cfg == NULL || cfg->magic0 != AG32_PINCFG_MAGIC0 ||
        cfg->magic1 != AG32_PINCFG_MAGIC1 || cfg->version != AG32_PINCFG_VERSION) {
        return false;
    }
    if (cfg->crc32 == 0UL) {
        return true;
    }
    return ag32_pincfg_crc32((const uint8_t *)cfg, offsetof(ag32_pin_config_t, crc32)) == cfg->crc32;
}

static inline uint8_t ag32_pin_to_pad(const uint8_t *pad_pins, uint8_t num_pads,
                                      uint8_t chip_pin, uint8_t fallback_pad)
{
    if (chip_pin == 0U) {
        return AGPX_PAD_DISABLED;
    }
    for (uint8_t i = 0U; i < num_pads; ++i) {
        if (pad_pins[i] == chip_pin) {
            return i;
        }
    }
    return fallback_pad;
}

/* Board identity & clock defaults (actual CPU & FPGA Hz are queried at runtime) */
#define AG32_BOARD_CPU_HZ        160000000UL
#define AG32_BOARD_FPGA_SWD_MAX  20000000UL
#define AG32_BOARD_FPGA_JTAG_MAX 20000000UL
#define AG32_BOARD_GPIO_SWD_MAX  10000000UL
#define AG32_BOARD_CJTAG_MAX     4000000UL

#endif /* PROBEX_AG32_BOARD_PINS_H */
