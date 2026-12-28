/* SPDX-License-Identifier: BSD-3-Clause */
#include "probex_usb_rx_queue.h"
#include <assert.h>
#include <string.h>

_Static_assert(PROBER_USB_RX_QUEUE_BUFFER_COUNT == 32, "two 16-packet frames");
static uint8_t storage[32 * 512];
static probex_usb_rx_queue_t queue;

static void push(size_t size, uint8_t value)
{
    uint8_t *data, index;
    assert(probex_usb_rx_queue_acquire_usb(&queue, &index, &data));
    memset(data, value, size);
    assert(probex_usb_rx_queue_complete_usb(&queue, index, size, NULL));
}

int main(void)
{
    uint8_t *buffers[32], *p, index;
    for (unsigned i = 0; i < 32; ++i)
        buffers[i] = storage + 512*i;
    probex_usb_rx_queue_init(&queue, buffers, 512);
    for (unsigned pass = 0; pass < 100; ++pass) {
        for (unsigned i = 0; i < 16; ++i)
            push(i < 15 ? 512 : 508, i);
        assert(probex_usb_rx_queue_peek(&queue, &p) == 8188);
        for (unsigned i = 0; i < 16; ++i)
            push(i < 15 ? 512 : 508, 16+i);
        assert(!probex_usb_rx_queue_acquire_usb(&queue, &index, &buffers[0]));
        for (unsigned i = 0; i < 8188; ++i)
            assert(p[i] == i/512);
        probex_usb_rx_queue_consume(&queue, 517);
        assert(probex_usb_rx_queue_peek(&queue, &p) == 8188-517 && *p == 1);
        probex_usb_rx_queue_consume(&queue, 8188-517);
        assert(probex_usb_rx_queue_peek(&queue, &p) == 8188 && *p == 16);
        push(512, 32);
        assert(probex_usb_rx_queue_peek(&queue, &p) == 8188);
        probex_usb_rx_queue_consume(&queue, 8188);
        assert(probex_usb_rx_queue_peek(&queue, &p) == 512 && *p == 32);
        probex_usb_rx_queue_consume(&queue, 512);
    }
    push(1, 1);
    push(0, 0);
    push(7, 2);
    assert(probex_usb_rx_queue_peek(&queue, &p) == 1 && *p == 1);
    probex_usb_rx_queue_consume(&queue, 1);
    assert(probex_usb_rx_queue_peek(&queue, &p) == 7 && *p == 2);
    probex_usb_rx_queue_flush(&queue);
    assert(probex_usb_rx_queue_free_count(&queue) == 32);
}
