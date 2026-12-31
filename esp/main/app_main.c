/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include <stdio.h>
#include <string.h>

#include "board_hal.h"
#include "esp_log.h"
#include "esp_transport.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/tcpip.h"
#include "mdns_service.h"
#include "ota_http.h"
#include "probex_pal.h"
#include "probex_watchdog.h"
#include "sdkconfig.h"
#include "spi0_dma.h"
#include "status_led.h"
#include "tcp_server.h"
#include "tunnel_dispatch.h"
#include "tunnel_spi.h"
#include "wifi_prov.h"

static const char *TAG = "probex_app";
static bool s_tcp_listening;

static void on_wifi_ip_change(bool connected, const char *ip_str)
{
    probex_esp_transport_set_link_up(connected);
    if (connected) {
        if (!s_tcp_listening) {
            LOCK_TCPIP_CORE();
            s_tcp_listening = probex_tcp_listen();
            UNLOCK_TCPIP_CORE();
            if (s_tcp_listening) {
                probex_esp_status_led_set_error(false);
                ESP_LOGI(TAG, "ProbeX TCP server listening on %s:%u", ip_str, CONFIG_PROBEX_TCP_PORT);
            } else {
                probex_esp_status_led_set_error(true);
                ESP_LOGE(TAG, "Failed to bind TCP port %u", CONFIG_PROBEX_TCP_PORT);
                return;
            }
        }
#if CONFIG_PROBEX_ENABLE_MDNS
        char alias[32];
        probex_wifi_get_alias(alias, sizeof(alias));
#if CONFIG_PROBEX_ENABLE_HTTP_OTA
        const uint16_t http_port = CONFIG_PROBEX_OTA_HTTP_PORT;
#else
        const uint16_t http_port = 0U;
#endif
        probex_mdns_start(probex_wifi_hostname(), probex_wifi_serial(), alias,
                          CONFIG_PROBEX_TCP_PORT, http_port);
#endif
#if CONFIG_PROBEX_ENABLE_HTTP_OTA
        if (probex_ota_http_start()) {
            ESP_LOGI(TAG, "HTTP OTA ready at http://%s:%u/", ip_str, CONFIG_PROBEX_OTA_HTTP_PORT);
        }
#endif
        probex_ota_mark_valid();
    }
}

static void probex_engine_task(void *arg)
{
    (void)arg;
    /* Initialize WS2812 RMT on the engine core so shared RMT group IRQs
     * (WS2812 + WCH SDI) stay on the same CPU core on dual-core chips. */
    (void)probex_esp_status_led_init();
    probex_esp_transport_bind_task();
    probex_board_init();
    probex_protocol_engine_init();
    probex_board_mark_boot_success();
    probex_pal_watchdog_start();

    ESP_LOGI(TAG, "ProbeX v0.7.1 engine running (core %d, CPU %lu MHz, RV-JTAG/cJTAG/Arm-SWD/Arm-JTAG/MEM-AP-DMI/WCH-SDI/RVSWD/SPI)",
             xPortGetCoreID(), (unsigned long)(probex_pal_cycles_hz() / 1000000U));

    for (;;) {
        const bool busy = probex_service_transports();
        probex_protocol_engine_poll(NULL);
        probex_spi_poll();
        probex_board_poll(false);
        probex_watchdog_progress();
        if (!busy && !tunnel_spi_deferred()) {
            probex_esp_transport_wait(10U);
        }
    }
}

static void probex_housekeeping_task(void *arg)
{
    (void)arg;
    char line[128];
    size_t pos = 0U;
#if CONFIG_PROBEX_ENABLE_MDNS
    bool last_busy = false;
#endif

    for (;;) {
        probex_wifi_button_poll();
        probex_esp_status_led_poll();
#if CONFIG_PROBEX_ENABLE_MDNS
        const bool busy = probex_tcp_usb_rx_blocked();
        if (busy != last_busy) {
            last_busy = busy;
            probex_mdns_set_busy(busy);
        }
#endif

        int ch = getchar();
        while (ch != EOF) {
            if (ch == '\r' || ch == '\n') {
                if (pos > 0U) {
                    line[pos] = '\0';
                    if (strcmp(line, "wifi-status") == 0) {
                        probex_wifi_print_status();
                    } else if (strcmp(line, "wifi-reset") == 0) {
                        probex_wifi_reset_provisioning();
                    } else if (strncmp(line, "wifi-set ", 9) == 0) {
                        char *ssid = line + 9;
                        while (*ssid == ' ') {
                            ++ssid;
                        }
                        char *sep = strchr(ssid, ' ');
                        const char *pass = "";
                        if (sep) {
                            *sep = '\0';
                            pass = sep + 1;
                        }
                        (void)probex_wifi_set_credentials(ssid, pass);
                    } else if (strcmp(line, "identify") == 0) {
                        probex_esp_status_led_identify(5000U);
                        printf("Identify LED blinking for 5 s\n");
                    } else if (strncmp(line, "alias", 5) == 0 && (line[5] == '\0' || line[5] == ' ')) {
                        if (line[5] == ' ') {
                            if (probex_wifi_set_alias(line + 6)) {
                                char saved[32];
                                probex_wifi_get_alias(saved, sizeof(saved));
#if CONFIG_PROBEX_ENABLE_MDNS
                                probex_mdns_set_alias(saved);
#endif
                                printf("Alias saved: '%s'\n", saved);
                            }
                        } else {
                            char cur[32];
                            probex_wifi_get_alias(cur, sizeof(cur));
                            printf("Alias: '%s'\n", cur);
                        }
                    } else if (strcmp(line, "help") == 0) {
                        printf("Commands: wifi-status, wifi-set <ssid> [password], wifi-reset, alias [name], identify, help\n");
                    }
                    pos = 0U;
                }
            } else if (pos + 1U < sizeof(line)) {
                line[pos++] = (char)ch;
            }
            ch = getchar();
        }
        vTaskDelay(pdMS_TO_TICKS(50U));
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "ProbeX ESP32-S3 firmware booting...");
    probex_esp_transport_init();
    /* The lwIP core must exist before the engine starts polling it. */
    probex_wifi_prov_init(on_wifi_ip_change);

#if CONFIG_PROBEX_ENGINE_CORE >= 0 && !CONFIG_FREERTOS_UNICORE
    BaseType_t created = xTaskCreatePinnedToCore(probex_engine_task, "probex_eng", 12288, NULL, 6, NULL,
                            CONFIG_PROBEX_ENGINE_CORE);
    BaseType_t ctl_created = xTaskCreatePinnedToCore(probex_housekeeping_task, "probex_ctl", 4096, NULL, 2, NULL,
                            CONFIG_PROBEX_ENGINE_CORE);
#else
    BaseType_t created = xTaskCreate(probex_engine_task, "probex_eng", 12288, NULL, 6, NULL);
    BaseType_t ctl_created = xTaskCreate(probex_housekeeping_task, "probex_ctl", 4096, NULL, 2, NULL);
#endif
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(ctl_created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
