/*
 * AM3517 USBOTGSS: CPPI 4.1 DMA controller, scheduler, INTD and queue
 * manager (window offsets 0x1000-0x7fff), as used by the real
 * devu-am3517-mg.so (see omap3_usbotg.c for the provenance).
 *
 * The driver's use, decompiled (mentor_board_specific_init1,
 * mentor_start_dma_transfer, mentor_dma_interrupt_handler,
 * mentor_abort_dma_transfer):
 * - One descriptor memory region (0x5000 base / 0x5004 control) of 512
 *   64-byte host packet descriptors, linking RAM at 0x4080/0x4084, teardown
 *   free-descriptor queue 67 (0x1004 = 0x43).
 * - Channel n serves endpoint n+1 (TRM tables 20-1/20-2). TX channel global
 *   config 0x1800+n*0x20 = 0x8000003f (enable, default/teardown completion
 *   queue 63); RX 0x1808+n*0x20 = 0x81004041 (enable, host descriptors,
 *   destination queue 65); RX host packet config A/B = FDQ n for all four.
 * - TX: a descriptor (word0 = 0x80000000|len, word1 = ep<<27, word2 =
 *   0x14000000|63, word3/6 = len, word4/7 = buffer) is pushed to queue
 *   2*ep+30 (= 32+2n). The DMA moves the packet into the endpoint FIFO,
 *   returns the descriptor to its return queue (word2[11:0], 63) and the
 *   XDMA sets TXPKTRDY. The driver only recycles queue-63 descriptors; the
 *   MUSB TX endpoint interrupt drives the next chunk.
 * - RX: a free descriptor (same layout, return queue 65) is pushed to the
 *   channel's FDQ (queue ep-1), then RXCSR gets DMAENAB|AUTOREQ|REQPKT. When a
 *   packet arrives the DMA writes it to the buffer and pushes the descriptor
 *   to queue 65; the driver's callback reads the length from word3.
 * - Queue registers: 0x6000+q*0x10 (+0 count, +0xc push/pop, pushed values
 *   carry a size hint in bits 4:0, the driver masks them off when popping);
 *   pending bits 0x4090/0x4094/0x4098. Completion queues 63-66 interrupt
 *   through INTD status 3 (TRM 20.1.14.37) on the USB interrupt line.
 *
 * Modelled: the queues (internal FIFOs; the guest never reads linking RAM
 * or region bookkeeping, so those registers are just stored), TX/RX
 * transparent-mode packet DMA including buffer-descriptor chains on TX,
 * channel enable/teardown with a teardown descriptor from the teardown FDQ,
 * queue pending registers and the INTD status mirror.
 * Not modelled: RNDIS/CDC/generic-RNDIS modes (the driver sets transparent),
 * queue diversion, the scheduler table (channels are served as soon as they
 * have work), descriptor starvation counters (an RX packet with no free
 * descriptor simply waits in the endpoint FIFO, as the XDMA does), RX
 * multi-descriptor packets (a packet larger than the free buffer is
 * truncated and logged: transparent mode never needs more than one maxpacket
 * per descriptor). The teardown descriptor's word 0 layout is approximate
 * (type 19, RX flag in bit 16, channel in the low bits); the driver discards
 * it without reading it.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "omap3_usbotg.h"

/* CCR_USB_TRACE=1 (see omap3_usbotg.c) also logs every descriptor moved */
static int cppi_trace = -1;
#define TRACE(fmt, ...) do { \
        if (cppi_trace < 0) { \
            const char *e_ = getenv("CCR_USB_TRACE"); \
            cppi_trace = e_ && *e_ && strcmp(e_, "0") != 0; \
        } \
        if (cppi_trace) { \
            fprintf(stderr, "usbotg: cppi " fmt "\n", ## __VA_ARGS__); \
        } \
    } while (0)

#define CPPI_TDFDQ          0x1004
#define CPPI_TXGCR(ch)      (0x1800 + (ch) * 0x20)
#define CPPI_RXGCR(ch)      (0x1808 + (ch) * 0x20)
#define CPPI_RXHPCRA(ch)    (0x180c + (ch) * 0x20)
#define CPPI_CH_END         (0x1800 + USBOTG_NUM_CH * 0x20)
#define INTD_STATUS0        0x3200
#define INTD_STATUS3        0x320c
#define QM_STARVE0          0x4020
#define QM_STARVE_END       0x4040
#define QM_PEND0            0x4090
#define QM_QUEUE_BASE       0x6000
#define QM_QSTAT_BASE       0x7000
#define QM_QUEUE_END(b)     ((b) + USBOTG_NUM_QUEUES * 0x10)

#define GCR_ENABLE          0x80000000u
#define GCR_TEARDOWN        0x40000000u

#define DESC_ADDR(v)        ((v) & ~0x1fu)
#define PKT_LEN_MASK        0x3fffffu
#define TX_QUEUE(ch)        (32 + 2 * (ch))
#define TEARDOWN_DESC_TYPE  19u

static inline uint32_t *creg(Omap3UsbOtgState *s, hwaddr off)
{
    return &s->cppi[(off - USBOTG_CPPI_BASE) >> 2];
}

static uint32_t desc_ld(hwaddr a)
{
    return address_space_ldl_le(&address_space_memory, a,
                                MEMTXATTRS_UNSPECIFIED, NULL);
}

static void desc_st(hwaddr a, uint32_t v)
{
    address_space_stl_le(&address_space_memory, a, v,
                         MEMTXATTRS_UNSPECIFIED, NULL);
}

/* ---- queue manager ---------------------------------------------------- */

static void cppi_queue_pushed(Omap3UsbOtgState *s, int q);

static bool q_push(Omap3UsbOtgState *s, int q, uint32_t v)
{
    UsbOtgQueue *qu = &s->queue[q];

    if (qu->count >= USBOTG_QUEUE_DEPTH) {
        qemu_log_mask(LOG_GUEST_ERROR, "omap3-usbotg: CPPI queue %d full\n", q);
        return false;
    }
    qu->ent[(qu->head + qu->count) % USBOTG_QUEUE_DEPTH] = v;
    qu->count++;
    cppi_queue_pushed(s, q);
    return true;
}

static uint32_t q_pop(Omap3UsbOtgState *s, int q)
{
    UsbOtgQueue *qu = &s->queue[q];
    uint32_t v;

    if (!qu->count) {
        return 0;
    }
    v = qu->ent[qu->head];
    qu->head = (qu->head + 1) % USBOTG_QUEUE_DEPTH;
    qu->count--;
    omap3_usbotg_update_irq(s);
    return v;
}

bool omap3_usbotg_cppi_irq_pending(Omap3UsbOtgState *s)
{
    return s->queue[63].count || s->queue[64].count ||
           s->queue[65].count || s->queue[66].count;
}

/* ---- DMA channels ----------------------------------------------------- */

void omap3_usbotg_cppi_tx_kick(Omap3UsbOtgState *s, int ep)
{
    int ch = ep - 1;
    UsbOtgXfer *x;
    uint32_t desc, w0, w2, pktlen, got = 0;
    hwaddr d;
    int hops = 0;

    if (ch < 0 || ch >= USBOTG_NUM_CH ||
        !(*creg(s, CPPI_TXGCR(ch)) & GCR_ENABLE) ||
        !omap3_usbotg_tx_dma_ready(s, ep)) {
        return;
    }
    desc = q_pop(s, TX_QUEUE(ch));
    if (!desc) {
        desc = q_pop(s, TX_QUEUE(ch) + 1);
    }
    if (!desc) {
        return;
    }
    x = &s->ep[ep].tx;
    w0 = desc_ld(DESC_ADDR(desc));
    w2 = desc_ld(DESC_ADDR(desc) + 8);
    pktlen = w0 & PKT_LEN_MASK;
    if (pktlen > USBOTG_FIFO_MAX) {
        qemu_log_mask(LOG_GUEST_ERROR, "omap3-usbotg: ch%d TX packet of %u "
                      "bytes exceeds the FIFO, truncated\n", ch, pktlen);
        pktlen = USBOTG_FIFO_MAX;
    }
    /* Host packet descriptor, then host buffer descriptors via word5. */
    for (d = DESC_ADDR(desc); d && got < pktlen && hops < 64; hops++) {
        uint32_t blen = desc_ld(d + 12) & PKT_LEN_MASK;
        uint32_t bptr = desc_ld(d + 16);
        uint32_t take = MIN(blen, pktlen - got);

        address_space_read(&address_space_memory, bptr,
                           MEMTXATTRS_UNSPECIFIED, x->fifo + got, take);
        got += take;
        d = DESC_ADDR(desc_ld(d + 20));
    }
    x->len = got;
    TRACE("ch%d TX desc 0x%08x: %u bytes -> ep%d FIFO, return q%u", ch,
          DESC_ADDR(desc), got, ep, (w2 & 0xfff) % USBOTG_NUM_QUEUES);
    /* Return the descriptor (CPPI 4.1: to word2's return queue). */
    q_push(s, (w2 & 0xfff) % USBOTG_NUM_QUEUES, desc);
    omap3_usbotg_tx_dma_load(s, ep);
}

bool omap3_usbotg_cppi_rx_kick(Omap3UsbOtgState *s, int ep)
{
    int ch = ep - 1;
    UsbOtgXfer *x;
    uint32_t gcr, desc, w0, w3, bptr, blen, avail, copy;
    hwaddr d;

    if (ch < 0 || ch >= USBOTG_NUM_CH) {
        return false;
    }
    x = &s->ep[ep].rx;
    gcr = *creg(s, CPPI_RXGCR(ch));
    if (!x->dma_pending || !(gcr & GCR_ENABLE)) {
        return false;
    }
    desc = q_pop(s, (*creg(s, CPPI_RXHPCRA(ch)) & 0xfff) % USBOTG_NUM_QUEUES);
    if (!desc) {
        return false;                  /* starved: the packet waits */
    }
    d = DESC_ADDR(desc);
    w0 = desc_ld(d);
    /* Free descriptors carry the buffer in "original buffer" words 6/7. */
    blen = desc_ld(d + 24) & PKT_LEN_MASK;
    bptr = desc_ld(d + 28);
    if (!bptr) {
        blen = desc_ld(d + 12) & PKT_LEN_MASK;
        bptr = desc_ld(d + 16);
    }
    avail = x->len - x->pos;
    copy = MIN(avail, blen);
    if (avail > blen) {
        qemu_log_mask(LOG_GUEST_ERROR, "omap3-usbotg: ch%d RX packet of %u "
                      "bytes into a %u-byte buffer, truncated\n",
                      ch, avail, blen);
    }
    address_space_write(&address_space_memory, bptr, MEMTXATTRS_UNSPECIFIED,
                        x->fifo + x->pos, copy);
    w3 = desc_ld(d + 12);
    desc_st(d, (w0 & ~PKT_LEN_MASK) | copy);          /* packet length */
    desc_st(d + 4, ((uint32_t)ep << 27) |
                   (copy ? 0 : (1u << 19)));          /* src port, zero-len */
    desc_st(d + 12, (w3 & ~PKT_LEN_MASK) | copy);     /* buffer 0 length */
    desc_st(d + 16, bptr);
    desc_st(d + 20, 0);                               /* single buffer */
    TRACE("ch%d RX desc 0x%08x: %u bytes ep%d FIFO -> 0x%08x, q%u", ch,
          (uint32_t)d, copy, ep, bptr, (gcr & 0xfff) % USBOTG_NUM_QUEUES);
    omap3_usbotg_rx_dma_done(s, ep);
    q_push(s, (gcr & 0xfff) % USBOTG_NUM_QUEUES, desc);
    return true;
}

static void cppi_queue_pushed(Omap3UsbOtgState *s, int q)
{
    if (q >= 32 && q < 32 + 2 * USBOTG_NUM_CH) {
        omap3_usbotg_cppi_tx_kick(s, (q - 32) / 2 + 1);
    } else if (q < 32) {
        for (int ch = 0; ch < USBOTG_NUM_CH; ch++) {
            uint32_t a = *creg(s, CPPI_RXHPCRA(ch));
            if ((a & 0xfff) == (uint32_t)q || ((a >> 16) & 0xfff) == (uint32_t)q) {
                omap3_usbotg_cppi_rx_kick(s, ch + 1);
            }
        }
    }
    omap3_usbotg_update_irq(s);
}

static void cppi_teardown(Omap3UsbOtgState *s, int ch, bool is_tx)
{
    uint32_t gcr = *creg(s, is_tx ? CPPI_TXGCR(ch) : CPPI_RXGCR(ch));
    uint32_t td = q_pop(s, (*creg(s, CPPI_TDFDQ) & 0xfff) % USBOTG_NUM_QUEUES);

    if (!is_tx) {
        s->ep[ch + 1].rx.dma_pending = false;
    }
    TRACE("ch%d %s teardown, td 0x%08x", ch, is_tx ? "TX" : "RX", td);
    if (td) {
        desc_st(DESC_ADDR(td), (TEARDOWN_DESC_TYPE << 27) |
                               (is_tx ? 0 : (1u << 16)) | ch);
        q_push(s, (gcr & 0xfff) % USBOTG_NUM_QUEUES, td);
    } else {
        qemu_log_mask(LOG_GUEST_ERROR, "omap3-usbotg: ch%d %s teardown with "
                      "an empty teardown queue\n", ch, is_tx ? "TX" : "RX");
    }
}

static void cppi_gcr_write(Omap3UsbOtgState *s, hwaddr off, uint32_t v)
{
    int ch = (off - 0x1800) / 0x20;
    bool is_tx = ((off - 0x1800) & 0x1f) == 0;
    uint32_t old = *creg(s, off);

    if (v & GCR_TEARDOWN) {
        *creg(s, off) = v & ~(GCR_ENABLE | GCR_TEARDOWN);
        cppi_teardown(s, ch, is_tx);
        return;
    }
    *creg(s, off) = v;
    if ((v & GCR_ENABLE) && !(old & GCR_ENABLE)) {
        if (is_tx) {
            omap3_usbotg_cppi_tx_kick(s, ch + 1);
        } else {
            omap3_usbotg_cppi_rx_kick(s, ch + 1);
        }
    }
}

/* ---- MMIO ------------------------------------------------------------- */

void omap3_usbotg_cppi_reset(Omap3UsbOtgState *s)
{
    memset(s->cppi, 0, sizeof(s->cppi));
    for (int q = 0; q < USBOTG_NUM_QUEUES; q++) {
        s->queue[q].head = s->queue[q].count = 0;
    }
}

static uint32_t intd_status(Omap3UsbOtgState *s, int n)
{
    uint32_t ep = s->ep_src & s->ep_mask;
    uint32_t core = s->core_src & s->core_mask;

    switch (n) {
    case 1:                            /* usb_int0..8, bit 9 = core */
        return ((core >> 16) & 0x1ff) | ((ep || core) ? 0x200 : 0);
    case 2:                            /* tx_ep0..15, rx_ep1..15 @ 16 */
        return (ep & 0xffff) | ((ep >> 1) & 0x7fff0000);
    case 3:
        return (s->queue[63].count ? 1 : 0) | (s->queue[64].count ? 2 : 0) |
               (s->queue[65].count ? 0x4000 : 0) |
               (s->queue[66].count ? 0x8000 : 0);
    }
    return 0;                          /* status 0: starvation, never */
}

uint64_t omap3_usbotg_cppi_read(Omap3UsbOtgState *s, hwaddr off,
                                unsigned size)
{
    hwaddr a = off & ~3;
    uint32_t v;

    if (a >= QM_QUEUE_BASE && a < QM_QUEUE_END(QM_QUEUE_BASE)) {
        int q = (a - QM_QUEUE_BASE) >> 4;
        switch (a & 0xf) {
        case 0x0: v = s->queue[q].count; break;
        case 0xc: v = size == 4 ? q_pop(s, q) : 0; break;
        default:  v = 0; break;
        }
    } else if (a >= QM_QSTAT_BASE && a < QM_QUEUE_END(QM_QSTAT_BASE)) {
        v = (a & 0xf) == 0 ? s->queue[(a - QM_QSTAT_BASE) >> 4].count : 0;
    } else if (a >= QM_PEND0 && a < QM_PEND0 + 12) {
        int base = (a - QM_PEND0) / 4 * 32;
        v = 0;
        for (int i = 0; i < 32; i++) {
            v |= s->queue[base + i].count ? (1u << i) : 0;
        }
    } else if (a >= INTD_STATUS0 && a <= INTD_STATUS3) {
        v = intd_status(s, (a - INTD_STATUS0) / 4);
    } else if (a >= QM_STARVE0 && a < QM_STARVE_END) {
        v = 0;
    } else {
        v = *creg(s, a);
    }
    return extract64(v, (off & 3) * 8, size * 8);
}

void omap3_usbotg_cppi_write(Omap3UsbOtgState *s, hwaddr off, uint64_t val,
                             unsigned size)
{
    hwaddr a = off & ~3;
    uint32_t v = val;

    if (size != 4) {
        if (a >= QM_QUEUE_BASE) {
            qemu_log_mask(LOG_GUEST_ERROR, "omap3-usbotg: %u-byte access to "
                          "CPPI queue register 0x%x\n", size, (unsigned)off);
            return;
        }
        v = deposit32(*creg(s, a), (off & 3) * 8, size * 8, val);
    }
    if (a >= QM_QUEUE_BASE && a < QM_QUEUE_END(QM_QUEUE_BASE)) {
        if ((a & 0xf) == 0xc) {
            q_push(s, (a - QM_QUEUE_BASE) >> 4, v);
        }
        return;                        /* A/B/C: counts, size hint: ignored */
    }
    if (a >= 0x1800 && a < CPPI_CH_END && (((a - 0x1800) & 0x1f) == 0 ||
                                            ((a - 0x1800) & 0x1f) == 8)) {
        cppi_gcr_write(s, a, v);
        return;
    }
    if (a >= INTD_STATUS0 && a <= INTD_STATUS3) {
        return;                        /* read-only mirrors */
    }
    *creg(s, a) = v;
    if (a >= 0x1800 && a < CPPI_CH_END && ((a - 0x1800) & 0x1f) == 0xc) {
        omap3_usbotg_cppi_rx_kick(s, (a - 0x1800) / 0x20 + 1);
    }
}
