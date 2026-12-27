/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef PROBER_EXECUTOR_ABORT_H
#define PROBER_EXECUTOR_ABORT_H
#include <stdbool.h>
#ifdef PROBEX_USB_REMOTE_ENGINE
#include "probex_usb.h"
#endif

static inline bool probex_core1_abort_pending(void)
{
#ifdef PROBEX_USB_REMOTE_ENGINE
    return probex_usb_protocol_reset_pending();
#else
    return false;
#endif
}
#endif
