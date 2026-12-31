/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
/* Minimal CDC line-coding stub for TCP-only ESP-IDF builds. */
#ifndef PROBEX_ESP_USBD_CDC_ACM_STUB_H
#define PROBEX_ESP_USBD_CDC_ACM_STUB_H

#include <stdint.h>

struct cdc_line_coding {
    uint32_t dwDTERate;
    uint8_t bCharFormat;
    uint8_t bParityType;
    uint8_t bDataBits;
};

#endif
