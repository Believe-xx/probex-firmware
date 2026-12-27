// SPDX-License-Identifier: BSD-3-Clause
#pragma once

/* Shared with ezh_program.S. Only CPU1 constructs fields. There is no
 * pointer or opcode supplied by the host in the EZH command stream. */
#define EZH_IMAGE_BASE 0x04000000
#define EZH_CAPTURE    1
#define EZH_SWD        2
#define EZH_RAW        4
#define EZH_MORE       8
#define EZH_PARITY    16
#define EZH_SWD_ACK   32
#define EZH_DMI_END   64
#define EZH_DP_END   128
#define EZH_DP_BYPASS_END 256
#define EZH_DP_V1    512
#define EZH_DR_ENDS (EZH_DMI_END | EZH_DP_END | EZH_DP_BYPASS_END)
#define EZH_LINES      1
#define EZH_SCAN       2
#define EZH_PARK       3
#define EZH_BURST      4
#define EZH_STREAM     5
#define EZH_STREAM_BITS 4096
#define EZH_BURST_HALF 2 /* ceil(150 / (2 * 50)). Actual phases are 2 + 1. */
#define EZH_BURST_OFFSET 0x1000
#define EZH_FIELDS    40

#ifndef __ASSEMBLER__
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t bits, tdi, tms, flags, rx;
} ezh_field_t;

#if PROBEX_PA6_EZH_50
bool pa6_ezh_jtag_stream(const uint8_t *src, unsigned fill, uint8_t *tdo,
                         unsigned bits, bool raw, bool park);
#endif
void pa6_ezh_init(void);
bool pa6_ezh_start(uint32_t half);
void pa6_ezh_stop(void);
bool pa6_ezh_lines(unsigned levels, unsigned dir);
unsigned pa6_ezh_levels(void);
unsigned pa6_ezh_dir(void);
bool pa6_ezh_scan(ezh_field_t *fields, unsigned count, bool park);
#endif
