/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef PROBEX_ESP_WIFI_PROV_H
#define PROBEX_ESP_WIFI_PROV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef void (*probex_wifi_ip_cb_t)(bool connected, const char *ip_str);

/** Initialize NVS, netif, Wi-Fi STA, and NimBLE BLE provisioning. */
void probex_wifi_prov_init(probex_wifi_ip_cb_t on_ip_change);

/** Return device hostname/service stem (e.g. "probex-a1b2c3"). */
const char *probex_wifi_hostname(void);

/** Return device serial suffix (e.g. "PXESP-A1B2C3"). */
const char *probex_wifi_serial(void);

/** Return current IPv4 string (or "" when disconnected). */
const char *probex_wifi_ip(void);

/** Copy the persistent user-defined device alias into @p out (max 32 bytes incl. NUL). */
void probex_wifi_get_alias(char *out, size_t out_len);

/** Persist a sanitized user-defined device alias in NVS (empty string clears it). */
bool probex_wifi_set_alias(const char *alias);

/** Return true if Wi-Fi STA currently has an IPv4 address. */
bool probex_wifi_is_connected(void);

/** Return true while BLE provisioning is active. */
bool probex_wifi_is_provisioning(void);

/** Clear stored Wi-Fi credentials from NVS and reboot into BLE provisioning. */
void probex_wifi_reset_provisioning(void);

/** Save Wi-Fi STA credentials to NVS and reboot to connect. */
bool probex_wifi_set_credentials(const char *ssid, const char *password);

/** Print current Wi-Fi/BLE provisioning status to stdout. */
void probex_wifi_print_status(void);

/** Poll the optional BOOT long-press reset button (call periodically from a task). */
void probex_wifi_button_poll(void);

#endif /* PROBEX_ESP_WIFI_PROV_H */
