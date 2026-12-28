// SPDX-License-Identifier: BSD-3-Clause
/* CherryUSB device controller for the LPC55S69 USB1 IP3511 HS block.
 * The HS descriptor format and dedicated SRAM also apply at full speed. */
#include "scan_profile.h"
#if PROBEX_PA6_USB_FAST
#include "probex_pal.h"
#endif
#include "fsl_device_registers.h"
#include "probex_usb.h"
#include "usbd_core.h"
#include <string.h>

#if PROBEX_PA6_EZH_PROFILE
volatile pa6_path_t pa6_path;
static bool first_out = true;
#endif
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

#if PROBEX_PA6_USB_FAST
/* Bank 0 still owns the descriptor. Alternate its backing storage so
 * that the next HS packet can arrive during the previous CPU copy. */
static volatile uint32_t rx_alt[128] __attribute__((section("m_usb_global"), aligned(64)));
static bool alternate, primed;
#if PROBEX_PA6_FAST_GPIO
/* CPU0 owns the single IN descriptor and copies the complete frame. */
static volatile uint32_t gpio_in[2048] __attribute__((section("m_usb_global"), aligned(64)));
#else
static volatile uint32_t tx_bulk[2][1040] __attribute__((section("m_usb_global"), aligned(64)));
static struct {
    uint8_t *frame;
    unsigned copied;
} stage[2];
static unsigned building;

/* One USB SRAM bank per response slot. CPU1 may fill only the BUILD
 * bank. CPU0 alone owns the endpoint and publishes after validation. */
void pa6_init_reply(unsigned bank, uint8_t *frame)
{
    building = bank;
    stage[bank].frame = frame;
    stage[bank].copied = 12;
}

bool pa6_is_reply(const uint8_t *out)
{
    return stage[building].frame && out == stage[building].frame + 10;
}

__attribute__((section(".ramfunc.pa6")))
void pa6_stage_reply(const uint8_t *out, unsigned bytes)
{
    unsigned bank = building;
    unsigned end = (bytes + 10) & ~3U;
    if (end > sizeof(tx_bulk[bank])) return;
    /* Header, count and first two TDO bytes are copied by CPU0. */
    for (unsigned k = stage[bank].copied; k < end; k += 4) {
        uint32_t word;
        __builtin_memcpy(&word, out + (k - 10), 4);
        tx_bulk[bank][k/4] = word;
    }
    stage[bank].copied = end;
}
#endif
#endif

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
#if PROBEX_PA6_USB_FAST
    alternate = primed = false;
#endif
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

/* USB1 and CPU1 share flash. Keep packet copies short during HS bursts.
 * Leave the separately linked UF2 loader unchanged. */
#if PROBEX_PA6_USB_FAST
#define PA6_PACKET_CODE __attribute__((section(".ramfunc.pa6"), noinline))
#else
#define PA6_PACKET_CODE
#endif

#if PROBEX_PA6_USB_FAST
static inline __attribute__((always_inline)) unsigned copy_groups(volatile void *dst,
    const volatile void *source, unsigned bytes)
{
    unsigned k = 0;
    if (bytes >= 32 && !(((uintptr_t)dst | (uintptr_t)source) & 3U)) {
        /* Aligned word beats only, bounded by the actual completion. */
        const volatile void *in = source;
        volatile void *out = dst;
        unsigned groups = bytes / 32;
        __asm volatile(
            "1: ldmia %[in]!, {r4-r11}\n"
            "stmia %[out]!, {r4-r11}\n"
            "subs %[groups], #1\n"
            "bne 1b"
            : [in] "+&r"(in), [out] "+&r"(out), [groups] "+&r"(groups)
            : : "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "memory", "cc");
        k = bytes & ~31U;
    }
    return k;
}
#endif

/* USB SRAM has Device memory attributes. Only access it with aligned words,
 * including the last 1..3 bytes of unaligned protocol buffers. */
static PA6_PACKET_CODE void arm(unsigned i)
{
    struct transfer *t = &ep[i];
#if PROBEX_PA6_EZH_PROFILE
    if (i == 3 && !t->done) {
        PATH_MARK(in_start);
        first_out = true;
    }
#endif
    t->armed = MIN(t->length - t->done, t->mps);
#if PROBEX_PA6_USB_FAST
    volatile uint32_t *PA6_TX_BUFFER = packet[i];
    if (i == 4 && alternate) PA6_TX_BUFFER = rx_alt;
#if PROBEX_PA6_FAST_GPIO
    if (i == 3 && t->mps == PACKET && !t->done && t->length > PACKET && t->length <= sizeof(gpio_in)) {
        PA6_TX_BUFFER = gpio_in;
        t->armed = t->length;
    }
#else
    unsigned skip = 0;
    if (i == 3 && t->mps == PACKET && !t->done && t->length <= sizeof(tx_bulk[0]) &&
        t->length > PACKET) {
        unsigned bank = t->src == stage[1].frame;
        if (t->src == stage[bank].frame) {
            PA6_TX_BUFFER = tx_bulk[bank];
            t->armed = t->length;
            if (t->src[0] == 2 && t->src[1] == 1 && t->src[6] == 2 && !t->src[7] &&
                stage[bank].copied <= t->length)
                skip = stage[bank].copied;
        }
    }
#endif
#else
#define PA6_TX_BUFFER packet[i]
#endif
    if ((i & 1U) && t->armed) {
        const uint8_t *p = t->src + t->done;
        /* Keep the length constant on the full-word path. A variable
         * length can call a byte copy helper for every word in USB IRQ. */
        unsigned n = 0;
#if PROBEX_PA6_EZH_30
        if (skip) {
            for (unsigned k = 0; k < 3; ++k) {
                uint32_t word;
                __builtin_memcpy(&word, p + k*4, 4);
                PA6_TX_BUFFER[k] = word;
            }
            n = skip;
        }
#elif PROBEX_PA6_FAST_GPIO
        n = copy_groups(PA6_TX_BUFFER, p, t->armed);
#endif
#if PROBEX_PA6_USB_FAST
#pragma GCC unroll 4
#endif
        for (; n + 4 <= t->armed; n += 4) {
            uint32_t word;
            __builtin_memcpy(&word, p + n, 4);
            PA6_TX_BUFFER[n / 4] = word;
        }
        if (n < t->armed) {
            uint32_t word = 0;
            memcpy(&word, p + n, t->armed - n);
            PA6_TX_BUFFER[n / 4] = word;
        }
    }
    /* Give even a ZLP its own valid packet address. */
    __DMB();
    list[i][0] = EP_ACTIVE | t->flags | EP_BYTES(t->armed) | offset(PA6_TX_BUFFER);
#undef PA6_TX_BUFFER
    t->flags &= ~EP_TOGGLE_RST;
}

static PA6_PACKET_CODE int start(uint8_t addr, const uint8_t *src, uint8_t *dst, uint32_t length)
{
    unsigned i = index_of(addr);
    if (i >= EP_COUNT || !ep[i].mps || (length && !src && !dst)) return -USB_ERR_INVAL;
    if (ep[i].busy || (list[i][0] & EP_STALL)) return -USB_ERR_BUSY;
    ep[i].src = src;
    ep[i].dst = dst;
    ep[i].length = length;
    ep[i].done = 0;
    ep[i].busy = true;
#if PROBEX_PA6_USB_FAST
    if (i == 4 && primed) {
        ep[i].armed = PACKET;
        primed = false;
        return 0;
    }
#endif
    arm(i);
    return 0;
}

PA6_PACKET_CODE int usbd_ep_start_write(uint8_t busid, uint8_t addr, const uint8_t *data, uint32_t len)
{
    (void)busid;
    return (addr & 0x80U) ? start(addr, data, NULL, len) : -USB_ERR_INVAL;
}

PA6_PACKET_CODE int usbd_ep_start_read(uint8_t busid, uint8_t addr, uint8_t *data, uint32_t len)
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

static PA6_PACKET_CODE void complete(uint8_t busid, unsigned i)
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
#if PROBEX_PA6_USB_FAST
    if (i == 4 && t->mps == PACKET && t->length == PACKET && bytes) {
        const volatile uint32_t *source = alternate ? rx_alt : packet[i];
        uint8_t *dst = t->dst;
        if (pa6_can_prime()) {
            alternate = !alternate;
            __DMB();
            list[i][0] = EP_ACTIVE | EP_BYTES(PACKET) | offset(alternate ? rx_alt : packet[i]);
            primed = true;
        }
        unsigned k = copy_groups(dst, source, bytes);
        for (; k + 4 <= bytes; k += 4) {
            uint32_t word = source[k/4];
            __builtin_memcpy(dst + k, &word, 4);
        }
        if (k < bytes) {
            uint32_t word = source[k/4];
            memcpy(dst + k, &word, bytes - k);
        }
        t->done = bytes;
        t->busy = false;
        usbd_event_ep_out_complete_handler(busid, 2, bytes);
        pa6_extend_rx(dst, bytes);
        return;
    }
#endif
    if (!(i & 1U)) {
#if PROBEX_PA6_USB_FAST
        const volatile uint32_t *PA6_RX_BUFFER = (i == 4 && alternate) ? rx_alt : packet[i];
#else
#define PA6_RX_BUFFER packet[i]
#endif
        unsigned n = 0;
#if PROBEX_PA6_USB_FAST
#pragma GCC unroll 4
#endif
        for (; n + 4 <= bytes; n += 4) {
            uint32_t word = PA6_RX_BUFFER[n / 4];
            __builtin_memcpy(t->dst + t->done + n, &word, 4);
        }
        if (n < bytes) {
            uint32_t word = PA6_RX_BUFFER[n / 4];
            memcpy(t->dst + t->done + n, &word, bytes - n);
        }
    }
#undef PA6_RX_BUFFER
    t->done += bytes;
    /* CherryUSB advances EP0 itself. OUT is packet-oriented so an exact
     * multiple of the negotiated MPS does not wait for another host write. */
#ifdef PA6_LOADER
    /* MSC wants all eight FS packets of a 512-byte sector in one callback. */
    if (i >= 2 && !left && t->done < t->length) {
#else
    if (i >= 2 && (i & 1U) && !left && t->done < t->length) {
#endif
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

PA6_PACKET_CODE void USBD_IRQHandler(uint8_t busid)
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
        if (pending & (1U << i)) {
#if PROBEX_PA6_EZH_PROFILE
            uint32_t now = probex_pal_cycles32_now();
            if (i == 4) {
                if (first_out) pa6_path.out_first = now;
                first_out = false;
                pa6_path.out_last = now;
                ++pa6_path.out_count;
            } else if (i == 3) {
                pa6_path.in_last = now;
                ++pa6_path.in_count;
            }
#endif
            complete(busid, i);
#if PROBEX_PA6_USB_FAST
            pending &= ~(1U << i);
#endif
#if PROBEX_PA6_EZH_PROFILE
            if (i == 4) pa6_path.out_service += probex_pal_cycles32_now() - now;
            if (i == 3) pa6_path.in_service += probex_pal_cycles32_now() - now;
#endif
#if PROBEX_PA6_USB_FAST
            if (!pending) break;
#endif
        }
}

PA6_PACKET_CODE void USB1_IRQHandler(void)
{
    USBD_IRQHandler(PROBER_USB_BUS_ID);
    __DSB();
}
