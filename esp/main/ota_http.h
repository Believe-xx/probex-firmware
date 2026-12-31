/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef PROBEX_ESP_OTA_HTTP_H
#define PROBEX_ESP_OTA_HTTP_H

#include <stdbool.h>

/** Cancel OTA rollback once the application has initialized cleanly. */
void probex_ota_mark_valid(void);

/** Start the HTTP OTA web server (idempotent; runs on Core 0). */
bool probex_ota_http_start(void);

#endif /* PROBEX_ESP_OTA_HTTP_H */
