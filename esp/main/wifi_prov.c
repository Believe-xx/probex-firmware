/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "wifi_prov.h"

#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "network_provisioning/manager.h"
#include "network_provisioning/scheme_ble.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "probex_wifi";

static char s_hostname[24];
static char s_service_name[24];
static char s_serial[24];
static char s_pop[32];
static char s_ip_str[16];
static char s_alias[32];
static portMUX_TYPE s_alias_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_connected;
static bool s_provisioning;
/* The default event loop owns the retry state; the timer merely posts a wakeup. */
ESP_EVENT_DEFINE_BASE(PROBEX_WIFI_RETRY);
static esp_timer_handle_t s_retry_timer;
static uint32_t s_retry_delay_s = 1;
static probex_wifi_ip_cb_t s_on_ip_change;
static int64_t s_btn_pressed_us;

static void build_identities(void)
{
    uint8_t mac[6] = {0};
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_STA));
    snprintf(s_hostname, sizeof(s_hostname), "probex-%02x%02x%02x", mac[3], mac[4], mac[5]);
    snprintf(s_service_name, sizeof(s_service_name), "PROBEX-%02X%02X%02X", mac[3], mac[4], mac[5]);
    snprintf(s_serial, sizeof(s_serial), "PXESP-%02X%02X%02X", mac[3], mac[4], mac[5]);

#if defined(CONFIG_PROBEX_BLE_POP_CUSTOM)
    if (strlen(CONFIG_PROBEX_BLE_POP_CUSTOM) > 0) {
        snprintf(s_pop, sizeof(s_pop), "%s", CONFIG_PROBEX_BLE_POP_CUSTOM);
        return;
    }
#endif
    snprintf(s_pop, sizeof(s_pop), "px-%02x%02x%02x", mac[3], mac[4], mac[5]);
}

static void start_ble_provisioning(void)
{
    s_provisioning = true;

    network_prov_mgr_config_t cfg = {
        .scheme = network_prov_scheme_ble,
#if CONFIG_PROBEX_FREE_BLE_AFTER_PROV
        .scheme_event_handler = NETWORK_PROV_SCHEME_BLE_EVENT_HANDLER_FREE_BLE,
#else
        .scheme_event_handler = NETWORK_PROV_EVENT_HANDLER_NONE,
#endif
    };
    ESP_ERROR_CHECK(network_prov_mgr_init(cfg));

    /* Custom 128-bit UUID for ProbeX BLE provisioning discovery. */
    uint8_t custom_uuid[16] = {
        0xb4, 0xdf, 0x5a, 0x1c, 0x3f, 0x6b, 0xf4, 0xbf,
        0xea, 0x4a, 0x82, 0x03, 0x04, 0x90, 0x1a, 0x02,
    };
    network_prov_scheme_ble_set_service_uuid(custom_uuid);

    ESP_LOGI(TAG, "Starting BLE Wi-Fi provisioning");
    ESP_LOGI(TAG, "  BLE Name: %s", s_service_name);
    ESP_LOGI(TAG, "  PoP:      %s", s_pop);
    ESP_LOGI(TAG, "Use the 'ESP BLE Prov' app or tools/ble_provision.py to configure Wi-Fi.");

    ESP_ERROR_CHECK(network_prov_mgr_start_provisioning(
        NETWORK_PROV_SECURITY_1,
        (const void *)s_pop,
        s_service_name,
        NULL));
}

static void retry_timer_cb(void *arg)
{
    (void)arg;
    if (esp_event_post(PROBEX_WIFI_RETRY, 0, NULL, 0, 0) != ESP_OK) {
        /* Keep the timer task nonblocking when the default event queue is full. */
        (void)esp_timer_start_once(s_retry_timer, 1000000U);
    }
}

static void schedule_retry(void)
{
    if (esp_timer_is_active(s_retry_timer)) {
        return;
    }
    const uint32_t delay = s_retry_delay_s;
    s_retry_delay_s = delay < 16U ? 2U * delay : 30U;
    ESP_LOGI(TAG, "Wi-Fi reconnect in %lu s", (unsigned long)delay);
    const esp_err_t err = esp_timer_start_once(s_retry_timer, delay * 1000000U);
    if (err != ESP_ERR_INVALID_STATE) { /* an active timer already covers this retry */
        ESP_ERROR_CHECK(err);
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == PROBEX_WIFI_RETRY) {
        if (!s_provisioning && !s_connected && esp_wifi_connect() != ESP_OK) {
            schedule_retry();
        }
    } else if (base == NETWORK_PROV_EVENT) {
        switch (id) {
        case NETWORK_PROV_START:
            ESP_LOGI(TAG, "Provisioning started");
            break;
        case NETWORK_PROV_WIFI_CRED_RECV: {
            const wifi_sta_config_t *sta = (const wifi_sta_config_t *)data;
            ESP_LOGI(TAG, "Received Wi-Fi credentials for SSID '%s'", (const char *)sta->ssid);
            break;
        }
        case NETWORK_PROV_WIFI_CRED_FAIL: {
            const network_prov_wifi_sta_fail_reason_t *reason =
                (const network_prov_wifi_sta_fail_reason_t *)data;
            ESP_LOGE(TAG, "Provisioning failed (%s). Resetting state machine.",
                     (*reason == NETWORK_PROV_WIFI_STA_AUTH_ERROR) ? "auth error" : "AP not found");
            network_prov_mgr_reset_wifi_sm_state_on_failure();
            break;
        }
        case NETWORK_PROV_WIFI_CRED_SUCCESS:
            ESP_LOGI(TAG, "Wi-Fi provisioning succeeded");
            s_retry_delay_s = 1U;
            break;
        case NETWORK_PROV_END:
            s_provisioning = false;
            network_prov_mgr_deinit();
            if (!s_connected) {
                schedule_retry();
            }
#if CONFIG_PROBEX_FREE_BLE_AFTER_PROV
            /* Safe to turn off Wi-Fi modem-sleep once BLE is torn down. */
            (void)esp_wifi_set_ps(WIFI_PS_NONE);
#endif
            ESP_LOGI(TAG, "Provisioning stopped");
            break;
        default:
            break;
        }
    } else if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            if (!s_provisioning && esp_wifi_connect() != ESP_OK) {
                schedule_retry();
            }
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            if (s_connected) {
                s_connected = false;
                s_ip_str[0] = '\0';
                if (s_on_ip_change) {
                    s_on_ip_change(false, "");
                }
            }
            if (!s_provisioning) {
                schedule_retry();
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)data;
        snprintf(s_ip_str, sizeof(s_ip_str), IPSTR, IP2STR(&event->ip_info.ip));
        s_connected = true;
        s_retry_delay_s = 1U;
        (void)esp_timer_stop(s_retry_timer);
#if CONFIG_PROBEX_FREE_BLE_AFTER_PROV
        /* Disable Wi-Fi modem-sleep once BLE is released to eliminate
         * 100-300 ms beacon-interval latency spikes on debug round trips. */
        if (!s_provisioning) {
            (void)esp_wifi_set_ps(WIFI_PS_NONE);
        }
#endif
        ESP_LOGI(TAG, "Connected! IP: %s (tcp://%s:%u)", s_ip_str, s_ip_str, CONFIG_PROBEX_TCP_PORT);
        if (s_on_ip_change) {
            s_on_ip_change(true, s_ip_str);
        }
    }
}

static void init_reset_button(void)
{
#if CONFIG_PROBEX_PROV_RESET_GPIO >= 0
    gpio_config_t btn = {
        .pin_bit_mask = 1ULL << CONFIG_PROBEX_PROV_RESET_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    (void)gpio_config(&btn);
#endif
}

void probex_wifi_button_poll(void)
{
#if CONFIG_PROBEX_PROV_RESET_GPIO >= 0
    const bool pressed = gpio_get_level((gpio_num_t)CONFIG_PROBEX_PROV_RESET_GPIO) == 0;
    const int64_t now = esp_timer_get_time();
    if (pressed) {
        if (s_btn_pressed_us == 0) {
            s_btn_pressed_us = now;
        } else if (now - s_btn_pressed_us >= 3000000LL) {
            ESP_LOGW(TAG, "Reset button held for 3s; clearing Wi-Fi credentials");
            probex_wifi_reset_provisioning();
        }
    } else {
        s_btn_pressed_us = 0;
    }
#endif
}

void probex_wifi_prov_init(probex_wifi_ip_cb_t on_ip_change)
{
    s_on_ip_change = on_ip_change;

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    /* Load optional user-configured device alias from NVS. */
    nvs_handle_t nvs;
    if (nvs_open("probex", NVS_READONLY, &nvs) == ESP_OK) {
        size_t len = sizeof(s_alias);
        if (nvs_get_str(nvs, "alias", s_alias, &len) != ESP_OK) {
            s_alias[0] = '\0';
        }
        nvs_close(nvs);
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    const esp_timer_create_args_t timer_cfg = { .callback = retry_timer_cb, .name = "wifi_retry" };
    ESP_ERROR_CHECK(esp_timer_create(&timer_cfg, &s_retry_timer));
    ESP_ERROR_CHECK(esp_event_handler_register(PROBEX_WIFI_RETRY, 0, wifi_event_handler, NULL));

    build_identities();
    init_reset_button();

    esp_netif_t *sta_netif = esp_netif_create_default_wifi_sta();
    if (sta_netif) {
        (void)esp_netif_set_hostname(sta_netif, s_hostname);
    }

    ESP_ERROR_CHECK(esp_event_handler_register(NETWORK_PROV_EVENT, ESP_EVENT_ANY_ID,
                                               &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                               &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                               &wifi_event_handler, NULL));

    wifi_init_config_t wifi_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi_cfg));

    /* Check whether credentials are already stored in NVS. */
    wifi_config_t stored = {0};
    bool provisioned = false;
    if (esp_wifi_get_config(WIFI_IF_STA, &stored) == ESP_OK && stored.sta.ssid[0] != '\0') {
        provisioned = true;
    }

    if (!provisioned) {
        start_ble_provisioning();
    } else {
        ESP_LOGI(TAG, "Using stored Wi-Fi SSID '%s'", (const char *)stored.sta.ssid);
#if CONFIG_PROBEX_FREE_BLE_AFTER_PROV
        /* Release Bluetooth controller/host memory when already provisioned. */
        (void)network_prov_scheme_ble_set_service_uuid;
#endif
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_ERROR_CHECK(esp_wifi_start());
    }
}

const char *probex_wifi_hostname(void)
{
    return s_hostname;
}

const char *probex_wifi_serial(void)
{
    return s_serial;
}

const char *probex_wifi_ip(void)
{
    return s_ip_str;
}

void probex_wifi_get_alias(char *out, size_t out_len)
{
    if (!out || out_len == 0U) {
        return;
    }
    portENTER_CRITICAL(&s_alias_mux);
    snprintf(out, out_len, "%s", s_alias);
    portEXIT_CRITICAL(&s_alias_mux);
}

bool probex_wifi_set_alias(const char *alias)
{
    char clean[sizeof(s_alias)];
    size_t dst = 0U;
    if (alias) {
        const char *p = alias;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            ++p;
        }
        while (*p != '\0' && dst + 1U < sizeof(clean)) {
            const unsigned char c = (unsigned char)*p++;
            if (c < 0x20U || c == 0x7FU || c == '"' || c == '\\') {
                continue;
            }
            clean[dst++] = (char)c;
        }
        while (dst > 0U && clean[dst - 1U] == ' ') {
            --dst;
        }
    }
    clean[dst] = '\0';

    nvs_handle_t nvs;
    esp_err_t err = nvs_open("probex", NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open NVS for alias: %s", esp_err_to_name(err));
        return false;
    }
    if (clean[0] == '\0') {
        err = nvs_erase_key(nvs, "alias");
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
    } else {
        err = nvs_set_str(nvs, "alias", clean);
    }
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    nvs_close(nvs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to save alias: %s", esp_err_to_name(err));
        return false;
    }

    portENTER_CRITICAL(&s_alias_mux);
    memcpy(s_alias, clean, sizeof(s_alias));
    portEXIT_CRITICAL(&s_alias_mux);
    ESP_LOGI(TAG, "Updated device alias: '%s'", clean);
    return true;
}

bool probex_wifi_is_connected(void)
{
    return s_connected;
}

bool probex_wifi_is_provisioning(void)
{
    return s_provisioning;
}

void probex_wifi_reset_provisioning(void)
{
    (void)esp_wifi_restore();
    ESP_LOGW(TAG, "Cleared Wi-Fi credentials; rebooting...");
    vTaskDelay(pdMS_TO_TICKS(150));
    esp_restart();
}

bool probex_wifi_set_credentials(const char *ssid, const char *password)
{
    if (!ssid || ssid[0] == '\0') {
        printf("Usage: wifi-set <ssid> [password]\n");
        return false;
    }
    const size_t ssid_len = strlen(ssid);
    const size_t pass_len = password ? strlen(password) : 0U;
    wifi_config_t cfg = {0};
    if (ssid_len >= sizeof(cfg.sta.ssid) || pass_len >= sizeof(cfg.sta.password)) {
        printf("Error: SSID or password too long\n");
        return false;
    }
    memcpy(cfg.sta.ssid, ssid, ssid_len);
    if (pass_len > 0U) {
        memcpy(cfg.sta.password, password, pass_len);
    }
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    }
    if (err != ESP_OK) {
        printf("Error saving Wi-Fi credentials: %s\n", esp_err_to_name(err));
        return false;
    }
    ESP_LOGI(TAG, "Saved Wi-Fi credentials for SSID '%s'; rebooting...", ssid);
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(150));
    esp_restart();
    return true;
}

void probex_wifi_print_status(void)
{
#if CONFIG_PROBEX_ENABLE_MDNS
    printf("ProbeX %s (hostname=%s, mdns=%s.local)\n", s_serial, s_hostname, s_hostname);
#else
    printf("ProbeX %s (hostname=%s)\n", s_serial, s_hostname);
#endif
    if (s_provisioning) {
        printf("Wi-Fi: provisioning via BLE (name=%s, pop=%s)\n", s_service_name, s_pop);
    } else if (s_connected) {
        printf("Wi-Fi: connected, IP=%s, tcp://%s:%u\n", s_ip_str, s_ip_str, CONFIG_PROBEX_TCP_PORT);
    } else {
        puts("Wi-Fi: disconnected; saved credentials are retained");
    }
}
