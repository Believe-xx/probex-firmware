/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
/* Maps upstream ProbeX v0.7.x probex_usb_* and cdc_uart_bridge_* entry points
 * onto the lwIP TCP stream server without patching upstream firmware/src/. */
#include "esp_transport.h"

#include <string.h>

#include "cdc_uart_bridge.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/tcpip.h"
#include "probex_pal.h"
#include "probex_stream.h"
#include "probex_usb.h"
#include "probex_watchdog.h"
#include "tcp_server.h"
#include "tunnel_reset.h"
#include "tunnel_riscv_debug.h"

#if !LWIP_TCPIP_CORE_LOCKING || !LWIP_TCPIP_CORE_LOCKING_INPUT
#error "ProbeX ESP32-S3 port requires lwIP core locking (CONFIG_LWIP_TCPIP_CORE_LOCKING=y)"
#endif

static TaskHandle_t s_engine_task;
static volatile bool s_wifi_link_up;
static volatile bool s_rx_overflow_false;
static uint32_t s_reset_flags;
static bool s_reset_flags_latched;

void probex_esp_transport_init(void)
{
    s_engine_task = NULL;
}

void probex_esp_transport_bind_task(void)
{
    s_engine_task = xTaskGetCurrentTaskHandle();
}

void probex_esp_transport_set_link_up(bool up)
{
    s_wifi_link_up = up;
    probex_transport_wake();
}

void probex_esp_transport_wait(uint32_t timeout_ms)
{
    (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(timeout_ms ? timeout_ms : 1U));
}

IRAM_ATTR void probex_transport_wake(void)
{
    TaskHandle_t task = s_engine_task;
    if (!task) {
        return;
    }
    if (xPortInIsrContext()) {
        BaseType_t woken = pdFALSE;
        vTaskNotifyGiveFromISR(task, &woken);
        portYIELD_FROM_ISR(woken);
    } else {
        xTaskNotifyGive(task);
    }
}

bool probex_service_transports(void)
{
    uint8_t *data = NULL;
    const bool streaming = tunnel_riscv_debug_stream_active() || probex_stream_is_active() ||
                           tunnel_reset_owned();
    LOCK_TCPIP_CORE();
    probex_tcp_progress(s_wifi_link_up);
    const bool busy = streaming || probex_tcp_sending() || (probex_tcp_rx_peek(&data) != 0U) ||
                      probex_tcp_reset_pending();
    UNLOCK_TCPIP_CORE();
    return busy;
}

/* --- probex_usb.h shim backed by tcp_server.c --- */

void probex_usb_poll_during_transfer(void)
{
    probex_watchdog_progress();
    LOCK_TCPIP_CORE();
    probex_tcp_progress(s_wifi_link_up);
    UNLOCK_TCPIP_CORE();
}

PROBER_DEBUG_RAMFUNC
bool probex_usb_protocol_reset_pending(void)
{
    return probex_tcp_reset_pending();
}

probex_usb_reset_guard_t probex_usb_bind_reset_guard(void)
{
    return (probex_usb_reset_guard_t){
        .requested = probex_tcp_reset_guard_ptr(),
        .rx_overflow = &s_rx_overflow_false,
    };
}

bool probex_usb_take_protocol_reset_request(void)
{
    LOCK_TCPIP_CORE();
    const bool reset = probex_tcp_take_reset();
    UNLOCK_TCPIP_CORE();
    return reset;
}

bool probex_usb_take_vendor_tx_abandoned(void)
{
    return false;
}

probex_bootloader_t probex_usb_take_reboot_request(void)
{
    return PROBEX_BOOTLOADER_NONE;
}

void probex_usb_get_diagnostics(probex_usb_diagnostics_t *diagnostics)
{
    if (!diagnostics) {
        return;
    }
    if (!s_reset_flags_latched) {
        s_reset_flags = probex_pal_take_reset_flags();
        s_reset_flags_latched = true;
    }
    memset(diagnostics, 0, sizeof(*diagnostics));
    diagnostics->uptime_ms = (uint32_t)(probex_pal_timer_ticks() / 1000ULL);
    diagnostics->reset_flags = s_reset_flags;
}

size_t probex_usb_vendor_rx_peek(uint8_t **data)
{
    LOCK_TCPIP_CORE();
    const size_t n = probex_tcp_rx_peek(data);
    UNLOCK_TCPIP_CORE();
    return n;
}

void probex_usb_vendor_rx_consume(size_t length)
{
    LOCK_TCPIP_CORE();
    probex_tcp_rx_consume(length);
    UNLOCK_TCPIP_CORE();
}

void probex_usb_vendor_rx_flush(void)
{
    LOCK_TCPIP_CORE();
    probex_tcp_rx_flush();
    UNLOCK_TCPIP_CORE();
}

bool probex_usb_vendor_tx_ready(void)
{
    LOCK_TCPIP_CORE();
    const bool ready = probex_tcp_tx_ready();
    UNLOCK_TCPIP_CORE();
    return ready;
}

bool probex_usb_vendor_submit_slot(probex_vendor_tx_slot_t *slot, probex_bootloader_t reboot_after_tx)
{
    LOCK_TCPIP_CORE();
    const bool ok = probex_tcp_submit_slot(slot, reboot_after_tx);
    UNLOCK_TCPIP_CORE();
    return ok;
}

/* --- cdc_uart_bridge.h stubs (no USB CDC bridge on TCP-only ESP32-S3) --- */

void cdc_uart_bridge_init(void) {}
void cdc_uart_bridge_poll(void (*sample_poll)(bool wait)) { (void)sample_poll; }
bool cdc_uart_bridge_is_open(void) { return false; }
void cdc_uart_bridge_reset(void) {}
void cdc_uart_bridge_get_stats(cdc_uart_bridge_stats_t *stats)
{
    if (stats) {
        memset(stats, 0, sizeof(*stats));
    }
}
