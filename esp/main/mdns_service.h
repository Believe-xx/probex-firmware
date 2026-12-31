/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef PROBEX_ESP_MDNS_SERVICE_H
#define PROBEX_ESP_MDNS_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

void probex_mdns_start(const char *hostname, const char *serial, const char *alias,
                       uint16_t tcp_port, uint16_t http_port);
void probex_mdns_set_alias(const char *alias);
void probex_mdns_set_busy(bool busy);

#endif
