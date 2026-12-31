/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef PROBEX_ESP_TRANSPORT_H
#define PROBEX_ESP_TRANSPORT_H

#include <stdbool.h>
#include <stdint.h>

void probex_esp_transport_init(void);
void probex_esp_transport_bind_task(void);
void probex_esp_transport_set_link_up(bool up);
void probex_esp_transport_wait(uint32_t timeout_ms);
void probex_transport_wake(void);
bool probex_service_transports(void);

#endif
