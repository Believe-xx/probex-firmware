/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef PROBEX_HPM_USB_COMPLETION_H
#define PROBEX_HPM_USB_COMPLETION_H

#include <stdbool.h>
#include <stdint.h>

/* After EP0, bound the wait for either vendor direction to one competing
 * transfer. A new sample IN can already be complete at every poll. */
static inline uint32_t hpm_paced_vendor_completion(uint32_t done, uint32_t in_mask,
                                                   uint32_t out_mask, bool last_out)
{
    if ((done & out_mask) && (!last_out || !(done & in_mask)))
        return out_mask;
    return done & in_mask;
}

#endif
