/*
 * TI AM3517/OMAP3530 McBSP ("Multichannel Buffered Serial Port" --
 * the I2S-class audio-codec serial interface).
 *
 * Fully documented by the real TRM (SPRUGR0C chapter 18, "McBSP
 * Register Mapping Summary", table 18-37) -- all 5 instances share an
 * identical 0xC4-byte register layout at 0x48074000 (McBSP1),
 * 0x48096000 (McBSP5), 0x49022000 (McBSP2), 0x49024000 (McBSP3),
 * 0x49026000 (McBSP4).
 *
 * Found by decompiling the real `deva-ctrl-omap35xx.so` (the QNX
 * `io-audio` ctrl DLL, extracted from this unit's own QNX6 filesystem
 * image -- see investigations/qnx-panasonic-emulation/LOG.md,
 * 2026-12-03, "io-audio / McBSP"): this entire register block was
 * previously unmapped, SIGBUSing `io-audio` on `mcbsp_init`'s very
 * first register write (`IRQENABLE_REG = 0`, offset 0xa4 -- confirmed
 * via "Invalid write at addr 0x480740A4" immediately preceding the
 * SIGBUS, 0x480740A4 - 0x48074000 = 0xa4).
 *
 * `mcbsp_init` itself only configures SPCR1/2, RCR1/2, XCR1/2,
 * SRGR1/2, MCR1/2, RCERx/XCERx, PCR, THRSH1/2, IRQENABLE, XCCR, RCCR
 * -- plain software-visible serial-format/companding/threshold
 * configuration with no busy-wait anywhere in it -- so plain
 * store/read is correct for THOSE registers specifically. But the
 * driver's actual job is moving audio sample data, and two more
 * functions decompiled from the same binary genuinely depend on real
 * behavior this file must provide, not just avoid crashing on:
 *
 * - `omap35xx_playback_trigger`/`omap35xx_capture_trigger` (start):
 *   enable the paired SDMA channel, then write `XCCR`/`RCCR` bit 0 to
 *   0 -- real hardware's "DMA request enable" bit (confirmed by its
 *   paired "stop" path, which sets this same bit back to 1 while
 *   simultaneously disabling the SDMA channel -- the two always move
 *   together). This is THE real trigger to start driving DMA sync
 *   requests, not just a register to store.
 * - `omap35xx_playback_trigger` (stop) additionally busy-waits (bounded,
 *   100000 iterations) for `XBUFFSTAT_REG` bit 7 (0x80) to read back
 *   set before proceeding -- real hardware's "TX FIFO empty" flag.
 *
 * Real data motion: `omap35xx_dma_attach`'s decompile configures the
 * SDMA channel for *packet* synchronization (TRM 9.4.13) tied to this
 * instance's fixed hardware sync number (`OMAP3XXX_DMA_MCBSPn_TX/RX`
 * in hw/arm/omap.h -- wired in hw/arm/omap3.c exactly like MMC's DMA
 * lines, via `omap3_sdma_drq()`) -- meaning actual sample bytes flow
 * as genuine SDMA packet transfers, each one needing its own DRQ pulse
 * from this device (see hw/dma/omap_dma4.c's own "Transfer model"
 * comment: one DRQ pulse moves one packet in this mode, not a whole
 * buffer). So "implemented" here means: pulse the real DRQ line
 * genuinely and repeatedly for as long as the driver has DMA enabled
 * on that direction, not fire-and-forget once. Paced by a recurring
 * QEMU_CLOCK_VIRTUAL timer (not real-time-accurate -- this project
 * doesn't need bit-exact audio pacing, just genuine forward progress
 * instead of a stall) rather than draining the whole configured
 * transfer in one synthetic step, since real hardware doesn't know or
 * care how large the buffer is either -- it just keeps asking.
 *
 * XBUFFSTAT/RBUFFSTAT (FIFO fill-level/empty status) are modeled as
 * permanently "empty" (bit 7 set, no backlog) -- this is an honest
 * invariant, not a placeholder: this model never actually queues any
 * sample data (DXR writes are simply accepted/discarded; DRR reads
 * return silence), so the FIFO genuinely never has a backlog to
 * report. That's why playback-stop's busy-wait on this bit succeeds
 * immediately rather than timing out.
 *
 * Deliberately NOT modeled: `omap35xx_frag_dmabuf_sizer` (exact
 * fragment/packet sizing) hasn't been decompiled, so the DRQ pacing
 * interval below is a reasonable approximation, not derived from the
 * driver's real configured packet size -- flagged here rather than
 * silently assumed exact.
 */
#include "qemu/osdep.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/arm/omap.h"
#include "qemu/timer.h"

OBJECT_DECLARE_SIMPLE_TYPE(Omap3McbspState, OMAP3_MCBSP)

#define OMAP3_MCBSP_REGION_SIZE 0x0100  /* TRM: registers run 0x00-0xC3 (0xC4 bytes); rounded up */

/*
 * Trace every register access plus every DRQ pulse and tx/rx
 * active-state transition, same convention as SGX_DEBUG/DSS_DEBUG
 * elsewhere in this port. Tags each line with the device's own
 * instance id so output is legible when multiple of the 5 instances
 * are active. Flip to 1 when chasing the still-unverified DRQ/real-DMA
 * path (see investigations/qnx-panasonic-emulation/STATUS.md,
 * "io-audio / McBSP") once real audio playback/capture is reachable.
 */
#define MCBSP_DEBUG 0

/* Pacing for the recurring DRQ generator while a direction is active --
 * see file comment: not derived from real packet-size/sample-rate
 * configuration, just fast enough to make steady forward progress
 * without busy-spinning the host. */
#define MCBSP_DRQ_PERIOD_NS 100000  /* 100us of virtual time */

struct Omap3McbspState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    qemu_irq tx_drq;
    qemu_irq rx_drq;
    QEMUTimer *tx_timer;
    QEMUTimer *rx_timer;
    bool tx_active;
    bool rx_active;
    uint32_t regs[OMAP3_MCBSP_REGION_SIZE / 4];
};

#define MCBSP_REV        0x7c  /* R  -- IP revision */
#define MCBSP_XCCR       0xac  /* RW -- bit 0: DMA request disable (0=enabled, confirmed via driver usage) */
#define MCBSP_RCCR       0xb0  /* RW -- same convention, receive side */
#define MCBSP_XBUFFSTAT  0xb4  /* R  -- TX FIFO status; bit 7 = empty */
#define MCBSP_RBUFFSTAT  0xb8  /* R  -- RX FIFO status; bit 7 = empty/has-data, mirrored same way */
#define MCBSP_FIFO_EMPTY (1 << 7)

#if MCBSP_DEBUG
/* Table 18-37 names, indexed by offset/4 -- NULL for reserved gaps. */
static const char *omap3_mcbsp_regname(hwaddr aligned)
{
    switch (aligned) {
    case 0x00: return "DRR";
    case 0x08: return "DXR";
    case 0x10: return "SPCR2";
    case 0x14: return "SPCR1";
    case 0x18: return "RCR2";
    case 0x1c: return "RCR1";
    case 0x20: return "XCR2";
    case 0x24: return "XCR1";
    case 0x28: return "SRGR2";
    case 0x2c: return "SRGR1";
    case 0x30: return "MCR2";
    case 0x34: return "MCR1";
    case 0x38: return "RCERA";
    case 0x3c: return "RCERB";
    case 0x40: return "XCERA";
    case 0x44: return "XCERB";
    case 0x48: return "PCR";
    case MCBSP_REV: return "REV";
    case 0x80: return "RINTCLR";
    case 0x84: return "XINTCLR";
    case 0x88: return "ROVFLCLR";
    case 0x8c: return "SYSCONFIG";
    case 0x90: return "THRSH2";
    case 0x94: return "THRSH1";
    case 0xa0: return "IRQSTATUS";
    case 0xa4: return "IRQENABLE";
    case 0xa8: return "WAKEUPEN";
    case MCBSP_XCCR: return "XCCR";
    case MCBSP_RCCR: return "RCCR";
    case MCBSP_XBUFFSTAT: return "XBUFFSTAT";
    case MCBSP_RBUFFSTAT: return "RBUFFSTAT";
    case 0xbc: return "SSELCR";
    case 0xc0: return "STATUS";
    default: return NULL;
    }
}

#define MCBSP_TRACE(s, fmt, ...) \
    fprintf(stderr, "MCBSP_DEBUG: %s: " fmt "\n", \
            DEVICE(s)->id ? DEVICE(s)->id : "?", ##__VA_ARGS__)
#else
#define MCBSP_TRACE(s, fmt, ...) do { } while (0)
#endif

static void omap3_mcbsp_tx_timer_cb(void *opaque)
{
    Omap3McbspState *s = opaque;

    if (!s->tx_active) {
        return;
    }
    MCBSP_TRACE(s, "TX DRQ pulse");
    qemu_irq_pulse(s->tx_drq);
    timer_mod(s->tx_timer,
              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + MCBSP_DRQ_PERIOD_NS);
}

static void omap3_mcbsp_rx_timer_cb(void *opaque)
{
    Omap3McbspState *s = opaque;

    if (!s->rx_active) {
        return;
    }
    MCBSP_TRACE(s, "RX DRQ pulse");
    qemu_irq_pulse(s->rx_drq);
    timer_mod(s->rx_timer,
              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + MCBSP_DRQ_PERIOD_NS);
}

static uint64_t omap3_mcbsp_read(void *opaque, hwaddr addr, unsigned size)
{
    Omap3McbspState *s = opaque;
    hwaddr aligned = addr & ~3;
    uint32_t v;

    if (aligned == MCBSP_XBUFFSTAT || aligned == MCBSP_RBUFFSTAT) {
        /* Always "empty" -- see file comment: a real invariant of this
         * model never buffering anything, not a stand-in value. */
        v = MCBSP_FIFO_EMPTY;
    } else {
        v = s->regs[aligned / 4];
    }

#if MCBSP_DEBUG
    {
        const char *name = omap3_mcbsp_regname(aligned);

        MCBSP_TRACE(s, "READ  off=0x%02x (%s) size=%u -> val=0x%08x",
                   (unsigned) aligned, name ? name : "?", size, (unsigned) v);
    }
#endif

    if (size != 4) {
        v >>= (addr & 3) << 3;
    }
    return v;
}

static void omap3_mcbsp_write(void *opaque, hwaddr addr, uint64_t value,
                              unsigned size)
{
    Omap3McbspState *s = opaque;
    hwaddr aligned = addr & ~3;
    uint32_t v = value;

    if (size != 4) {
        int shift = (addr & 3) << 3;
        uint32_t mask = (size == 1 ? 0xff : 0xffff) << shift;

        v = (s->regs[aligned / 4] & ~mask) | ((v << shift) & mask);
    }

#if MCBSP_DEBUG
    {
        const char *name = omap3_mcbsp_regname(aligned);

        MCBSP_TRACE(s, "WRITE off=0x%02x (%s) size=%u <- val=0x%08x",
                   (unsigned) aligned, name ? name : "?", size, (unsigned) v);
    }
#endif

    if (aligned == MCBSP_XCCR) {
        bool enable = (v & 1) == 0;

        if (enable && !s->tx_active) {
            s->tx_active = true;
            MCBSP_TRACE(s, "TX DMA requests ENABLED (starting DRQ generator)");
            timer_mod(s->tx_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
        } else if (!enable && s->tx_active) {
            s->tx_active = false;
            MCBSP_TRACE(s, "TX DMA requests DISABLED (stopping DRQ generator)");
            timer_del(s->tx_timer);
        }
    } else if (aligned == MCBSP_RCCR) {
        bool enable = (v & 1) == 0;

        if (enable && !s->rx_active) {
            s->rx_active = true;
            MCBSP_TRACE(s, "RX DMA requests ENABLED (starting DRQ generator)");
            timer_mod(s->rx_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
        } else if (!enable && s->rx_active) {
            s->rx_active = false;
            MCBSP_TRACE(s, "RX DMA requests DISABLED (stopping DRQ generator)");
            timer_del(s->rx_timer);
        }
    }

    s->regs[aligned / 4] = v;
}

static const MemoryRegionOps omap3_mcbsp_ops = {
    .read = omap3_mcbsp_read,
    .write = omap3_mcbsp_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
    .valid = {
        /* TRM 18.6.1 caution: DRR/DXR allow 8/16/32-bit; every other
         * register is 32-bit-only. Not distinguished here -- nothing
         * decompiled so far does a sub-word access to a non-DRR/DXR
         * register, so this stays permissive rather than guessing
         * which narrower accesses should be rejected. */
        .min_access_size = 1,
        .max_access_size = 4,
    },
};

static void omap3_mcbsp_reset(DeviceState *dev)
{
    Omap3McbspState *s = OMAP3_MCBSP(dev);

    memset(s->regs, 0, sizeof(s->regs));
    /* REV_REG: real silicon reports a fixed IP revision; not read by
     * mcbsp_init (confirmed via decompile), but cheap to get right in
     * case a later-decompiled function checks it. */
    s->regs[MCBSP_REV / 4] = 0x00000040;

    s->tx_active = false;
    s->rx_active = false;
    timer_del(s->tx_timer);
    timer_del(s->rx_timer);
}

static void omap3_mcbsp_realize(DeviceState *dev, Error **errp)
{
    Omap3McbspState *s = OMAP3_MCBSP(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    sysbus_init_irq(sbd, &s->irq);
    sysbus_init_irq(sbd, &s->tx_drq);
    sysbus_init_irq(sbd, &s->rx_drq);
    s->tx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, omap3_mcbsp_tx_timer_cb, s);
    s->rx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, omap3_mcbsp_rx_timer_cb, s);
    memory_region_init_io(&s->iomem, OBJECT(dev), &omap3_mcbsp_ops, s,
                          "omap3-mcbsp", OMAP3_MCBSP_REGION_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);
}

static void omap3_mcbsp_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = omap3_mcbsp_realize;
    device_class_set_legacy_reset(dc, omap3_mcbsp_reset);
    dc->user_creatable = false;
}

static const TypeInfo omap3_mcbsp_info = {
    .name          = TYPE_OMAP3_MCBSP,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(Omap3McbspState),
    .class_init    = omap3_mcbsp_class_init,
};

static void omap3_mcbsp_register_types(void)
{
    type_register_static(&omap3_mcbsp_info);
}

type_init(omap3_mcbsp_register_types)
