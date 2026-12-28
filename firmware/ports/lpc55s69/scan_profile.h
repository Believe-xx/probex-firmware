// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#if PROBEX_PA6_EZH_PROFILE
#include "probex_pal.h"
/* Single outstanding request only. Tick sums and counts wrap modulo
 * 2^32 and have one writer each. Read via EP0 between bulk requests. */
typedef struct {
    uint32_t out_first, out_last, out_count, out_service;
    uint32_t in_start, in_last, in_count, in_service;
    uint32_t published, peek, parse_ticks, consume_ticks;
    uint32_t begin, end, submit, accepted;
} pa6_path_t;
extern volatile pa6_path_t pa6_path;
#define PATH_MARK(field) (pa6_path.field = probex_pal_cycles32_now())
#else
#define PATH_MARK(field) ((void)0)
#endif
