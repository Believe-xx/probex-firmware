/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "ota_http.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "mdns_service.h"
#include "probex_build_info.h"
#include "sdkconfig.h"
#include "status_led.h"
#include "tcp_server.h"
#include "wifi_prov.h"

static const char *TAG = "probex_ota";

#if CONFIG_PROBEX_ENABLE_HTTP_OTA

static httpd_handle_t s_httpd;
static atomic_bool s_ota_in_progress;
static esp_timer_handle_t s_reboot_timer;

static const char s_index_html[] =
    "<!doctype html><html><head><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>ProbeX ESP32-S3</title>"
    "<style>body{font-family:system-ui,sans-serif;max-width:540px;margin:2rem auto;padding:0 1rem;"
    "background:#111;color:#eee}h1{font-size:1.3rem;margin-bottom:.6rem}h2{font-size:1rem;margin:1.2rem 0 .5rem}"
    "pre{background:#1d1d1d;padding:.8rem;border-radius:6px;overflow:auto;font-size:.85rem}"
    ".row{display:flex;gap:.5rem;align-items:center;flex-wrap:wrap}"
    "input[type=text]{flex:1;min-width:160px;padding:.5rem .7rem;border-radius:6px;border:1px solid #333;"
    "background:#1d1d1d;color:#eee}button{padding:.55rem 1rem;border:0;border-radius:6px;"
    "background:#2563eb;color:#fff;cursor:pointer}button.alt{background:#0f766e}button:disabled{opacity:.5}"
    "progress{width:100%;height:18px;margin:.8rem 0}</style></head><body>"
    "<h1>ProbeX ESP32-S3 Console &amp; OTA</h1>"
    "<pre id=info>Loading...</pre>"
    "<h2>Device Identification</h2>"
    "<div class=row>"
    "<input type=text id=al maxlength=31 placeholder='Device alias (e.g. bench-ch585)'>"
    "<button onclick=saveAlias()>Save Alias</button>"
    "<button class=alt onclick=ident()>Identify LED (5s)</button>"
    "</div>"
    "<h2>HTTP OTA Firmware Upgrade</h2>"
    "<div class=row><input type=file id=f accept='.bin'>"
    "<button id=b onclick=up()>Upload &amp; Flash (.bin)</button></div>"
    "<progress id=p value=0 max=100></progress>"
    "<pre id=msg></pre>"
    "<script>"
    "function load(){fetch('/status').then(r=>r.json()).then(j=>{"
    "info.textContent=JSON.stringify(j,null,2);al.value=j.alias||'';});}"
    "load();"
    "function saveAlias(){fetch('/alias',{method:'POST',body:al.value}).then(r=>r.text()).then(t=>{msg.textContent=t;load();});}"
    "function ident(){fetch('/identify?ms=5000',{method:'POST'}).then(r=>r.text()).then(t=>msg.textContent=t);}"
    "function up(){"
    "const file=f.files[0];if(!file){msg.textContent='Select a .bin file';return;}"
    "b.disabled=true;msg.textContent='Uploading '+file.size+' bytes...';"
    "const x=new XMLHttpRequest();x.open('POST','/ota',true);"
    "x.upload.onprogress=e=>{if(e.lengthComputable)p.value=Math.round(e.loaded*100/e.total);};"
    "x.onload=()=>{msg.textContent=x.status+' '+x.responseText;b.disabled=false;};"
    "x.onerror=()=>{msg.textContent='Network error';b.disabled=false;};"
    "x.send(file);}"
    "</script></body></html>";

static void reboot_cb(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "Rebooting into updated OTA partition...");
    esp_restart();
}

static esp_err_t handle_index(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, s_index_html, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t handle_status(httpd_req_t *req)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    const char *host = probex_wifi_hostname();
    char alias[32];
    probex_wifi_get_alias(alias, sizeof(alias));
    char buf[640];
    int len = snprintf(buf, sizeof(buf),
                       "{\"version\":\"%s\",\"git_sha\":\"%s\",\"build_utc\":\"%s\","
                       "\"profile\":\"%s\",\"serial\":\"%s\",\"hostname\":\"%s\","
                       "\"mdns\":\"%s.local\",\"alias\":\"%s\",\"ip\":\"%s\","
                       "\"tcp_port\":%u,\"busy\":%s,"
                       "\"running_partition\":\"%s\",\"next_partition\":\"%s\","
                       "\"free_heap\":%lu,\"uptime_ms\":%llu,\"ota_in_progress\":%s}\n",
                       PROBER_FIRMWARE_VERSION,
                       PROBER_FIRMWARE_GIT_SHA,
                       PROBER_FIRMWARE_BUILD_UTC,
                       PROBER_FIRMWARE_PROFILE,
                       probex_wifi_serial(),
                       host,
                       host,
                       alias,
                       probex_wifi_ip(),
                       (unsigned)CONFIG_PROBEX_TCP_PORT,
                       probex_tcp_usb_rx_blocked() ? "true" : "false",
                       running ? running->label : "unknown",
                       next ? next->label : "none",
                       (unsigned long)esp_get_free_heap_size(),
                       (unsigned long long)(esp_timer_get_time() / 1000ULL),
                       atomic_load(&s_ota_in_progress) ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, len);
}

static esp_err_t handle_identify_post(httpd_req_t *req)
{
    uint32_t ms = 5000U;
    char query[64];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        char val[16];
        if (httpd_query_key_value(query, "ms", val, sizeof(val)) == ESP_OK) {
            unsigned long parsed = strtoul(val, NULL, 10);
            if (parsed <= 30000UL) {
                ms = (uint32_t)parsed;
            }
        }
    }
    probex_esp_status_led_identify(ms);
    char resp[64];
    int rlen = snprintf(resp, sizeof(resp), "{\"ok\":true,\"identify_ms\":%lu}\n", (unsigned long)ms);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, resp, rlen);
}

static esp_err_t handle_alias_post(httpd_req_t *req)
{
    if (req->content_len > 64U) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Alias too long");
        return ESP_FAIL;
    }
    char body[65] = {0};
    size_t received = 0U;
    while (received < req->content_len) {
        int n = httpd_req_recv(req, body + received, req->content_len - received);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (n <= 0) {
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Receive failed");
            return ESP_FAIL;
        }
        received += (size_t)n;
    }
    body[received] = '\0';
    if (!probex_wifi_set_alias(body)) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to persist alias");
        return ESP_FAIL;
    }
    char saved[32];
    probex_wifi_get_alias(saved, sizeof(saved));
#if CONFIG_PROBEX_ENABLE_MDNS
    probex_mdns_set_alias(saved);
#endif
    char resp[96];
    int rlen = snprintf(resp, sizeof(resp), "{\"ok\":true,\"alias\":\"%s\"}\n", saved);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, resp, rlen);
}

static esp_err_t handle_ota_post(httpd_req_t *req)
{
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_ota_in_progress, &expected, true)) {
        httpd_resp_send_custom_err(req, "409 Conflict", "OTA already in progress");
        return ESP_FAIL;
    }

    const esp_partition_t *update_part = esp_ota_get_next_update_partition(NULL);
    if (!update_part) {
        atomic_store(&s_ota_in_progress, false);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No OTA update partition");
        return ESP_FAIL;
    }

    const int total = req->content_len;
    if (total <= 0 || (size_t)total > update_part->size) {
        atomic_store(&s_ota_in_progress, false);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid firmware size");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Starting HTTP OTA: %d bytes -> partition '%s' (0x%08lx)",
             total, update_part->label, (unsigned long)update_part->address);

    esp_ota_handle_t ota_handle = 0;
    esp_err_t err = esp_ota_begin(update_part, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle);
    if (err != ESP_OK) {
        atomic_store(&s_ota_in_progress, false);
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "esp_ota_begin failed");
        return ESP_FAIL;
    }

    uint8_t *buf = malloc(4096);
    if (!buf) {
        (void)esp_ota_abort(ota_handle);
        atomic_store(&s_ota_in_progress, false);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return ESP_FAIL;
    }

    int received = 0;
    bool first_chunk = true;
    while (received < total) {
        int to_read = total - received;
        if (to_read > 4096) {
            to_read = 4096;
        }
        int n = httpd_req_recv(req, (char *)buf, to_read);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (n <= 0) {
            ESP_LOGE(TAG, "OTA recv failed at %d/%d", received, total);
            err = ESP_FAIL;
            break;
        }
        if (first_chunk) {
            first_chunk = false;
            if (buf[0] != 0xE9U) {
                ESP_LOGE(TAG, "Invalid ESP image magic: 0x%02x", buf[0]);
                err = ESP_ERR_INVALID_ARG;
                break;
            }
        }
        err = esp_ota_write(ota_handle, buf, (size_t)n);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed: %s", esp_err_to_name(err));
            break;
        }
        received += n;
    }
    free(buf);

    if (err != ESP_OK) {
        (void)esp_ota_abort(ota_handle);
        atomic_store(&s_ota_in_progress, false);
        httpd_resp_send_err(req, err == ESP_ERR_INVALID_ARG ? HTTPD_400_BAD_REQUEST
                                                            : HTTPD_500_INTERNAL_SERVER_ERROR,
                            "OTA write failed");
        return ESP_FAIL;
    }

    err = esp_ota_end(ota_handle);
    if (err != ESP_OK) {
        atomic_store(&s_ota_in_progress, false);
        ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Image validation failed");
        return ESP_FAIL;
    }

    err = esp_ota_set_boot_partition(update_part);
    if (err != ESP_OK) {
        atomic_store(&s_ota_in_progress, false);
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to set boot partition");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "HTTP OTA complete (%d bytes -> '%s'), scheduling reboot", received, update_part->label);
    char resp[160];
    int rlen = snprintf(resp, sizeof(resp),
                        "{\"ok\":true,\"bytes\":%d,\"partition\":\"%s\",\"rebooting\":true}\n",
                        received, update_part->label);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, resp, rlen);

    if (!s_reboot_timer) {
        const esp_timer_create_args_t targs = {.callback = reboot_cb, .name = "ota_reboot"};
        (void)esp_timer_create(&targs, &s_reboot_timer);
    }
    if (s_reboot_timer) {
        (void)esp_timer_start_once(s_reboot_timer, 500000ULL);
    } else {
        esp_restart();
    }
    return ESP_OK;
}

bool probex_ota_http_start(void)
{
    if (s_httpd) {
        return true;
    }
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = CONFIG_PROBEX_OTA_HTTP_PORT;
    cfg.core_id = 0;
    cfg.task_priority = 3;
    cfg.stack_size = 6144;
    cfg.recv_wait_timeout = 15;
    cfg.send_wait_timeout = 10;
    cfg.lru_purge_enable = true;

    esp_err_t err = httpd_start(&s_httpd, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start HTTP OTA server on port %u: %s",
                 (unsigned)cfg.server_port, esp_err_to_name(err));
        return false;
    }

    static const httpd_uri_t uri_index = {.uri = "/", .method = HTTP_GET, .handler = handle_index};
    static const httpd_uri_t uri_status = {.uri = "/status", .method = HTTP_GET, .handler = handle_status};
    static const httpd_uri_t uri_ota = {.uri = "/ota", .method = HTTP_POST, .handler = handle_ota_post};
    static const httpd_uri_t uri_identify = {.uri = "/identify", .method = HTTP_POST, .handler = handle_identify_post};
    static const httpd_uri_t uri_alias = {.uri = "/alias", .method = HTTP_POST, .handler = handle_alias_post};
    (void)httpd_register_uri_handler(s_httpd, &uri_index);
    (void)httpd_register_uri_handler(s_httpd, &uri_status);
    (void)httpd_register_uri_handler(s_httpd, &uri_ota);
    (void)httpd_register_uri_handler(s_httpd, &uri_identify);
    (void)httpd_register_uri_handler(s_httpd, &uri_alias);

    ESP_LOGI(TAG, "HTTP console/OTA listening on port %u (/, /status, /ota, /identify, /alias)",
             (unsigned)cfg.server_port);
    return true;
}

#else

bool probex_ota_http_start(void)
{
    return false;
}

#endif /* CONFIG_PROBEX_ENABLE_HTTP_OTA */

void probex_ota_mark_valid(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;
    if (running && esp_ota_get_state_partition(running, &ota_state) == ESP_OK &&
        ota_state == ESP_OTA_IMG_PENDING_VERIFY) {
        if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
            ESP_LOGI(TAG, "OTA image on '%s' verified and confirmed valid", running->label);
        }
    }
}
