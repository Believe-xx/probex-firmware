/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
/* Minimal CherryUSB alignment/section stub for TCP-only ESP-IDF builds. */
#ifndef PROBEX_ESP_USBD_CORE_STUB_H
#define PROBEX_ESP_USBD_CORE_STUB_H

#define CONFIG_USB_ALIGN_SIZE 8U
#define USB_NOCACHE_RAM_SECTION
#define USB_MEM_ALIGNX __attribute__((aligned(CONFIG_USB_ALIGN_SIZE)))

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

#endif
