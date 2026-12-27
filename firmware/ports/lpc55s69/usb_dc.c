// SPDX-License-Identifier: BSD-3-Clause
/* CherryUSB device controller for the LPC55S69 USB1 IP3511 HS block.
 * The HS descriptor format and dedicated SRAM also apply at full speed. */
#include "fsl_device_registers.h"
#include "probex_usb.h"
#include "usbd_core.h"
#include <string.h>

enum { EP_COUNT = 2 * CONFIG_USBDEV_EP_NUM, PACKET = 512 };
#define EP_ACTIVE     (1U << 31)
#define EP_DISABLED   (1U << 30)
#define EP_STALL      (1U << 29)
#define EP_TOGGLE_RST (1U << 28)
#define EP_INTERRUPT  (3U << 26)
#define EP_BYTES(n)   ((uint32_t)(n) << 11)
#define DEV_CHANGES (USBHSD_DEVCMDSTAT_DCON_C_MASK | USBHSD_DEVCMDSTAT_DSUS_C_MASK | USBHSD_DEVCMDSTAT_DRES_C_MASK)
#define DEV_W1C (DEV_CHANGES | USBHSD_DEVCMDSTAT_SETUP_MASK)
/* ES_LPC55S6x USB.4 workaround 2. SDK 2.16 omits FORCE_FS from the header. */
#define DEV_FORCE_FS (1U << 21)

_Static_assert(CONFIG_USBDEV_EP_NUM == FSL_FEATURE_USBHSD_EP_NUM, "USB1 endpoint count");
static volatile uint32_t list[EP_COUNT][2] __attribute__((section("m_usb_bdt"), aligned(256)));
static volatile uint32_t setup[2] __attribute__((section("m_usb_global"), aligned(64)));
static volatile uint32_t packet[EP_COUNT][PACKET / 4] __attribute__((section("m_usb_global"), aligned(64)));

struct transfer {
    const uint8_t *src;
    uint8_t *dst;
    uint32_t length, done, flags;
    uint16_t mps, armed;
    bool busy;
};
static struct transfer ep[EP_COUNT];

static unsigned index_of(uint8_t addr) { return 2U * (addr & 0x7fU) + (addr >> 7); }
static uint32_t offset(const volatile void *p) { return ((uintptr_t)p >> 6) & 0x7ffU; }

static void update_command(uint32_t clear, uint32_t set)
{
    USBHSD->DEVCMDSTAT = (USBHSD->DEVCMDSTAT & ~(DEV_W1C | clear)) | set;
}

static void chirp_threshold(bool detecting)
{
    USBPHY->RX = (USBPHY->RX & ~USBPHY_RX_ENVADJ_MASK) | USBPHY_RX_ENVADJ(detecting ? 2U : 0U);
}

static void reset_controller(void)
{
    USBHSD->INTEN = USBHSD_INTSTAT_DEV_INT_MASK;
    USBHSD->EPBUFCFG = 0;
    USBHSD->EPINUSE = 0;
    USBHSD->EPSKIP = 0;
    memset(ep, 0, sizeof(ep));
    for (unsigned i = 0; i < EP_COUNT; ++i)
        list[i][0] = list[i][1] = EP_DISABLED;
    list[0][1] = offset(setup);
    __DMB();
    USBHSD->EPLISTSTART = (uintptr_t)list;
    USBHSD->INTSTAT = USBHSD_EPSKIP_SKIP_MASK;
    update_command(0, USBHSD_DEVCMDSTAT_SETUP_MASK);
}

int usb_dc_init(uint8_t busid)
{
    if (busid != PROBER_USB_BUS_ID) return -USB_ERR_NODEV;
    chirp_threshold(true);
    reset_controller();
    NVIC_ClearPendingIRQ(USB1_IRQn);
    NVIC_SetPriority(USB1_IRQn, 3);
    NVIC_EnableIRQ(USB1_IRQn);
    USBHSD->DEVCMDSTAT = USBHSD_DEVCMDSTAT_DEV_EN_MASK | USBHSD_DEVCMDSTAT_DCON_MASK | DEV_CHANGES;
    return 0;
}

int usb_dc_deinit(uint8_t busid)
{
    (void)busid;
    NVIC_DisableIRQ(USB1_IRQn);
    USBHSD->INTEN = 0;
    USBHSD->DEVCMDSTAT = 0;
    chirp_threshold(false);
    return 0;
}

int usbd_set_address(uint8_t busid, uint8_t addr)
{
    (void)busid;
    update_command(USBHSD_DEVCMDSTAT_DEV_ADDR_MASK, USBHSD_DEVCMDSTAT_DEV_ADDR(addr));
    return 0;
}

uint8_t usbd_get_port_speed(uint8_t busid)
{
    (void)busid;
    return (USBHSD->DEVCMDSTAT & USBHSD_DEVCMDSTAT_Speed_MASK) == USBHSD_DEVCMDSTAT_Speed(2)
               ? USB_SPEED_HIGH : USB_SPEED_FULL;
}

int usbd_set_remote_wakeup(uint8_t busid) { (void)busid; return -USB_ERR_NOTSUPP; }

/* Never reuse a packet buffer while the controller owns it. */
static int stop(unsigned i)
{
    uint32_t bit = 1U << i;
    /* IP3511 may retire the descriptor before processing EPSKIP, or
     * acknowledge the skip before the ACTIVE writeback is visible. Only
     * bank 0 is in use. Never publish a new descriptor with a skip pending. */
    unsigned budget = 10000;
    if (list[i][0] & EP_ACTIVE) USBHSD->EPSKIP |= bit;
    while (list[i][0] & EP_ACTIVE)
        if (!budget--) return -USB_ERR_TIMEOUT;
    if (USBHSD->EPSKIP & bit) {
        USBHSD->EPSKIP &= ~bit;
        while (USBHSD->EPSKIP & bit)
            if (!budget--) return -USB_ERR_TIMEOUT;
    }
    __DMB();
    USBHSD->INTSTAT = bit;
    return 0;
}

static int close_endpoint(unsigned i)
{
    if (stop(i) < 0) return -USB_ERR_TIMEOUT;
    USBHSD->INTEN &= ~(1U << i);
    list[i][0] = list[i][1] = EP_DISABLED;
    ep[i] = (struct transfer){0};
    return 0;
}

int usbd_ep_close(uint8_t busid, uint8_t addr)
{
    (void)busid;
    unsigned i = index_of(addr);
    return i < EP_COUNT && i >= 2 ? close_endpoint(i) : -USB_ERR_INVAL;
}

int usbd_ep_open(uint8_t busid, const struct usb_endpoint_descriptor *desc)
{
    (void)busid;
    unsigned i = index_of(desc->bEndpointAddress);
    unsigned mps = USB_GET_MAXPACKETSIZE(desc->wMaxPacketSize);
    unsigned type = USB_GET_ENDPOINT_TYPE(desc->bmAttributes);
    if (i >= EP_COUNT || !mps || mps > PACKET || type == USB_ENDPOINT_TYPE_ISOCHRONOUS)
        return -USB_ERR_INVAL;
    if (ep[i].busy && stop(i) < 0) return -USB_ERR_TIMEOUT;
    uint32_t flags = type == USB_ENDPOINT_TYPE_INTERRUPT ? EP_INTERRUPT : 0;
    ep[i] = (struct transfer){.mps = mps, .flags = flags | (i >= 2 ? EP_TOGGLE_RST : 0)};
    list[i][0] = flags;
    if (i >= 2) list[i][1] = flags;
    USBHSD->INTEN |= 1U << i;
    return 0;
}

/* USB SRAM has Device memory attributes. Only access it with aligned words,
 * including the last 1..3 bytes of unaligned protocol buffers. */
static void arm(unsigned i)
{
    struct transfer *t = &ep[i];
    t->armed = MIN(t->length - t->done, t->mps);
    if ((i & 1U) && t->armed) {
        const uint8_t *p = t->src + t->done;
        /* Keep the length constant on the full-word path. A variable
         * length can call a byte copy helper for every word in USB IRQ. */
        unsigned n = 0;
        for (; n + 4 <= t->armed; n += 4) {
            uint32_t word;
            __builtin_memcpy(&word, p + n, 4);
            packet[i][n / 4] = word;
        }
        if (n < t->armed) {
            uint32_t word = 0;
            memcpy(&word, p + n, t->armed - n);
            packet[i][n / 4] = word;
        }
    }
    /* Give even a ZLP its own valid packet address. */
    __DMB();
    list[i][0] = EP_ACTIVE | t->flags | EP_BYTES(t->armed) | offset(packet[i]);
    t->flags &= ~EP_TOGGLE_RST;
}

static int start(uint8_t addr, const uint8_t *src, uint8_t *dst, uint32_t length)
{
    unsigned i = index_of(addr);
    if (i >= EP_COUNT || !ep[i].mps || (length && !src && !dst)) return -USB_ERR_INVAL;
    if (ep[i].busy || (list[i][0] & EP_STALL)) return -USB_ERR_BUSY;
    ep[i].src = src;
    ep[i].dst = dst;
    ep[i].length = length;
    ep[i].done = 0;
    ep[i].busy = true;
    arm(i);
    return 0;
}

int usbd_ep_start_write(uint8_t busid, uint8_t addr, const uint8_t *data, uint32_t len)
{
    (void)busid;
    return (addr & 0x80U) ? start(addr, data, NULL, len) : -USB_ERR_INVAL;
}

int usbd_ep_start_read(uint8_t busid, uint8_t addr, uint8_t *data, uint32_t len)
{
    (void)busid;
    return (addr & 0x80U) ? -USB_ERR_INVAL : start(addr, NULL, data, len);
}

int usbd_ep_set_stall(uint8_t busid, uint8_t addr)
{
    (void)busid;
    unsigned i = index_of(addr);
    if (i >= EP_COUNT) return -USB_ERR_INVAL;
    if (i < 2) {
        ep[0].busy = ep[1].busy = false;
        list[0][0] = list[1][0] = EP_STALL;
    } else {
        if (stop(i) < 0) return -USB_ERR_TIMEOUT;
        list[i][0] = EP_STALL;
    }
    return 0;
}

int usbd_ep_clear_stall(uint8_t busid, uint8_t addr)
{
    (void)busid;
    unsigned i = index_of(addr);
    if (i >= EP_COUNT || !ep[i].mps) return -USB_ERR_INVAL;
    if (stop(i) < 0) return -USB_ERR_TIMEOUT;
    list[i][0] = 0;
    ep[i].flags |= EP_TOGGLE_RST;
    if (ep[i].busy) {
        if (addr == PROBER_USB_VENDOR_IN_EP) {
            ep[i].busy = false;
            probex_usb_vendor_in_aborted();
        } else arm(i);
    }
    return 0;
}

int usbd_ep_is_stalled(uint8_t busid, uint8_t addr, uint8_t *stalled)
{
    (void)busid;
    unsigned i = index_of(addr);
    if (i >= EP_COUNT || !stalled) return -USB_ERR_INVAL;
    *stalled = (list[i][0] & EP_STALL) != 0;
    return 0;
}

static void complete(uint8_t busid, unsigned i)
{
    struct transfer *t = &ep[i];
    uint32_t status = list[i][0];
    if (!t->busy || (status & (EP_ACTIVE | EP_STALL))) return;
    __DMB(); /* ACTIVE is the controller's release of packet[i]. */
    unsigned left = (status >> 11) & 0x7fffU;
    if (left > t->armed) {
        usbd_ep_set_stall(busid, (i >> 1) | ((i & 1U) << 7));
        return;
    }
    unsigned bytes = t->armed - left;
    if (!(i & 1U)) {
        unsigned n = 0;
        for (; n + 4 <= bytes; n += 4) {
            uint32_t word = packet[i][n / 4];
            __builtin_memcpy(t->dst + t->done + n, &word, 4);
        }
        if (n < bytes) {
            uint32_t word = packet[i][n / 4];
            memcpy(t->dst + t->done + n, &word, bytes - n);
        }
    }
    t->done += bytes;
    /* CherryUSB advances EP0 itself. OUT is packet-oriented so an exact
     * multiple of the negotiated MPS does not wait for another host write. */
    if (i >= 2 && (i & 1U) && !left && t->done < t->length) {
        arm(i);
        return;
    }
    t->busy = false;
    if (i & 1U) usbd_event_ep_in_complete_handler(busid, 0x80U | (i >> 1), t->done);
    else usbd_event_ep_out_complete_handler(busid, i >> 1, t->done);
}

static bool handle_setup(uint8_t busid)
{
    uint32_t request[2] = {setup[0], setup[1]};
    ep[0].busy = ep[1].busy = false;
    list[0][0] = list[1][0] = 0;
    list[0][1] = offset(setup);
    update_command(0, USBHSD_DEVCMDSTAT_SETUP_MASK);
    if (USBPHY->RX & USBPHY_RX_ENVADJ_MASK) chirp_threshold(false);
    /* CherryUSB's endpoint-feature handler ignores the stall/clear return
     * value. Reject unsupported endpoints and quiesce before it can ACK a
     * failed cancellation. Do not disturb the active transfer on timeout. */
    const uint8_t *s = (const uint8_t *)request;
    if ((s[0] & ~USB_REQUEST_DIR_MASK) == USB_REQUEST_RECIPIENT_ENDPOINT) {
        unsigned i = index_of(s[4]);
        bool halt = s[1] == USB_REQUEST_SET_FEATURE || s[1] == USB_REQUEST_CLEAR_FEATURE;
        if (s[5] || i >= EP_COUNT || !ep[i].mps ||
            (halt && (i < 2 || s[0] != USB_REQUEST_RECIPIENT_ENDPOINT || s[2] || s[3] ||
                      s[6] || s[7] || stop(i) < 0))) {
            usbd_ep_set_stall(busid, 0);
            return false;
        }
    }
    bool drain;
    if (!probex_usb_on_ep0_setup_precheck(busid, (uint8_t *)request, &drain)) return false;
    if (drain) {
        for (unsigned i = 2; i < EP_COUNT; ++i) {
            if (close_endpoint(i) < 0) {
                usbd_ep_set_stall(busid, 0);
                return true;
            }
        }
        probex_usb_on_hw_bus_reset();
    }
    usbd_event_ep0_setup_complete_handler(busid, (uint8_t *)request);
    return drain;
}

void USBD_IRQHandler(uint8_t busid)
{
    uint32_t pending = USBHSD->INTSTAT & USBHSD->INTEN;
    uint32_t status = USBHSD->DEVCMDSTAT;
    USBHSD->INTSTAT = pending;
    if (pending & USBHSD_INTSTAT_DEV_INT_MASK) {
        update_command(0, status & DEV_CHANGES);
        if (status & USBHSD_DEVCMDSTAT_DCON_C_MASK) {
            bool attached = (status & USBHSD_DEVCMDSTAT_VBUS_DEBOUNCED_MASK) != 0;
            chirp_threshold(attached);
            if (!attached) {
                update_command(DEV_FORCE_FS, 0);
                usbd_event_disconnect_handler(busid);
                return;
            }
        }
        if (status & USBHSD_DEVCMDSTAT_DRES_C_MASK) {
            if ((status & USBHSD_DEVCMDSTAT_Speed_MASK) == USBHSD_DEVCMDSTAT_Speed(1))
                update_command(0, DEV_FORCE_FS);
            reset_controller();
            usbd_event_reset_handler(busid);
            probex_usb_on_hw_bus_reset();
            return;
        }
        if (status & USBHSD_DEVCMDSTAT_DSUS_C_MASK) {
            if (status & USBHSD_DEVCMDSTAT_DSUS_MASK) usbd_event_suspend_handler(busid);
            else usbd_event_resume_handler(busid);
        }
    }
    if ((pending & 1U) && (status & USBHSD_DEVCMDSTAT_SETUP_MASK)) {
        if (handle_setup(busid)) return;
        pending &= ~3U;
    }
    for (unsigned i = 0; i < EP_COUNT; ++i)
        if (pending & (1U << i)) complete(busid, i);
}

void USB1_IRQHandler(void)
{
    USBD_IRQHandler(PROBER_USB_BUS_ID);
    __DSB();
}
