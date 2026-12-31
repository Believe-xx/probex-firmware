/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "mdns_service.h"

#include "esp_log.h"
#include "mdns.h"
#include "sdkconfig.h"

static const char *TAG = "probex_mdns";
static bool s_started;
static bool s_http_registered;

void probex_mdns_start(const char *hostname, const char *serial, const char *alias,
                       uint16_t tcp_port, uint16_t http_port)
{
    if (s_started || !hostname || !serial) {
        return;
    }
    if (mdns_init() != ESP_OK) {
        ESP_LOGW(TAG, "mDNS init failed");
        return;
    }

#if CONFIG_IDF_TARGET_ESP32C6
    const char *board = "esp32c6";
#elif CONFIG_IDF_TARGET_ESP32S3
    const char *board = "esp32s3";
#else
    const char *board = "esp32";
#endif
    const char *safe_alias = alias ? alias : "";
    mdns_txt_item_t txt[] = {
        {"board", board},
        {"proto", "2.0"},
        {"serial", serial},
        {"alias", safe_alias},
        {"busy", "0"},
    };
    if (mdns_hostname_set(hostname) != ESP_OK || mdns_instance_name_set(serial) != ESP_OK ||
        mdns_service_add(serial, "_probex", "_tcp", tcp_port, txt, sizeof(txt) / sizeof(txt[0])) != ESP_OK) {
        ESP_LOGW(TAG, "ProbeX mDNS service registration failed");
        mdns_free();
        return;
    }
    s_started = true;

    if (http_port != 0U) {
        mdns_txt_item_t http_txt[] = {
            {"path", "/"},
            {"serial", serial},
            {"alias", safe_alias},
        };
        if (mdns_service_add(serial, "_http", "_tcp", http_port, http_txt,
                             sizeof(http_txt) / sizeof(http_txt[0])) == ESP_OK) {
            s_http_registered = true;
        }
    }
    ESP_LOGI(TAG, "mDNS advertising tcp://%s.local:%u (_probex._tcp)%s",
             hostname, tcp_port, s_http_registered ? " + _http._tcp" : "");
}

void probex_mdns_set_alias(const char *alias)
{
    if (!s_started) {
        return;
    }
    const char *val = alias ? alias : "";
    (void)mdns_service_txt_item_set("_probex", "_tcp", "alias", val);
    if (s_http_registered) {
        (void)mdns_service_txt_item_set("_http", "_tcp", "alias", val);
    }
}

void probex_mdns_set_busy(bool busy)
{
    if (!s_started) {
        return;
    }
    (void)mdns_service_txt_item_set("_probex", "_tcp", "busy", busy ? "1" : "0");
}
