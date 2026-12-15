/*
 * AM3517 USB 2.0 OTG subsystem (USBOTGSS): Mentor MUSB-HDRC core, TI's PDR
 * interrupt wrapper and the CPPI 4.1 DMA controller + queue manager.
 * Private header shared by omap3_usbotg.c (wrapper, core, USB bus) and
 * omap3_usbotg_cppi.c (CPPI 4.1 DMA, scheduler, INTD, queue manager).
 *
 * Window layout (TRM SPRUGR0C ch.20, 0x5C04_0000, 32 KB), confirmed against
 * the real devu-am3517-mg.so: it maps `ioport - 0x400` (0x5C040000) for the
 * wrapper/CPPI and `ioport` (0x5C040400) for the Mentor core:
 *   0x0000-0x03ff  TI wrapper (CTRL, AUTOREQ, teardown, PDR interrupt regs)
 *   0x0400-0x07ff  Mentor MUSB-HDRC core registers
 *   0x1000-0x1fff  CPPI 4.1 DMA controller (0x1800+ch*0x20 channel config)
 *   0x2000-0x2fff  CPPI DMA scheduler
 *   0x3000-0x3fff  INTD (interrupt distributor)
 *   0x4000-0x5fff  queue manager config + descriptor memory regions
 *   0x6000-0x6fff  queue management registers (96 queues x 0x10)
 *   0x7000-0x7fff  queue status registers
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HW_MISC_OMAP3_USBOTG_H
#define HW_MISC_OMAP3_USBOTG_H

#include "hw/core/sysbus.h"
#include "hw/usb/usb.h"
#include "qemu/timer.h"

#define USBOTG_REGION_SIZE   0x8000
#define USBOTG_CORE_BASE     0x0400
#define USBOTG_CORE_SIZE     0x0400
#define USBOTG_CPPI_BASE     0x1000

#define USBOTG_NUM_EP        16      /* ep0 + 15 TX/RX endpoint pairs */
#define USBOTG_NUM_CH        15      /* CPPI channel n serves endpoint n+1 */
#define USBOTG_NUM_QUEUES    96
#define USBOTG_QUEUE_DEPTH   1024    /* >= the driver's 512 descriptors */
/* Largest FIFO the core can be configured for (4096 B, double-buffered). */
#define USBOTG_FIFO_MAX      8192

/* Mentor MUSB host-mode CSR bits (public MUSB layout, = Linux musb_regs.h). */
#define CSR0_RXPKTRDY        0x0001
#define CSR0_TXPKTRDY        0x0002
#define CSR0_RXSTALL         0x0004
#define CSR0_SETUPPKT        0x0008
#define CSR0_ERROR           0x0010
#define CSR0_REQPKT          0x0020
#define CSR0_STATUSPKT       0x0040
#define CSR0_NAKTIMEOUT      0x0080
#define CSR0_FLUSHFIFO       0x0100
#define CSR0_DATATOG         0x0200
#define CSR0_DATATOG_WE      0x0400

#define TXCSR_TXPKTRDY       0x0001
#define TXCSR_FIFONOTEMPTY   0x0002
#define TXCSR_ERROR          0x0004
#define TXCSR_FLUSHFIFO      0x0008
#define TXCSR_SETUPPKT       0x0010
#define TXCSR_RXSTALL        0x0020
#define TXCSR_CLRDATATOG     0x0040
#define TXCSR_NAKTIMEOUT     0x0080
#define TXCSR_DATATOG        0x0100
#define TXCSR_DATATOG_WE     0x0200
#define TXCSR_DMAMODE        0x0400
#define TXCSR_DMAENAB        0x1000
#define TXCSR_MODE           0x2000

#define RXCSR_RXPKTRDY       0x0001
#define RXCSR_FIFOFULL       0x0002
#define RXCSR_ERROR          0x0004
#define RXCSR_DATAERR        0x0008  /* NAK timeout in host mode */
#define RXCSR_FLUSHFIFO      0x0010
#define RXCSR_REQPKT         0x0020
#define RXCSR_RXSTALL        0x0040
#define RXCSR_CLRDATATOG     0x0080
#define RXCSR_DATATOG        0x0200
#define RXCSR_DATATOG_WE     0x0400
#define RXCSR_DMAMODE        0x0800
#define RXCSR_DMAENAB        0x2000
#define RXCSR_AUTOREQ        0x4000

/* One direction of one hardware endpoint: FIFO contents + the USBPacket. */
typedef struct UsbOtgXfer {
    struct Omap3UsbOtgState *s;
    int epnum;                  /* hardware endpoint (0..15) */
    bool is_tx;                 /* TX = host->device (OUT/SETUP) */
    USBPacket packet;
    QEMUTimer *retry;           /* NAK retry */
    uint8_t fifo[USBOTG_FIFO_MAX];
    uint32_t len;               /* bytes in the FIFO */
    uint32_t pos;               /* RX: CPU read position */
    bool dma_pending;           /* RX: packet waits for a CPPI free desc */
} UsbOtgXfer;

typedef struct UsbOtgEp {
    uint16_t txmaxp, txcsr, rxmaxp, rxcsr, rxcount;
    uint8_t txtype, txinterval, rxtype, rxinterval;
    uint8_t txfifosz, rxfifosz;
    uint16_t txfifoadd, rxfifoadd;
    uint8_t mp[8];              /* multipoint: TX/RX FUNCADDR, HUBADDR, HUBPORT */
    UsbOtgXfer tx, rx;
} UsbOtgEp;

typedef struct UsbOtgQueue {
    uint32_t ent[USBOTG_QUEUE_DEPTH];
    uint32_t head, count;
} UsbOtgQueue;

typedef struct Omap3UsbOtgState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    USBBus bus;
    USBPort port;
    QEMUTimer *connect_timer;
    uint64_t packet_id;

    /* TI wrapper */
    uint32_t wrap[0x400 / 4];   /* plain storage for unmodelled offsets */
    uint32_t ep_src, ep_mask;   /* TX ep bits 0-15, RX ep bits 16-31 */
    uint32_t core_src, core_mask; /* INTRUSB << 16, DRVVBUS bit 24 */

    /* Mentor core, common part */
    uint8_t faddr, power, intrusbe, index, testmode;
    uint8_t usb_latched;    /* INTRUSB events not yet enabled by INTRUSBE */
    uint16_t intrtxe, intrrxe;
    bool session;               /* DEVCTL.SESSION as written */
    bool connected;             /* CONNECT reported for the current device */
    uint8_t core_misc[USBOTG_CORE_SIZE]; /* storage for unmodelled bytes */
    UsbOtgEp ep[USBOTG_NUM_EP];
    uint8_t high_mem[USBOTG_CPPI_BASE - USBOTG_CORE_BASE - USBOTG_CORE_SIZE];

    /* CPPI 4.1 */
    uint32_t cppi[(USBOTG_REGION_SIZE - USBOTG_CPPI_BASE) / 4];
    UsbOtgQueue queue[USBOTG_NUM_QUEUES];
} Omap3UsbOtgState;

/* omap3_usbotg.c -> core services used by the DMA engine */
void omap3_usbotg_update_irq(Omap3UsbOtgState *s);
bool omap3_usbotg_tx_dma_ready(Omap3UsbOtgState *s, int epnum);
void omap3_usbotg_tx_dma_load(Omap3UsbOtgState *s, int epnum);
void omap3_usbotg_rx_dma_done(Omap3UsbOtgState *s, int epnum);

/* omap3_usbotg_cppi.c */
void omap3_usbotg_cppi_reset(Omap3UsbOtgState *s);
uint64_t omap3_usbotg_cppi_read(Omap3UsbOtgState *s, hwaddr off,
                                unsigned size);
void omap3_usbotg_cppi_write(Omap3UsbOtgState *s, hwaddr off,
                             uint64_t val, unsigned size);
bool omap3_usbotg_cppi_irq_pending(Omap3UsbOtgState *s);
/* Endpoint `epnum` can take a TX descriptor now: start one if queued. */
void omap3_usbotg_cppi_tx_kick(Omap3UsbOtgState *s, int epnum);
/* RX data waiting in endpoint `epnum`'s FIFO: move it out if a free
 * descriptor exists; true if it was consumed. */
bool omap3_usbotg_cppi_rx_kick(Omap3UsbOtgState *s, int epnum);

#endif
