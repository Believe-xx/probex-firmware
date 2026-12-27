// SPDX-License-Identifier: BSD-3-Clause
#include "board_hal.h"
#include "debug_transport.h"
#include "engine_ipc.h"
#include "probex_pal.h"
#include "probex_stream.h"
#include "probex_watchdog.h"
#include "tunnel_dispatch.h"
#include "fsl_mailbox.h"

#define ABORT_SCAN 1U
#define CHECK_IRQ  2U
#define CPU1_BOOT_TIMEOUT_MS 100U
#define CPU1_FAULT 0x43505531U
#define MAILBOX_FAULT 0x4d424f58U

pa6_ipc_t pa6_ipc;
static atomic_bool cpu1_ready, irq_ready, usb_ready;
static atomic_uint heartbeat;
static uint32_t cpu1_stack[4096] __attribute__((aligned(8)));
_Static_assert(ATOMIC_BOOL_LOCK_FREE == 2 && ATOMIC_INT_LOCK_FREE == 2,
               "PA6 inter-core flags require lock-free loads and stores");
_Static_assert(MAILBOX_IRQn == 31 && kMAILBOX_CM33_Core1 == 0, "LPC55S69 CPU1 mailbox routing");

_Noreturn void probex_fatal_reset(uint32_t cause, uint32_t pc, uint32_t value)
{
    probex_pal_fatal_reset(cause, pc, value);
}

/* CPU1 is the sole writer. Long debug operations already call this hook. */
void probex_watchdog_progress(void)
{
    (void)probex_pal_cycles_now();
    atomic_store(&heartbeat, atomic_load(&heartbeat) + 1U);
}

/* CPU0 USB IRQ. The shared reset flag is visible before the doorbell. */
void probex_remote_engine_abort(void)
{
    __DMB();
    MAILBOX_SetValueBits(MAILBOX, kMAILBOX_CM33_Core1, ABORT_SCAN);
}

/* Only this interrupt preempts the CPU1 wire loop. Leave session teardown,
 * parser state and buffer returns to the next foreground safe point. */
static void cpu1_mailbox(void)
{
    uint32_t pending = MAILBOX_GetValue(MAILBOX, kMAILBOX_CM33_Core1);
    MAILBOX_ClearValueBits(MAILBOX, kMAILBOX_CM33_Core1, pending);
    __DSB();
    if ((pending & ABORT_SCAN) && probex_usb_protocol_reset_pending())
        debug_transport_emergency_disable();
    if (pending & CHECK_IRQ) atomic_store(&irq_ready, true);
}

static _Noreturn void cpu1_fault(void)
{
    __disable_irq();
    probex_board_debug_pins_emergency_disable();
    probex_pal_fault_write(CPU1_FAULT, 0, __get_IPSR());
    /* Stop the heartbeat. Only CPU0 feeds the common watchdog. */
    for (;;) __WFI();
}

static __attribute__((noinline)) void cpu1_poll(void)
{
    const probex_rt_source_t *source = probex_stream_rt_source();
    probex_rt_poll_t poll = source ? source->poll : NULL;
    if (poll) poll(true);
    probex_protocol_engine_poll(poll);
    probex_watchdog_progress();
}

static _Noreturn void cpu1_entry(void)
{
    /* CPU0 has already copied .data/ramfunc and zeroed the shared .bss. */
    __disable_irq();
    __set_MSPLIM((uintptr_t)cpu1_stack);
    SCB->VTOR = (uintptr_t)pa6_cpu1_vectors;
    __DSB();
    __ISB();
    /* CPU0 bounds this wait too. A stopped or inaccessible CTIMER0
     * would otherwise hang every wire loop after enumeration. */
    const uint32_t tick = probex_pal_cycles32_now();
    while (probex_pal_cycles32_now() == tick) {}
    probex_protocol_engine_init();
    NVIC_ClearPendingIRQ(MAILBOX_IRQn);
    NVIC_EnableIRQ(MAILBOX_IRQn);
    __enable_irq();
    atomic_store(&cpu1_ready, true);
    while (!atomic_load(&usb_ready)) {}
    for (;;) cpu1_poll();
}

const uintptr_t pa6_cpu1_vectors[NUMBER_OF_INT_VECTORS] __attribute__((aligned(512))) = {
    [0] = (uintptr_t)cpu1_stack + sizeof(cpu1_stack),
    [1] = (uintptr_t)cpu1_entry,
    [2 ... 15 + MAILBOX_IRQn] = (uintptr_t)cpu1_fault,
    [16 + MAILBOX_IRQn] = (uintptr_t)cpu1_mailbox,
    [17 + MAILBOX_IRQn ... NUMBER_OF_INT_VECTORS - 1] = (uintptr_t)cpu1_fault,
};

static void start_cpu1(void)
{
    MAILBOX_Init(MAILBOX);
    /* LPC55S69 SDK boot_multicore_slave.c uses the secure SYSCON alias. */
    SYSCON_Type *const sys = (SYSCON_Type *)0x50000000U;
    sys->CPUCFG |= SYSCON_CPUCFG_CPU1ENABLE_MASK;
    sys->CPBOOT = (uintptr_t)pa6_cpu1_vectors;
    __DSB();
    const uint32_t ctrl = sys->CPUCTRL | 0xc0c40000U | SYSCON_CPUCTRL_CPU1CLKEN_MASK;
    sys->CPUCTRL = ctrl | SYSCON_CPUCTRL_CPU1RSTEN_MASK;
    __DSB();
    sys->CPUCTRL = ctrl & ~SYSCON_CPUCTRL_CPU1RSTEN_MASK;
    uint32_t start = probex_pal_cycles32_now();
    while (!atomic_load(&cpu1_ready)) {
        if (probex_pal_cycles32_now() - start >= CPU1_BOOT_TIMEOUT_MS * (SystemCoreClock / 1000U))
            probex_fatal_reset(CPU1_FAULT, 0, sys->CPUCTRL);
    }
    /* A shared SRAM flag alone cannot verify NVIC routing or CPU1's
     * interrupt permissions. Exercise the abort path before USB attach. */
    MAILBOX_SetValueBits(MAILBOX, kMAILBOX_CM33_Core1, CHECK_IRQ);
    __DSB();
    while (!atomic_load(&irq_ready)) {
        if (probex_pal_cycles32_now() - start >= CPU1_BOOT_TIMEOUT_MS * (SystemCoreClock / 1000U))
            probex_fatal_reset(MAILBOX_FAULT, 0, MAILBOX_GetValue(MAILBOX, kMAILBOX_CM33_Core1));
    }
}

/* CPU0 is the only caller of endpoint and queue operations. An RX span is
 * lent once, never republished or reclaimed while the engine may read it. */
static void service_engine(void)
{
    enum pa6_command op = atomic_load_explicit(&pa6_ipc.command, memory_order_acquire);
    switch (op) {
    case CONSUME:
        probex_usb_vendor_rx_consume(pa6_ipc.consumed);
        atomic_store(&pa6_ipc.rx_length, 0);
        break;
    case RESET_DONE:
    case FLUSH:
        probex_usb_vendor_rx_flush();
        atomic_store(&pa6_ipc.rx_length, 0);
        if (op == RESET_DONE) {
            atomic_store(&pa6_ipc.abandoned, false);
            (void)probex_usb_take_protocol_reset_request();
        }
        break;
    case SUBMIT: {
        uint32_t irq = probex_pal_irq_lock();
        pa6_ipc.submitted = !probex_usb_protocol_reset_pending() && !atomic_load(&pa6_ipc.abandoned) &&
                            probex_usb_vendor_submit_slot(pa6_ipc.slot, pa6_ipc.reboot);
        probex_pal_irq_unlock(irq);
        break;
    }
    case ACK_ABANDONED: atomic_store(&pa6_ipc.abandoned, false); break;
    case USB_STATS: probex_usb_get_diagnostics(pa6_ipc.diagnostics); break;
    case UART_STATS: cdc_uart_bridge_get_stats(pa6_ipc.stats); break;
    case UART_RESET: cdc_uart_bridge_reset(); break;
    case SWO_REQUEST: pa6_swo_service(); break;
    case IDLE: break;
    }

    if (!atomic_load(&pa6_ipc.rx_length)) {
        probex_usb_poll(NULL);
        if (!probex_usb_protocol_reset_pending()) {
            size_t n = probex_usb_vendor_rx_peek(&pa6_ipc.rx);
            if (n) atomic_store_explicit(&pa6_ipc.rx_length, n, memory_order_release);
        }
    } else {
        probex_usb_poll_during_transfer();
    }
    if (probex_usb_take_vendor_tx_abandoned()) atomic_store(&pa6_ipc.abandoned, true);
    bool ready = !atomic_load(&pa6_ipc.abandoned) && probex_usb_vendor_tx_ready();
    if (atomic_load(&pa6_ipc.tx_ready) != ready) atomic_store(&pa6_ipc.tx_ready, ready);
    if (op != IDLE) atomic_store_explicit(&pa6_ipc.command, IDLE, memory_order_release);
}

static __attribute__((noinline)) void cpu0_poll(void)
{
    static unsigned last;
    service_engine();
    cdc_uart_bridge_poll(NULL);
    probex_status_led_poll();
    unsigned progress = atomic_load(&heartbeat);
    if (last != progress) {
        last = progress;
        probex_pal_watchdog_kick();
    }
}

int main(void)
{
    uintptr_t reg_base = 0;
    probex_board_init();
    probex_pal_watchdog_start();
    probex_status_led_init();
    cdc_uart_bridge_init();
    start_cpu1();
    probex_pal_usb_hw_init(PROBER_USB_BUS_ID, &reg_base);
    probex_usb_init(PROBER_USB_BUS_ID, reg_base);
    probex_board_mark_boot_success();
    atomic_store(&usb_ready, true);
    for (;;) cpu0_poll();
}
