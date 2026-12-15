/*
 * AM3517 High-Speed USB OTG subsystem: Mentor MUSB-HDRC core + TI wrapper,
 * as a QEMU USB host controller (one root port, a USBBus that any standard
 * USBDevice can be plugged into: -device usb-storage,bus=usb-bus.0,...).
 * The CPPI 4.1 DMA engine and queue manager are in omap3_usbotg_cppi.c.
 *
 * Ground truth, in order: the real QNX driver of this unit
 * (devu-am3517-mg.so from its boot IFS, "AM3517 USB OTG controller driver
 * (Host Only)", 650-2352, started by sys_manager as
 * `io-usb -c -dam3517-mg ioport=0x5c040400,irq=71`), decompiled; the TRM
 * (SPRUGR0C ch.20: window layout, PDR interrupts, CPPI/XDMA behaviour); and
 * the public Mentor MUSB register layout (the same one as Linux musb_regs.h)
 * for the core's internal registers, which the TRM leaves to Mentor's spec.
 *
 * What the driver does, and therefore what is modelled here:
 * - Window: wrapper at 0x5C040000 (mapped as ioport - 0x400), core at +0x400.
 *   Core per-endpoint CSRs are used through the flat window 0x100+ep*0x10
 *   (TXMAXP, TXCSR/CSR0, RXMAXP, RXCSR, RXCOUNT/COUNT0, TXTYPE, TXINTERVAL,
 *   RXTYPE, RXINTERVAL); the INDEX-banked 0x10-0x1f window aliases the same
 *   registers; FIFOs at 0x20+ep*4; DEVCTL 0x60; FIFO sizing 0x62-0x67
 *   (INDEX-banked); multipoint addressing 0x80+ep*8 (TX/RX FUNCADDR, HUBADDR,
 *   HUBPORT), which is how this model finds the target USBDevice.
 * - Interrupts go through the TI PDR wrapper only: EP_INTR (0x20 src, 0x24
 *   set, 0x28 clr, 0x2c mask, 0x30 mask set, 0x34 mask clr, 0x38 masked; TX
 *   endpoints in bits 0-15, RX in 16-31) and CORE_INTR (0x40-0x58, INTRUSB in
 *   bits 16-23, DRVVBUS change in bit 24), EOI 0x60. The core's own
 *   INTRTX/INTRRX/INTRUSB read as 0 (the PDR block consumes them, TRM
 *   20.1.3.2.11); the core enables INTRTXE/INTRRXE/INTRUSBE gate what latches.
 *   IRQ 71 is the level OR of both masked sources and the CPPI completion
 *   queues 63-66 (INTD status 3, TRM 20.1.14.37).
 * - Root port: the driver sets POWER = HSENAB|SOFTCONN and DEVCTL.SESSION;
 *   a CONNECT interrupt (INTRUSB bit 4) is what marks the port connected for
 *   it (mentor_interrupt_handler sets its "connected" flag only from that).
 *   Port reset = POWER.RESET pulse (25 ms); speed is then read as DEVCTL
 *   bit 5 (LSDEV) -> low, else POWER.HSMODE -> high, else full
 *   (mentor_get_root_device_speed; an older note calling DEVCTL bit 5
 *   "HostMode" was wrong: it is LSDEV).
 * - EP0 is always PIO (CSR0 SETUPPKT|TXPKTRDY, REQPKT, STATUSPKT).
 * - Other endpoints: PIO for short transfers, CPPI DMA for transfers larger
 *   than maxpacket (or > 64 B) with an aligned buffer. TX DMA: TXCSR gets
 *   DMAENAB with DMAMODE clear, so the TX endpoint interrupt still fires per
 *   packet and drives the next chunk. RX DMA: RXCSR gets DMAENAB|AUTOREQ with
 *   DMAMODE clear, which per TRM 20.1.4.2.1 suppresses the RX packet-ready
 *   interrupt (errors still interrupt); completion is reported only through
 *   CPPI queue 65. This also settles the old "would the RX interrupt
 *   double-count?" question: the driver's RX endpoint callback and its queue-65
 *   callback are the same function, so exactly one of them may fire.
 * - The CSR status bits the driver writes back as 1 (TXCSR 0xa6, RXCSR 0x4d)
 *   are write-zero-to-clear, as in the Mentor core.
 *
 * Transactions: a TXPKTRDY/REQPKT write builds a USBPacket for the device at
 * the endpoint's FUNCADDR / endpoint number (TXTYPE/RXTYPE low nibble) and
 * hands it to usb_handle_packet(); NAK is retried on a timer (bulk/control
 * every 1 ms, interrupt endpoints at their polling interval); ASYNC packets
 * finish in the port's complete callback. A TX FIFO holding several max-size
 * packets (TXMAXP multiplier, Mentor bulk split) goes out as one USBPacket;
 * an IN request asks for maxpacket * (RXMAXP multiplier + 1). Data toggles
 * are not needed by QEMU devices; the TXCSR/RXCSR toggle bits are kept and
 * flipped per packet only so the driver's save/restore sees sane values.
 *
 * Not modelled: suspend/resume (POWER.SUSPENDM reads 0), remote wakeup,
 * OTG role switching / SRP / HNP (this driver is host-only), test modes,
 * isochronous timing (isochronous packets are passed straight through),
 * NAK-limit timeouts (bulk NAK limit is 0 = unlimited in this driver).
 *
 * Tracing: CCR_USB_TRACE=1 in QEMU's environment logs every transaction
 * to stderr (ccrvm: logs/boot_console.log). Lifecycle lines (connect, reset,
 * disconnect) are always logged.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/core/sysbus.h"
#include "hw/arm/omap.h"
#include "hw/core/irq.h"
#include "hw/usb/usb.h"
#include "omap3_usbotg.h"

OBJECT_DECLARE_SIMPLE_TYPE(Omap3UsbOtgState, OMAP3_USBOTG)

/* TI wrapper registers (offsets in the 32 KB window) */
#define W_CTRL          0x04
#define W_AUTOREQ       0x14
#define W_TEARDOWN      0x1c
#define W_EP_SRC        0x20
#define W_EP_SRC_SET    0x24
#define W_EP_SRC_CLR    0x28
#define W_EP_MASK       0x2c
#define W_EP_MASK_SET   0x30
#define W_EP_MASK_CLR   0x34
#define W_EP_MASKED     0x38
#define W_CORE_SRC      0x40
#define W_CORE_SRC_SET  0x44
#define W_CORE_SRC_CLR  0x48
#define W_CORE_MASK     0x4c
#define W_CORE_MASK_SET 0x50
#define W_CORE_MASK_CLR 0x54
#define W_CORE_MASKED   0x58
#define W_EOI           0x60
#define W_TXMODE        0x70
#define W_RXMODE        0x74

/* Mentor core common registers (offsets in the core) */
#define M_FADDR         0x00
#define M_POWER         0x01
#define M_INTRTX        0x02
#define M_INTRRX        0x04
#define M_INTRTXE       0x06
#define M_INTRRXE       0x08
#define M_INTRUSB       0x0a
#define M_INTRUSBE      0x0b
#define M_FRAME         0x0c
#define M_INDEX         0x0e
#define M_TESTMODE      0x0f
#define M_DEVCTL        0x60
#define M_TXFIFOSZ      0x62
#define M_RXFIFOSZ      0x63
#define M_TXFIFOADD     0x64
#define M_RXFIFOADD     0x66
#define M_HWVERS        0x6c
#define M_EPINFO        0x78
#define M_RAMINFO       0x79

#define POWER_SUSPENDM  0x02
#define POWER_RESET     0x08
#define POWER_HSMODE    0x10
#define POWER_HSENAB    0x20

#define DEVCTL_SESSION  0x01
#define DEVCTL_HM       0x04
#define DEVCTL_VBUS     0x18
#define DEVCTL_LSDEV    0x20
#define DEVCTL_FSDEV    0x40

#define INTRUSB_CONNECT    0x10
#define INTRUSB_DISCONNECT 0x20
#define CORE_DRVVBUS_BIT   (1u << 24)

/* Delay between a session starting (or a device appearing during one) and
 * the CONNECT interrupt: debounce on real hardware. */
#define CONNECT_DELAY_NS   (10 * SCALE_MS)

static bool usb_trace;
#define TRACE(fmt, ...) do { \
        if (usb_trace) { \
            fprintf(stderr, "usbotg: " fmt "\n", ## __VA_ARGS__); \
        } \
    } while (0)

static void usbotg_tx_start(Omap3UsbOtgState *s, int n);
static void usbotg_rx_start(Omap3UsbOtgState *s, int n);

/* ---- interrupts ------------------------------------------------------- */

void omap3_usbotg_update_irq(Omap3UsbOtgState *s)
{
    bool level = (s->ep_src & s->ep_mask) || (s->core_src & s->core_mask) ||
                 omap3_usbotg_cppi_irq_pending(s);

    qemu_set_irq(s->irq, level);
}

static void usbotg_tx_int(Omap3UsbOtgState *s, int n)
{
    if (s->intrtxe & (1u << n)) {
        s->ep_src |= 1u << n;
        omap3_usbotg_update_irq(s);
    }
}

static void usbotg_rx_int(Omap3UsbOtgState *s, int n)
{
    if (n && (s->intrrxe & (1u << n))) {
        s->ep_src |= 1u << (n + 16);
        omap3_usbotg_update_irq(s);
    }
}

static void usbotg_usb_int(Omap3UsbOtgState *s, uint8_t bits)
{
    /* INTRUSB latches whatever INTRUSBE says (Mentor core); an event that
     * happens before the driver enables it (CONNECT after SESSION is set in
     * controller_init, INTRUSBE only in init2) is delivered on enable. */
    if (bits & INTRUSB_CONNECT) {
        s->usb_latched &= ~INTRUSB_DISCONNECT;
    }
    if (bits & INTRUSB_DISCONNECT) {
        s->usb_latched &= ~INTRUSB_CONNECT;
    }
    s->usb_latched |= bits & ~s->intrusbe;
    bits &= s->intrusbe;
    if (bits) {
        s->core_src |= (uint32_t)bits << 16;
        omap3_usbotg_update_irq(s);
    }
}

/* ---- transactions ----------------------------------------------------- */

static uint8_t xfer_type_byte(Omap3UsbOtgState *s, UsbOtgXfer *x)
{
    UsbOtgEp *e = &s->ep[x->epnum];

    /* EP0 has one TYPE0 register, at the TXTYPE offset */
    return (x->is_tx || x->epnum == 0) ? e->txtype : e->rxtype;
}

static USBDevice *xfer_device(Omap3UsbOtgState *s, UsbOtgXfer *x)
{
    UsbOtgEp *e = &s->ep[x->epnum];
    /* EP0 uses TXFUNCADDR for both directions (the driver only sets that) */
    uint8_t addr = ((x->is_tx || x->epnum == 0) ? e->mp[0] : e->mp[4]) & 0x7f;

    return usb_find_device(&s->port, addr);
}

static int xfer_dev_ep(Omap3UsbOtgState *s, UsbOtgXfer *x)
{
    return x->epnum ? (xfer_type_byte(s, x) & 0x0f) : 0;
}

static int64_t xfer_retry_ns(Omap3UsbOtgState *s, UsbOtgXfer *x)
{
    UsbOtgEp *e = &s->ep[x->epnum];
    uint8_t type = xfer_type_byte(s, x);
    int ival = x->is_tx ? e->txinterval : e->rxinterval;
    int speed = (type >> 6) & 3;

    if (x->epnum == 0 || ((type >> 4) & 3) != 3) {
        return SCALE_MS;               /* control/bulk NAK: retry each ms */
    }
    if (speed == 0) {
        speed = (s->power & POWER_HSMODE) ? 1 : 2;
    }
    if (speed == 1) {                  /* high speed: 2^(n-1) microframes */
        ival = MAX(1, MIN(ival, 16));
        return 125 * SCALE_US << (ival - 1);
    }
    return MAX(1, ival) * SCALE_MS;    /* full/low speed: n frames */
}

static void xfer_cancel(UsbOtgXfer *x)
{
    timer_del(x->retry);
    if (usb_packet_is_inflight(&x->packet)) {
        usb_cancel_packet(&x->packet);
    }
}

static void usbotg_cancel_all(Omap3UsbOtgState *s, USBDevice *dev)
{
    for (int n = 0; n < USBOTG_NUM_EP; n++) {
        UsbOtgXfer *xs[2] = { &s->ep[n].tx, &s->ep[n].rx };
        for (int i = 0; i < 2; i++) {
            UsbOtgXfer *x = xs[i];
            if (!dev || (usb_packet_is_inflight(&x->packet) &&
                         x->packet.ep && x->packet.ep->dev == dev)) {
                xfer_cancel(x);
            }
        }
    }
}

/* Flip the stored data toggle once per USB packet moved. */
static uint16_t toggle_advance(uint16_t csr, uint16_t bit, uint32_t len,
                               uint32_t maxp)
{
    uint32_t pkts = maxp ? (len + maxp - 1) / maxp : 1;

    pkts = MAX(pkts, 1);               /* a zero-length packet is one too */
    return (pkts & 1) ? (csr ^ bit) : csr;
}

static void usbotg_tx_done(Omap3UsbOtgState *s, UsbOtgXfer *x)
{
    int n = x->epnum;
    UsbOtgEp *e = &s->ep[n];
    int st = x->packet.status;

    TRACE("ep%d %s done: status %d, %d bytes", n,
          (n == 0 && (e->txcsr & CSR0_SETUPPKT)) ? "SETUP" : "OUT",
          st, x->packet.actual_length);
    if (st == USB_RET_NAK) {
        timer_mod(x->retry, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  xfer_retry_ns(s, x));
        return;
    }
    if (n == 0) {
        uint16_t c = e->txcsr & ~(CSR0_TXPKTRDY | CSR0_SETUPPKT |
                                   CSR0_STATUSPKT);
        if (st == USB_RET_STALL) {
            c |= CSR0_RXSTALL;
        } else if (st != USB_RET_SUCCESS) {
            c |= CSR0_ERROR;
        }
        e->txcsr = c;
        x->len = 0;
        usbotg_tx_int(s, 0);
        return;
    }

    uint16_t c = e->txcsr & ~(TXCSR_TXPKTRDY | TXCSR_FIFONOTEMPTY);
    if (st == USB_RET_SUCCESS) {
        c = toggle_advance(c, TXCSR_DATATOG, x->len, e->txmaxp & 0x7ff);
    } else if (st == USB_RET_STALL) {
        c |= TXCSR_RXSTALL;
    } else {
        c |= TXCSR_ERROR;
    }
    x->len = 0;
    e->txcsr = c;
    /* With DMAReqEnab and DMAReqMode set, only errors interrupt. */
    if (st != USB_RET_SUCCESS ||
        !((c & TXCSR_DMAENAB) && (c & TXCSR_DMAMODE))) {
        usbotg_tx_int(s, n);
    }
    if (st == USB_RET_SUCCESS && (c & TXCSR_DMAENAB)) {
        omap3_usbotg_cppi_tx_kick(s, n);
    }
}

static void usbotg_rx_done(Omap3UsbOtgState *s, UsbOtgXfer *x)
{
    int n = x->epnum;
    UsbOtgEp *e = &s->ep[n];
    int st = x->packet.status;
    uint32_t got = st == USB_RET_SUCCESS ? x->packet.actual_length : 0;

    TRACE("ep%d IN done: status %d, %u bytes", n, st, got);
    if (st == USB_RET_NAK) {
        timer_mod(x->retry, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  xfer_retry_ns(s, x));
        return;
    }
    if (n == 0) {
        uint16_t c = e->txcsr & ~(CSR0_REQPKT | CSR0_STATUSPKT);
        if (st == USB_RET_SUCCESS) {
            x->len = got;
            x->pos = 0;
            e->rxcount = got;
            c |= CSR0_RXPKTRDY;
        } else if (st == USB_RET_STALL) {
            c |= CSR0_RXSTALL;
        } else {
            c |= CSR0_ERROR;
        }
        e->txcsr = c;
        usbotg_tx_int(s, 0);           /* EP0 reports on the TX line */
        return;
    }

    uint16_t c = e->rxcsr & ~RXCSR_REQPKT;
    if (st == USB_RET_SUCCESS) {
        x->len = got;
        x->pos = 0;
        e->rxcount = got;
        c = toggle_advance(c, RXCSR_DATATOG, got, e->rxmaxp & 0x7ff);
        c |= RXCSR_RXPKTRDY;
        if ((c & RXCSR_DMAENAB) && !(c & RXCSR_DMAMODE)) {
            /* DMA request: the XDMA/CPPI drains the FIFO, no interrupt */
            e->rxcsr = c;
            x->dma_pending = true;
            omap3_usbotg_cppi_rx_kick(s, n);
            return;
        }
    } else if (st == USB_RET_STALL) {
        c |= RXCSR_RXSTALL;
    } else {
        c |= RXCSR_ERROR;
    }
    e->rxcsr = c;
    usbotg_rx_int(s, n);
}

static void usbotg_tx_start(Omap3UsbOtgState *s, int n)
{
    UsbOtgEp *e = &s->ep[n];
    UsbOtgXfer *x = &e->tx;
    USBDevice *dev;
    USBEndpoint *uep;
    int pid = USB_TOKEN_OUT;

    if (usb_packet_is_inflight(&x->packet)) {
        return;
    }
    timer_del(x->retry);
    if (n == 0 && (e->txcsr & CSR0_SETUPPKT)) {
        pid = USB_TOKEN_SETUP;
    } else if (n && (e->txcsr & TXCSR_SETUPPKT)) {
        if (((e->txtype >> 4) & 3) == 0) {
            pid = USB_TOKEN_SETUP;     /* control transfer on a non-zero ep */
        } else {
            qemu_log_mask(LOG_GUEST_ERROR, "omap3-usbotg: ep%d TXCSR.SETUPPKT "
                          "on a non-control endpoint, sending OUT\n", n);
        }
    }
    dev = xfer_device(s, x);
    if (!dev) {
        TRACE("ep%d TX: no device at address %d", n, e->mp[0] & 0x7f);
        x->packet.status = USB_RET_NODEV;
        usbotg_tx_done(s, x);
        return;
    }
    uep = usb_ep_get(dev, pid == USB_TOKEN_SETUP ? USB_TOKEN_OUT : pid,
                     xfer_dev_ep(s, x));
    if (pid == USB_TOKEN_SETUP && x->len >= 8) {
        TRACE("ep%d SETUP dev %d: %02x %02x %02x%02x %02x%02x %02x%02x", n,
              dev->addr, x->fifo[0], x->fifo[1], x->fifo[3], x->fifo[2],
              x->fifo[5], x->fifo[4], x->fifo[7], x->fifo[6]);
    } else {
        TRACE("ep%d OUT dev %d ep %d: %u bytes", n, dev->addr, uep->nr,
              x->len);
    }
    usb_packet_setup(&x->packet, pid, uep, 0, ++s->packet_id, false, false);
    usb_packet_addbuf(&x->packet, x->fifo, x->len);
    usb_handle_packet(dev, &x->packet);
    if (x->packet.status == USB_RET_ASYNC) {
        usb_device_flush_ep_queue(dev, uep);
        return;
    }
    usbotg_tx_done(s, x);
}

static void usbotg_rx_start(Omap3UsbOtgState *s, int n)
{
    UsbOtgEp *e = &s->ep[n];
    UsbOtgXfer *x = &e->rx;
    USBDevice *dev;
    USBEndpoint *uep;
    uint32_t size;

    if (usb_packet_is_inflight(&x->packet)) {
        return;
    }
    timer_del(x->retry);
    dev = xfer_device(s, x);
    if (!dev) {
        TRACE("ep%d IN: no device", n);
        x->packet.status = USB_RET_NODEV;
        usbotg_rx_done(s, x);
        return;
    }
    uep = usb_ep_get(dev, USB_TOKEN_IN, xfer_dev_ep(s, x));
    if (n == 0) {
        size = uep->max_packet_size ? uep->max_packet_size : 64;
    } else {
        size = (e->rxmaxp & 0x7ff) * (((e->rxmaxp >> 11) & 0x1f) + 1);
        if (!size) {
            size = uep->max_packet_size;
        }
    }
    size = MIN(size, USBOTG_FIFO_MAX);
    TRACE("ep%d IN dev %d ep %d: up to %u bytes", n, dev->addr, uep->nr,
          size);
    x->len = 0;
    x->pos = 0;
    usb_packet_setup(&x->packet, USB_TOKEN_IN, uep, 0, ++s->packet_id,
                     false, false);
    usb_packet_addbuf(&x->packet, x->fifo, size);
    usb_handle_packet(dev, &x->packet);
    if (x->packet.status == USB_RET_ASYNC) {
        usb_device_flush_ep_queue(dev, uep);
        return;
    }
    usbotg_rx_done(s, x);
}

static void usbotg_retry_cb(void *opaque)
{
    UsbOtgXfer *x = opaque;
    Omap3UsbOtgState *s = x->s;
    UsbOtgEp *e = &s->ep[x->epnum];

    if (x->is_tx) {
        if (e->txcsr & (x->epnum ? TXCSR_TXPKTRDY : CSR0_TXPKTRDY)) {
            usbotg_tx_start(s, x->epnum);
        }
    } else if (x->epnum == 0 ? (e->txcsr & CSR0_REQPKT)
                             : (e->rxcsr & RXCSR_REQPKT)) {
        usbotg_rx_start(s, x->epnum);
    }
}

/* ---- services for the CPPI engine ------------------------------------- */

bool omap3_usbotg_tx_dma_ready(Omap3UsbOtgState *s, int n)
{
    UsbOtgEp *e = &s->ep[n];

    return n > 0 && (e->txcsr & TXCSR_DMAENAB) &&
           !(e->txcsr & TXCSR_TXPKTRDY) &&
           !usb_packet_is_inflight(&e->tx.packet);
}

/* The XDMA filled ep[n].tx.fifo/len: trigger the endpoint (TRM 20.1.3.2.10:
 * "the XFER DMA writes the trigger bit in the core endpoint register"). */
void omap3_usbotg_tx_dma_load(Omap3UsbOtgState *s, int n)
{
    s->ep[n].txcsr |= TXCSR_TXPKTRDY | TXCSR_FIFONOTEMPTY;
    usbotg_tx_start(s, n);
}

/* The XDMA moved the RX packet out of the FIFO. */
void omap3_usbotg_rx_dma_done(Omap3UsbOtgState *s, int n)
{
    UsbOtgEp *e = &s->ep[n];

    e->rx.len = 0;
    e->rx.pos = 0;
    e->rx.dma_pending = false;
    e->rxcount = 0;
    e->rxcsr &= ~(RXCSR_RXPKTRDY | RXCSR_FIFOFULL);
    if (e->rxcsr & RXCSR_REQPKT) {
        usbotg_rx_start(s, n);         /* request deferred while FIFO busy */
    }
}

/* ---- port / session --------------------------------------------------- */

static const char *speed_name(int speed)
{
    switch (speed) {
    case USB_SPEED_LOW:  return "low";
    case USB_SPEED_FULL: return "full";
    case USB_SPEED_HIGH: return "high";
    default:             return "?";
    }
}

static void usbotg_connect_cb(void *opaque)
{
    Omap3UsbOtgState *s = opaque;

    if (s->session && s->port.dev && s->port.dev->attached && !s->connected) {
        s->connected = true;
        fprintf(stderr, "omap3-usbotg: device connected (%s, %s-speed)\n",
                s->port.dev->product_desc,
                speed_name(s->port.dev->speed));
        usbotg_usb_int(s, INTRUSB_CONNECT);
    }
}

static void usbotg_port_attach(USBPort *port)
{
    Omap3UsbOtgState *s = port->opaque;

    if (s->session) {
        timer_mod(s->connect_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + CONNECT_DELAY_NS);
    }
}

static void usbotg_port_detach(USBPort *port)
{
    Omap3UsbOtgState *s = port->opaque;

    usbotg_cancel_all(s, NULL);
    timer_del(s->connect_timer);
    s->power &= ~POWER_HSMODE;
    if (s->connected) {
        s->connected = false;
        fprintf(stderr, "omap3-usbotg: device disconnected\n");
        usbotg_usb_int(s, INTRUSB_DISCONNECT);
    }
}

static void usbotg_child_detach(USBPort *port, USBDevice *child)
{
    usbotg_cancel_all(port->opaque, child);
}

static void usbotg_wakeup(USBPort *port)
{
    qemu_log_mask(LOG_UNIMP, "omap3-usbotg: remote wakeup not modelled\n");
}

static void usbotg_complete(USBPort *port, USBPacket *p)
{
    UsbOtgXfer *x = container_of(p, UsbOtgXfer, packet);

    if (x->is_tx) {
        usbotg_tx_done(x->s, x);
    } else {
        usbotg_rx_done(x->s, x);
    }
}

static USBPortOps usbotg_port_ops = {
    .attach = usbotg_port_attach,
    .detach = usbotg_port_detach,
    .child_detach = usbotg_child_detach,
    .wakeup = usbotg_wakeup,
    .complete = usbotg_complete,
};

static USBBusOps usbotg_bus_ops = {
};

static void usbotg_power_write(Omap3UsbOtgState *s, uint8_t v)
{
    uint8_t old = s->power;

    /* SUSPENDM reads 0: suspend is not modelled (the driver's resume path
     * waits for it to clear). HSMODE is read-only. */
    s->power = (v & ~(POWER_SUSPENDM | POWER_HSMODE)) | (old & POWER_HSMODE);
    if ((v & POWER_RESET) && !(old & POWER_RESET)) {
        usbotg_cancel_all(s, NULL);
        s->power &= ~POWER_HSMODE;
        if (s->port.dev) {
            usb_device_reset(s->port.dev);
        }
        TRACE("bus reset asserted");
    } else if (!(v & POWER_RESET) && (old & POWER_RESET)) {
        if (s->port.dev && s->port.dev->attached &&
            s->port.dev->speed == USB_SPEED_HIGH && (v & POWER_HSENAB)) {
            s->power |= POWER_HSMODE;   /* HS chirp handshake succeeded */
        }
        fprintf(stderr, "omap3-usbotg: bus reset done (%s)\n",
                !s->port.dev ? "no device" :
                (s->power & POWER_HSMODE) ? "high-speed" :
                speed_name(s->port.dev->speed));
    }
}

static uint8_t usbotg_devctl_read(Omap3UsbOtgState *s)
{
    uint8_t v = 0;

    if (s->session) {
        /* A-device (ID grounded, host-only port) with VBUS above valid */
        v |= DEVCTL_SESSION | DEVCTL_HM | DEVCTL_VBUS;
        if (s->port.dev && s->port.dev->attached) {
            v |= s->port.dev->speed == USB_SPEED_LOW ? DEVCTL_LSDEV
                                                     : DEVCTL_FSDEV;
        }
    }
    return v;
}

static void usbotg_devctl_write(Omap3UsbOtgState *s, uint8_t v)
{
    bool sess = v & DEVCTL_SESSION;

    if (sess && !s->session) {
        s->session = true;
        s->core_src |= CORE_DRVVBUS_BIT;     /* DRVVBUS went high */
        timer_mod(s->connect_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + CONNECT_DELAY_NS);
        omap3_usbotg_update_irq(s);
    } else if (!sess && s->session) {
        s->session = false;
        s->core_src |= CORE_DRVVBUS_BIT;
        timer_del(s->connect_timer);
        if (s->connected) {
            s->connected = false;
            usbotg_usb_int(s, INTRUSB_DISCONNECT);
        }
        omap3_usbotg_update_irq(s);
    }
}

/* ---- endpoint CSRs ---------------------------------------------------- */

static void usbotg_csr0_write(Omap3UsbOtgState *s, uint16_t v, uint16_t m)
{
    UsbOtgEp *e = &s->ep[0];
    uint16_t old = e->txcsr, c = old;
    const uint16_t rw = CSR0_SETUPPKT | CSR0_STATUSPKT | 0x0800 /* DISPING */;
    const uint16_t wzc = CSR0_RXPKTRDY | CSR0_RXSTALL | CSR0_ERROR |
                         CSR0_NAKTIMEOUT;

    c = (c & ~(rw & m)) | (v & rw & m);
    c &= ~(wzc & m & ~v);
    if (m & v & CSR0_DATATOG_WE) {
        c = (c & ~CSR0_DATATOG) | (v & CSR0_DATATOG);
    }
    if (m & v & CSR0_FLUSHFIFO) {
        xfer_cancel(&e->tx);
        e->tx.len = 0;
        e->rx.len = e->rx.pos = 0;
        c &= ~(CSR0_TXPKTRDY | CSR0_RXPKTRDY);
    }
    if ((m & CSR0_REQPKT) && !(v & CSR0_REQPKT) && (old & CSR0_REQPKT)) {
        xfer_cancel(&e->rx);
        c &= ~CSR0_REQPKT;
    }
    e->txcsr = c;
    if ((m & v & CSR0_TXPKTRDY) && !(old & CSR0_TXPKTRDY)) {
        e->txcsr |= CSR0_TXPKTRDY;
        usbotg_tx_start(s, 0);
    } else if ((m & v & CSR0_REQPKT) && !(old & CSR0_REQPKT)) {
        /* The driver writes back RXPKTRDY=1 with REQPKT while continuing a
         * multi-packet IN data stage; the new packet replaces the FIFO. */
        e->txcsr |= CSR0_REQPKT;
        usbotg_rx_start(s, 0);
    }
}

static void usbotg_txcsr_write(Omap3UsbOtgState *s, int n, uint16_t v,
                               uint16_t m)
{
    UsbOtgEp *e = &s->ep[n];
    uint16_t old = e->txcsr, c = old;
    const uint16_t rw = TXCSR_SETUPPKT | TXCSR_DMAMODE | 0x0800 /* FRCTOG */ |
                        TXCSR_DMAENAB | TXCSR_MODE | 0x4000 /* ISO */ |
                        0x8000 /* AUTOSET */;
    const uint16_t wzc = TXCSR_FIFONOTEMPTY | TXCSR_ERROR | TXCSR_RXSTALL |
                         TXCSR_NAKTIMEOUT;

    c = (c & ~(rw & m)) | (v & rw & m);
    c &= ~(wzc & m & ~v);
    if (m & v & TXCSR_DATATOG_WE) {
        c = (c & ~TXCSR_DATATOG) | (v & TXCSR_DATATOG);
    }
    if (m & v & TXCSR_CLRDATATOG) {
        c &= ~TXCSR_DATATOG;
    }
    if (m & v & TXCSR_FLUSHFIFO) {
        xfer_cancel(&e->tx);
        e->tx.len = 0;
        c &= ~(TXCSR_TXPKTRDY | TXCSR_FIFONOTEMPTY);
    }
    e->txcsr = c;
    if ((m & v & TXCSR_TXPKTRDY) && !(c & TXCSR_TXPKTRDY)) {
        e->txcsr |= TXCSR_TXPKTRDY;
        usbotg_tx_start(s, n);
    } else if ((c & TXCSR_DMAENAB) && !(old & TXCSR_DMAENAB)) {
        omap3_usbotg_cppi_tx_kick(s, n);
    }
}

static void usbotg_rxcsr_write(Omap3UsbOtgState *s, int n, uint16_t v,
                               uint16_t m)
{
    UsbOtgEp *e = &s->ep[n];
    uint16_t old = e->rxcsr, c = old;
    const uint16_t rw = RXCSR_DMAMODE | 0x1000 /* DISNYET */ | RXCSR_DMAENAB |
                        RXCSR_AUTOREQ | 0x8000 /* AUTOCLEAR */;
    const uint16_t wzc = RXCSR_RXPKTRDY | RXCSR_ERROR | RXCSR_DATAERR |
                         RXCSR_RXSTALL | 0x0100 /* INCOMPRX */;

    c = (c & ~(rw & m)) | (v & rw & m);
    c &= ~(wzc & m & ~v);
    if ((old & RXCSR_RXPKTRDY) && !(c & RXCSR_RXPKTRDY)) {
        /* CPU unloaded the packet */
        e->rx.len = e->rx.pos = 0;
        e->rx.dma_pending = false;
        e->rxcount = 0;
        c &= ~RXCSR_FIFOFULL;
    }
    if (m & v & RXCSR_DATATOG_WE) {
        c = (c & ~RXCSR_DATATOG) | (v & RXCSR_DATATOG);
    }
    if (m & v & RXCSR_CLRDATATOG) {
        c &= ~RXCSR_DATATOG;
    }
    if (m & v & RXCSR_FLUSHFIFO) {
        e->rx.len = e->rx.pos = 0;
        e->rx.dma_pending = false;
        e->rxcount = 0;
        c &= ~(RXCSR_RXPKTRDY | RXCSR_FIFOFULL);
    }
    if ((m & RXCSR_REQPKT) && !(v & RXCSR_REQPKT) && (old & RXCSR_REQPKT)) {
        xfer_cancel(&e->rx);
        c &= ~RXCSR_REQPKT;
    }
    e->rxcsr = c;
    if ((m & v & RXCSR_REQPKT) && !(old & RXCSR_REQPKT)) {
        e->rxcsr |= RXCSR_REQPKT;
        if (!(e->rxcsr & RXCSR_RXPKTRDY)) {
            usbotg_rx_start(s, n);
        }
    } else if ((c & RXCSR_REQPKT) && !(c & RXCSR_RXPKTRDY) &&
               (old & RXCSR_RXPKTRDY)) {
        usbotg_rx_start(s, n);         /* a deferred request, FIFO now free */
    }
}

/* 16-bit register `r` (even offset 0..0xe) of endpoint n's CSR block. */
static uint16_t usbotg_ep_reg_read(Omap3UsbOtgState *s, int n, int r)
{
    UsbOtgEp *e = &s->ep[n];

    switch (r) {
    case 0x0: return n ? e->txmaxp : 0;
    case 0x2: return e->txcsr;                    /* CSR0 for ep0 */
    case 0x4: return n ? e->rxmaxp : 0;
    case 0x6: return n ? e->rxcsr : 0;
    case 0x8: return e->rxcount;                  /* COUNT0 for ep0 */
    case 0xa: return e->txtype | (e->txinterval << 8);
    case 0xc: return n ? (e->rxtype | (e->rxinterval << 8)) : 0;
    case 0xe:
        /* high byte: CONFIGDATA (ep0) / FIFOSIZE; not read by this driver.
         * CONFIGDATA = MPRxE|MPTxE|HBRxE|HBTxE|DynFIFO|SoftConE (plausible,
         * unverified against a real AM3517). */
        return (n ? 0x99 : 0xde) << 8;
    }
    return 0;
}

static void usbotg_ep_reg_write(Omap3UsbOtgState *s, int n, int r,
                                uint16_t v, uint16_t m)
{
    UsbOtgEp *e = &s->ep[n];

#define MERGE(field) ((field) = ((field) & ~m) | (v & m))
    switch (r) {
    case 0x0:
        if (n) {
            MERGE(e->txmaxp);
        }
        break;
    case 0x2:
        if (n) {
            usbotg_txcsr_write(s, n, v, m);
        } else {
            usbotg_csr0_write(s, v, m);
        }
        break;
    case 0x4:
        if (n) {
            MERGE(e->rxmaxp);
        }
        break;
    case 0x6:
        if (n) {
            usbotg_rxcsr_write(s, n, v, m);
        }
        break;
    case 0xa:
        if (m & 0x00ff) {
            e->txtype = v;
        }
        if (m & 0xff00) {
            e->txinterval = v >> 8;
        }
        break;
    case 0xc:
        if (m & 0x00ff) {
            e->rxtype = v;
        }
        if (m & 0xff00) {
            e->rxinterval = v >> 8;
        }
        break;
    default:
        break;                         /* RXCOUNT / config: read-only */
    }
#undef MERGE
}

/* ---- core register file ----------------------------------------------- */

static uint8_t usbotg_core_byte_read(Omap3UsbOtgState *s, hwaddr off)
{
    UsbOtgEp *ie = &s->ep[s->index & 0xf];
    uint16_t frame;

    switch (off) {
    case M_FADDR:     return s->faddr;
    case M_POWER:     return s->power;
    case M_INTRTX: case M_INTRTX + 1:
    case M_INTRRX: case M_INTRRX + 1:
    case M_INTRUSB:
        return 0;                      /* consumed by the PDR wrapper */
    case M_INTRTXE:     return s->intrtxe;
    case M_INTRTXE + 1: return s->intrtxe >> 8;
    case M_INTRRXE:     return s->intrrxe;
    case M_INTRRXE + 1: return s->intrrxe >> 8;
    case M_INTRUSBE:    return s->intrusbe;
    case M_FRAME: case M_FRAME + 1:
        frame = (qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / SCALE_MS) & 0x7ff;
        return off == M_FRAME ? frame : frame >> 8;
    case M_INDEX:       return s->index;
    case M_TESTMODE:    return s->testmode;
    case M_DEVCTL:      return usbotg_devctl_read(s);
    case M_TXFIFOSZ:    return ie->txfifosz;
    case M_RXFIFOSZ:    return ie->rxfifosz;
    case M_TXFIFOADD:     return ie->txfifoadd;
    case M_TXFIFOADD + 1: return ie->txfifoadd >> 8;
    case M_RXFIFOADD:     return ie->rxfifoadd;
    case M_RXFIFOADD + 1: return ie->rxfifoadd >> 8;
    case M_HWVERS:      return 0x00;   /* unverified, not read by the driver */
    case M_HWVERS + 1:  return 0x08;
    case M_EPINFO:      return 0xff;   /* 15 TX + 15 RX endpoints */
    case M_RAMINFO:     return 0x0d;   /* 2^13 words = 32 KB FIFO RAM */
    }
    if (off >= 0x80 && off < 0x100) {
        return s->ep[(off - 0x80) >> 3].mp[off & 7];
    }
    return s->core_misc[off];
}

static void usbotg_core_byte_write(Omap3UsbOtgState *s, hwaddr off, uint8_t v)
{
    UsbOtgEp *ie = &s->ep[s->index & 0xf];

    switch (off) {
    case M_FADDR:       s->faddr = v & 0x7f; return;
    case M_POWER:       usbotg_power_write(s, v); return;
    case M_INTRTX: case M_INTRTX + 1:
    case M_INTRRX: case M_INTRRX + 1:
    case M_INTRUSB:
        return;
    case M_INTRTXE:     s->intrtxe = (s->intrtxe & 0xff00) | v; return;
    case M_INTRTXE + 1: s->intrtxe = (s->intrtxe & 0x00ff) | (v << 8); return;
    case M_INTRRXE:     s->intrrxe = (s->intrrxe & 0xff00) | v; return;
    case M_INTRRXE + 1: s->intrrxe = (s->intrrxe & 0x00ff) | (v << 8); return;
    case M_INTRUSBE:
        s->intrusbe = v;
        if (s->usb_latched & v) {
            uint8_t b = s->usb_latched & v;
            s->usb_latched &= ~b;
            usbotg_usb_int(s, b);
        }
        return;
    case M_FRAME: case M_FRAME + 1:
        return;
    case M_INDEX:       s->index = v & 0xf; return;
    case M_TESTMODE:
        s->testmode = v;
        if (v) {
            qemu_log_mask(LOG_UNIMP, "omap3-usbotg: TESTMODE 0x%02x\n", v);
        }
        return;
    case M_DEVCTL:      usbotg_devctl_write(s, v); return;
    case M_TXFIFOSZ:    ie->txfifosz = v; return;
    case M_RXFIFOSZ:    ie->rxfifosz = v; return;
    case M_TXFIFOADD:     ie->txfifoadd = (ie->txfifoadd & 0xff00) | v; return;
    case M_TXFIFOADD + 1: ie->txfifoadd = (ie->txfifoadd & 0xff) | v << 8;
                          return;
    case M_RXFIFOADD:     ie->rxfifoadd = (ie->rxfifoadd & 0xff00) | v; return;
    case M_RXFIFOADD + 1: ie->rxfifoadd = (ie->rxfifoadd & 0xff) | v << 8;
                          return;
    }
    if (off >= 0x80 && off < 0x100) {
        s->ep[(off - 0x80) >> 3].mp[off & 7] = v;
        return;
    }
    s->core_misc[off] = v;
}

static bool core_is_ep_csr(hwaddr off, int *n, Omap3UsbOtgState *s)
{
    if (off >= 0x10 && off < 0x20) {
        *n = s->index & 0xf;
        return true;
    }
    if (off >= 0x100 && off < 0x200) {
        *n = (off - 0x100) >> 4;
        return true;
    }
    return false;
}

static uint64_t usbotg_core_read(Omap3UsbOtgState *s, hwaddr off,
                                 unsigned size)
{
    uint64_t v = 0;
    int n;

    if (off >= 0x20 && off < 0x60) {          /* FIFO: pop `size` bytes */
        UsbOtgXfer *x = &s->ep[(off - 0x20) >> 2].rx;
        for (unsigned i = 0; i < size; i++) {
            uint8_t b = x->pos < x->len ? x->fifo[x->pos++] : 0;
            v |= (uint64_t)b << (8 * i);
        }
        return v;
    }
    if (core_is_ep_csr(off, &n, s)) {
        for (unsigned i = 0; i < size; i++) {
            hwaddr o = (off & 0xf) + i;
            uint16_t r = usbotg_ep_reg_read(s, n, o & ~1);
            v |= (uint64_t)((o & 1) ? r >> 8 : r & 0xff) << (8 * i);
        }
        return v;
    }
    for (unsigned i = 0; i < size; i++) {
        v |= (uint64_t)usbotg_core_byte_read(s, off + i) << (8 * i);
    }
    return v;
}

static void usbotg_core_write(Omap3UsbOtgState *s, hwaddr off, uint64_t v,
                              unsigned size)
{
    int n;

    if (off >= 0x20 && off < 0x60) {          /* FIFO: push `size` bytes */
        UsbOtgXfer *x = &s->ep[(off - 0x20) >> 2].tx;
        for (unsigned i = 0; i < size; i++) {
            if (x->len < USBOTG_FIFO_MAX) {
                x->fifo[x->len++] = v >> (8 * i);
            } else {
                qemu_log_mask(LOG_GUEST_ERROR,
                              "omap3-usbotg: ep%d TX FIFO overflow\n",
                              x->epnum);
            }
        }
        return;
    }
    if (core_is_ep_csr(off, &n, s)) {
        /* Split into the 16-bit registers touched, with a byte mask each,
         * so that byte writes only act on the bits they contain. */
        hwaddr o = off & 0xf;
        unsigned i = 0;
        while (i < size) {
            int r = (o + i) & ~1;
            uint16_t val = 0, mask = 0;
            for (int b = 0; b < 2; b++) {
                if ((hwaddr)(r + b) >= o + i && (hwaddr)(r + b) < o + size) {
                    unsigned src = r + b - o;
                    val |= ((v >> (8 * src)) & 0xff) << (8 * b);
                    mask |= 0xff << (8 * b);
                }
            }
            usbotg_ep_reg_write(s, n, r, val, mask);
            i = r + 2 - o;
        }
        return;
    }
    for (unsigned i = 0; i < size; i++) {
        usbotg_core_byte_write(s, off + i, v >> (8 * i));
    }
}

/* ---- TI wrapper ------------------------------------------------------- */

static void usbotg_soft_reset(Omap3UsbOtgState *s);

static void usbotg_teardown(Omap3UsbOtgState *s, uint32_t bits)
{
    /* Bits 1-15: RX endpoints, 17-31: TX endpoints (mentor_abort_dma_transfer:
     * IN endpoints write 1 << ep, OUT endpoints 1 << (ep + 16)). Resets the
     * XDMA state of the endpoint; the driver flushes the FIFO itself. */
    for (int n = 1; n < USBOTG_NUM_EP; n++) {
        if (bits & (1u << n)) {
            xfer_cancel(&s->ep[n].rx);
            s->ep[n].rx.dma_pending = false;
        }
        if (bits & (1u << (n + 16))) {
            xfer_cancel(&s->ep[n].tx);
        }
    }
}

static uint32_t usbotg_wrap_read(Omap3UsbOtgState *s, hwaddr off)
{
    switch (off) {
    case W_EP_SRC:      return s->ep_src;
    case W_EP_MASK:     return s->ep_mask;
    case W_EP_MASKED:   return s->ep_src & s->ep_mask;
    case W_CORE_SRC:    return s->core_src;
    case W_CORE_MASK:   return s->core_mask;
    case W_CORE_MASKED: return s->core_src & s->core_mask;
    case W_EP_SRC_SET: case W_EP_SRC_CLR: case W_EP_MASK_SET:
    case W_EP_MASK_CLR: case W_CORE_SRC_SET: case W_CORE_SRC_CLR:
    case W_CORE_MASK_SET: case W_CORE_MASK_CLR: case W_TEARDOWN: case W_EOI:
        return 0;                      /* write-only */
    }
    return s->wrap[off >> 2];
}

static void usbotg_wrap_write(Omap3UsbOtgState *s, hwaddr off, uint32_t v)
{
    switch (off) {
    case W_CTRL:
        s->wrap[off >> 2] = v & ~1u;   /* soft reset bit self-clears */
        if (v & 1) {
            usbotg_soft_reset(s);
        }
        return;
    case W_TEARDOWN:      usbotg_teardown(s, v); return;
    case W_EP_SRC_SET:    s->ep_src |= v; break;
    case W_EP_SRC_CLR:    s->ep_src &= ~v; break;
    case W_EP_MASK_SET:   s->ep_mask |= v; break;
    case W_EP_MASK_CLR:   s->ep_mask &= ~v; break;
    case W_CORE_SRC_SET:  s->core_src |= v; break;
    case W_CORE_SRC_CLR:  s->core_src &= ~v; break;
    case W_CORE_MASK_SET: s->core_mask |= v; break;
    case W_CORE_MASK_CLR: s->core_mask &= ~v; break;
    case W_EOI:           break;
    case W_EP_SRC: case W_EP_MASK: case W_EP_MASKED:
    case W_CORE_SRC: case W_CORE_MASK: case W_CORE_MASKED:
        return;                        /* read-only */
    case W_AUTOREQ: case W_TXMODE: case W_RXMODE:
        if (v) {
            qemu_log_mask(LOG_UNIMP, "omap3-usbotg: wrapper reg 0x%02x = 0x%x"
                          " (only 0 = transparent / no auto-request is "
                          "modelled)\n", (unsigned)off, v);
        }
        s->wrap[off >> 2] = v;
        return;
    default:
        s->wrap[off >> 2] = v;
        return;
    }
    omap3_usbotg_update_irq(s);
}

/* ---- MMIO ------------------------------------------------------------- */

static uint64_t usbotg_read(void *opaque, hwaddr addr, unsigned size)
{
    Omap3UsbOtgState *s = opaque;
    uint64_t v;

    if (addr >= USBOTG_CORE_BASE && addr < USBOTG_CORE_BASE + USBOTG_CORE_SIZE) {
        return usbotg_core_read(s, addr - USBOTG_CORE_BASE, size);
    }
    if (addr >= USBOTG_CPPI_BASE) {
        return omap3_usbotg_cppi_read(s, addr, size);
    }
    if (addr < USBOTG_CORE_BASE) {
        v = usbotg_wrap_read(s, addr & ~3);
        return extract64(v, (addr & 3) * 8, size * 8);
    }
    v = 0;
    memcpy(&v, &s->high_mem[addr - USBOTG_CORE_BASE - USBOTG_CORE_SIZE], size);
    return le64_to_cpu(v);
}

static void usbotg_write(void *opaque, hwaddr addr, uint64_t value,
                         unsigned size)
{
    Omap3UsbOtgState *s = opaque;

    if (addr >= USBOTG_CORE_BASE && addr < USBOTG_CORE_BASE + USBOTG_CORE_SIZE) {
        usbotg_core_write(s, addr - USBOTG_CORE_BASE, value, size);
        return;
    }
    if (addr >= USBOTG_CPPI_BASE) {
        omap3_usbotg_cppi_write(s, addr, value, size);
        return;
    }
    if (addr < USBOTG_CORE_BASE) {
        if (size != 4) {
            uint32_t cur = usbotg_wrap_read(s, addr & ~3);
            value = deposit32(cur, (addr & 3) * 8, size * 8, value);
        }
        usbotg_wrap_write(s, addr & ~3, value);
        return;
    }
    /* 0x800-0xfff: unmodelled; the driver writes core+0x404/0x414 at init */
    uint64_t le = cpu_to_le64(value);
    memcpy(&s->high_mem[addr - USBOTG_CORE_BASE - USBOTG_CORE_SIZE], &le,
           size);
}

static const MemoryRegionOps usbotg_ops = {
    .read = usbotg_read,
    .write = usbotg_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

/* ---- reset / realize -------------------------------------------------- */

static void usbotg_soft_reset(Omap3UsbOtgState *s)
{
    usbotg_cancel_all(s, NULL);
    timer_del(s->connect_timer);
    s->ep_src = s->ep_mask = s->core_src = s->core_mask = 0;
    s->faddr = s->power = s->intrusbe = s->index = s->testmode = 0;
    s->usb_latched = 0;
    s->intrtxe = s->intrrxe = 0;
    s->session = s->connected = false;
    memset(s->core_misc, 0, sizeof(s->core_misc));
    for (int n = 0; n < USBOTG_NUM_EP; n++) {
        UsbOtgEp *e = &s->ep[n];
        e->txmaxp = e->txcsr = e->rxmaxp = e->rxcsr = e->rxcount = 0;
        e->txtype = e->txinterval = e->rxtype = e->rxinterval = 0;
        e->txfifosz = e->rxfifosz = 0;
        e->txfifoadd = e->rxfifoadd = 0;
        memset(e->mp, 0, sizeof(e->mp));
        e->tx.len = e->tx.pos = e->rx.len = e->rx.pos = 0;
        e->tx.dma_pending = e->rx.dma_pending = false;
    }
    omap3_usbotg_cppi_reset(s);
    omap3_usbotg_update_irq(s);
}

static void usbotg_reset(DeviceState *dev)
{
    Omap3UsbOtgState *s = OMAP3_USBOTG(dev);

    memset(s->wrap, 0, sizeof(s->wrap));
    memset(s->high_mem, 0, sizeof(s->high_mem));
    usbotg_soft_reset(s);
}

static void usbotg_xfer_init(Omap3UsbOtgState *s, UsbOtgXfer *x, int n,
                             bool is_tx)
{
    x->s = s;
    x->epnum = n;
    x->is_tx = is_tx;
    usb_packet_init(&x->packet);
    x->retry = timer_new_ns(QEMU_CLOCK_VIRTUAL, usbotg_retry_cb, x);
}

static void usbotg_realize(DeviceState *dev, Error **errp)
{
    Omap3UsbOtgState *s = OMAP3_USBOTG(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    usb_trace = getenv("CCR_USB_TRACE") && *getenv("CCR_USB_TRACE") &&
                strcmp(getenv("CCR_USB_TRACE"), "0") != 0;
    sysbus_init_irq(sbd, &s->irq);
    memory_region_init_io(&s->iomem, OBJECT(dev), &usbotg_ops, s,
                          "omap3-usbotg", USBOTG_REGION_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);

    for (int n = 0; n < USBOTG_NUM_EP; n++) {
        usbotg_xfer_init(s, &s->ep[n].tx, n, true);
        usbotg_xfer_init(s, &s->ep[n].rx, n, false);
    }
    s->connect_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, usbotg_connect_cb, s);

    /* One root port; the bus is "usb-bus.0" (no other USB host here). */
    usb_bus_new(&s->bus, sizeof(s->bus), &usbotg_bus_ops, dev);
    usb_register_port(&s->bus, &s->port, s, 0, &usbotg_port_ops,
                      USB_SPEED_MASK_LOW | USB_SPEED_MASK_FULL |
                      USB_SPEED_MASK_HIGH);
}

static void usbotg_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = usbotg_realize;
    device_class_set_legacy_reset(dc, usbotg_reset);
    dc->user_creatable = false;
}

static const TypeInfo usbotg_info = {
    .name          = TYPE_OMAP3_USBOTG,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(Omap3UsbOtgState),
    .class_init    = usbotg_class_init,
};

static void usbotg_register_types(void)
{
    type_register_static(&usbotg_info);
}

type_init(usbotg_register_types)
