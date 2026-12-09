/*
 * TI OMAP processor's Multichannel SPI emulation.
 *
 * Copyright (C) 2007-2009 Nokia Corporation
 *
 * Original code for OMAP2 by Andrzej Zaborowski <andrew@openedhand.com>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 or
 * (at your option) any later version of the License.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "hw/core/irq.h"
#include "hw/core/sysbus.h"
#include "hw/arm/omap.h"
#include "qemu/module.h"
#include "qapi/error.h"

OBJECT_DECLARE_SIMPLE_TYPE(OmapMcspiState, OMAP_MCSPI)

/* Multichannel SPI */
struct OmapMcspiState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    int chnum;

    uint32_t sysconfig;
    uint32_t systest;
    uint32_t irqst;
    uint32_t irqen;
    uint32_t wken;
    uint32_t control;

    struct omap_mcspi_ch_s {
        qemu_irq txdrq;
        qemu_irq rxdrq;
        uint32_t (*txrx)(void *opaque, uint32_t, int);
        void *opaque;

        uint32_t tx;
        uint32_t rx;

        uint32_t config;
        uint32_t status;
        uint32_t control;
    } ch[4];
};

static inline void omap_mcspi_interrupt_update(OmapMcspiState *s)
{
    qemu_set_irq(s->irq, s->irqst & s->irqen);
}

static inline void omap_mcspi_dmarequest_update(struct omap_mcspi_ch_s *ch)
{
    int tx = (ch->control & 1) &&		/* EN */
             (ch->config & (1 << 14)) &&	/* DMAW */
             (ch->status & (1 << 1)) &&	/* TXS */
             ((ch->config >> 12) & 3) != 1;	/* TRM */
    int rx = (ch->control & 1) &&		/* EN */
             (ch->config & (1 << 15)) &&	/* DMAW */
             (ch->status & (1 << 0)) &&	/* RXS */
             ((ch->config >> 12) & 3) != 2;	/* TRM */
    qemu_set_irq(ch->txdrq, tx);
    qemu_set_irq(ch->rxdrq, rx);
}

static void omap_mcspi_transfer_run(OmapMcspiState *s, int chnum, bool new_tx)
{
    struct omap_mcspi_ch_s *ch = s->ch + chnum;

    if (!(ch->control & 1))				/* EN */
        return;
    if ((ch->status & (1 << 0)) &&			/* RXS */
                    ((ch->config >> 12) & 3) != 2 &&	/* TRM */
                    !(ch->config & (1 << 19)))		/* TURBO */
        goto intr_update;
    if ((ch->status & (1 << 1)) &&			/* TXS */
                    ((ch->config >> 12) & 3) != 1)	/* TRM */
        goto intr_update;

    if (!(s->control & 1) ||				/* SINGLE */
                    (ch->config & (1 << 20)) ||		/* FORCE */
                    ch->txrx) {
        /*
         * The real spi-omap3530.so driver (confirmed by direct
         * instrumentation, 2026-12-06 -- see
         * investigations/qnx-panasonic-emulation/LOG.md) runs its
         * polled byte-at-a-time transfers with SINGLE=1 and FORCE
         * permanently 0 -- a combination the TRM (SPRUGR0C
         * §16.5.2.5/16.5.2.5.2) doesn't document as a "no transfer"
         * case; it only describes SINGLE=0 (automatic CS) and
         * SINGLE=1+FORCE=1 ("Force spim_csx Mode") as the two normal
         * master-mode behaviors. The original SINGLE/FORCE gate here
         * (inherited from upstream QEMU) silently dropped every one
         * of that driver's real transfers rather than erroring, since
         * no device had ever attached a txrx peer before
         * hw/ccr/v850/v850fake.c -- `ch->txrx` was always NULL and the
         * gate's effect on this branch was moot. Unconditionally
         * entering here when a peer is attached only changes behavior
         * for that new path; it changes nothing for any existing
         * (peerless) channel.
         *
         * `new_tx` additionally requires that *this specific call*
         * was triggered by a fresh MCSPI_TX write, not merely a
         * CHCTRL enable-edge (the driver enables the channel once,
         * with no TX data yet written, before its real per-byte TX
         * loop starts -- without this check that bare enable-edge
         * fires the peer once with a stale/zero tx value, consuming
         * one phantom byte and permanently misaligning every real
         * frame by one position) or a bare MCSPI_RX read (the
         * driver's real RX read-back loop reads that register
         * back-to-back with no new TX in between; without this check
         * each of those reads would *also* re-fire the peer with
         * whatever stale tx byte was last written, well past the
         * real 140-byte frame boundary).
         */
        if (ch->txrx && new_tx)
            ch->rx = ch->txrx(ch->opaque, ch->tx,	/* WL */
                            1 + (0x1f & (ch->config >> 7)));
    }

    ch->tx = 0;
    ch->status |= 1 << 2;				/* EOT */
    ch->status |= 1 << 1;				/* TXS */
    if (((ch->config >> 12) & 3) != 2)			/* TRM */
        ch->status |= 1 << 0;				/* RXS */

intr_update:
    if ((ch->status & (1 << 0)) &&			/* RXS */
                    ((ch->config >> 12) & 3) != 2 &&	/* TRM */
                    !(ch->config & (1 << 19)))		/* TURBO */
        s->irqst |= 1 << (2 + 4 * chnum);		/* RX_FULL */
    if ((ch->status & (1 << 1)) &&			/* TXS */
                    ((ch->config >> 12) & 3) != 1)	/* TRM */
        s->irqst |= 1 << (0 + 4 * chnum);		/* TX_EMPTY */
    omap_mcspi_interrupt_update(s);
    omap_mcspi_dmarequest_update(ch);
}

static void omap_mcspi_reset(DeviceState *dev)
{
    OmapMcspiState *s = OMAP_MCSPI(dev);
    int ch;

    /*
     * Real silicon's post-reset MCSPI_SYSCONFIG reads back with
     * AUTOIDLE (bit 0) already set, not 0 -- confirmed against the
     * AM35x TRM (SPRUGR0C) MCSPI_SYSCONFIG register description and
     * the real spi-omap3530.so driver (QNX/GM_Volt_22222221), whose
     * omap3530_init() writes SOFTRESET then busy-waits forever on
     * exactly this bit being 1. See
     * investigations/qnx-panasonic-emulation/LOG.md, 2026-12-03.
     */
    s->sysconfig = 1;
    s->systest = 0;
    s->irqst = 0;
    s->irqen = 0;
    s->wken = 0;
    s->control = 4;

    for (ch = 0; ch < 4; ch ++) {
        s->ch[ch].config = 0x060000;
        s->ch[ch].status = 2;				/* TXS */
        s->ch[ch].control = 0;

        omap_mcspi_dmarequest_update(s->ch + ch);
    }

    omap_mcspi_interrupt_update(s);
}

static uint64_t omap_mcspi_read_aligned(OmapMcspiState *s, hwaddr addr)
{
    int ch = 0;
    uint32_t ret;

    switch (addr) {
    case 0x00:	/* MCSPI_REVISION */
        return 0x91;

    case 0x10:	/* MCSPI_SYSCONFIG */
        return s->sysconfig;

    case 0x14:	/* MCSPI_SYSSTATUS */
        return 1;					/* RESETDONE */

    case 0x18:	/* MCSPI_IRQSTATUS */
        return s->irqst;

    case 0x1c:	/* MCSPI_IRQENABLE */
        return s->irqen;

    case 0x20:	/* MCSPI_WAKEUPENABLE */
        return s->wken;

    case 0x24:	/* MCSPI_SYST */
        return s->systest;

    case 0x28:	/* MCSPI_MODULCTRL */
        return s->control;

    case 0x68: ch ++;
        /* fall through */
    case 0x54: ch ++;
        /* fall through */
    case 0x40: ch ++;
        /* fall through */
    case 0x2c:	/* MCSPI_CHCONF */
        return s->ch[ch].config;

    case 0x6c: ch ++;
        /* fall through */
    case 0x58: ch ++;
        /* fall through */
    case 0x44: ch ++;
        /* fall through */
    case 0x30:	/* MCSPI_CHSTAT */
        return s->ch[ch].status;

    case 0x70: ch ++;
        /* fall through */
    case 0x5c: ch ++;
        /* fall through */
    case 0x48: ch ++;
        /* fall through */
    case 0x34:	/* MCSPI_CHCTRL */
        return s->ch[ch].control;

    case 0x74: ch ++;
        /* fall through */
    case 0x60: ch ++;
        /* fall through */
    case 0x4c: ch ++;
        /* fall through */
    case 0x38:	/* MCSPI_TX */
        return s->ch[ch].tx;

    case 0x78: ch ++;
        /* fall through */
    case 0x64: ch ++;
        /* fall through */
    case 0x50: ch ++;
        /* fall through */
    case 0x3c:	/* MCSPI_RX */
        s->ch[ch].status &= ~(1 << 0);			/* RXS */
        ret = s->ch[ch].rx;
        omap_mcspi_transfer_run(s, ch, false);
        return ret;
    }

    OMAP_BAD_REG(addr);
    return 0;
}

static uint64_t omap_mcspi_read(void *opaque, hwaddr addr, unsigned size)
{
    OmapMcspiState *s = opaque;

    if (size != 4) {
        /*
         * Sub-word access: synthesize it from the aligned 32-bit
         * register instead of omap_badwidth_read32(), which would
         * re-read via the global address_space_memory using `addr`
         * as if it were an absolute physical address -- but `addr`
         * here is this device's own region-relative offset. Same bug
         * class fixed in hw/gpio/omap_gpio.c and hw/char/omap_uart.c,
         * see investigations/qnx-panasonic-emulation/LOG.md,
         * 2026-12-03.
         */
        return omap_mcspi_read_aligned(s, addr & ~3) >> ((addr & 3) << 3);
    }

    return omap_mcspi_read_aligned(s, addr);
}

static void omap_mcspi_write(void *opaque, hwaddr addr,
                             uint64_t value, unsigned size)
{
    OmapMcspiState *s = opaque;
    int ch = 0;

    if (size != 4) {
        hwaddr aligned = addr & ~3;
        int shift = (addr & 3) << 3;
        uint32_t cur = omap_mcspi_read_aligned(s, aligned);
        uint32_t mask = (size == 1 ? 0xff : 0xffff) << shift;

        omap_mcspi_write(opaque, aligned,
                        (cur & ~mask) | ((value << shift) & mask), 4);
        return;
    }

    switch (addr) {
    case 0x00:	/* MCSPI_REVISION */
    case 0x14:	/* MCSPI_SYSSTATUS */
    case 0x30:	/* MCSPI_CHSTAT0 */
    case 0x3c:	/* MCSPI_RX0 */
    case 0x44:	/* MCSPI_CHSTAT1 */
    case 0x50:	/* MCSPI_RX1 */
    case 0x58:	/* MCSPI_CHSTAT2 */
    case 0x64:	/* MCSPI_RX2 */
    case 0x6c:	/* MCSPI_CHSTAT3 */
    case 0x78:	/* MCSPI_RX3 */
        OMAP_RO_REG(addr);
        return;

    case 0x10:	/* MCSPI_SYSCONFIG */
        if (value & (1 << 1))				/* SOFTRESET */
            omap_mcspi_reset(DEVICE(s));
        s->sysconfig = value & 0x31d;
        break;

    case 0x18:	/* MCSPI_IRQSTATUS */
        if (!((s->control & (1 << 3)) && (s->systest & (1 << 11)))) {
            s->irqst &= ~value;
            omap_mcspi_interrupt_update(s);
        }
        break;

    case 0x1c:	/* MCSPI_IRQENABLE */
        s->irqen = value & 0x1777f;
        omap_mcspi_interrupt_update(s);
        break;

    case 0x20:	/* MCSPI_WAKEUPENABLE */
        s->wken = value & 1;
        break;

    case 0x24:	/* MCSPI_SYST */
        if (s->control & (1 << 3))			/* SYSTEM_TEST */
            if (value & (1 << 11)) {			/* SSB */
                s->irqst |= 0x1777f;
                omap_mcspi_interrupt_update(s);
            }
        s->systest = value & 0xfff;
        break;

    case 0x28:	/* MCSPI_MODULCTRL */
        if (value & (1 << 3))				/* SYSTEM_TEST */
            if (s->systest & (1 << 11)) {		/* SSB */
                s->irqst |= 0x1777f;
                omap_mcspi_interrupt_update(s);
            }
        s->control = value & 0xf;
        break;

    case 0x68: ch ++;
        /* fall through */
    case 0x54: ch ++;
        /* fall through */
    case 0x40: ch ++;
        /* fall through */
    case 0x2c:	/* MCSPI_CHCONF */
        if ((value ^ s->ch[ch].config) & (3 << 14))	/* DMAR | DMAW */
            omap_mcspi_dmarequest_update(s->ch + ch);
        if (((value >> 12) & 3) == 3) { /* TRM */
            qemu_log_mask(LOG_GUEST_ERROR, "%s: invalid TRM value (3)\n",
                          __func__);
        }
        if (((value >> 7) & 0x1f) < 3) { /* WL */
            qemu_log_mask(LOG_GUEST_ERROR,
                          "%s: invalid WL value (%" PRIx64 ")\n",
                          __func__, (value >> 7) & 0x1f);
        }
        s->ch[ch].config = value & 0x7fffff;
        break;

    case 0x70: ch ++;
        /* fall through */
    case 0x5c: ch ++;
        /* fall through */
    case 0x48: ch ++;
        /* fall through */
    case 0x34:	/* MCSPI_CHCTRL */
        if (value & ~s->ch[ch].control & 1) {		/* EN */
            s->ch[ch].control |= 1;
            omap_mcspi_transfer_run(s, ch, false);
        } else
            s->ch[ch].control = value & 1;
        break;

    case 0x74: ch ++;
        /* fall through */
    case 0x60: ch ++;
        /* fall through */
    case 0x4c: ch ++;
        /* fall through */
    case 0x38:	/* MCSPI_TX */
        s->ch[ch].tx = value;
        s->ch[ch].status &= ~(1 << 1);			/* TXS */
        omap_mcspi_transfer_run(s, ch, true);
        break;

    default:
        OMAP_BAD_REG(addr);
        return;
    }
}

static const MemoryRegionOps omap_mcspi_ops = {
    .read = omap_mcspi_read,
    .write = omap_mcspi_write,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .endianness = DEVICE_NATIVE_ENDIAN,
};

static void omap_mcspi_realize(DeviceState *dev, Error **errp)
{
    OmapMcspiState *s = OMAP_MCSPI(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);
    int i;

    s->chnum = 4;
    sysbus_init_irq(sbd, &s->irq);
    /*
     * Per-channel DMA trigger outputs (sysbus IRQ indices 1..8):
     * board code connects whichever of these exist on the real
     * physical instance (MCSPI1 has 4 channels, MCSPI2/3 have 2,
     * MCSPI4 has 1) to the real SDMA engine via omap3_sdma_drq();
     * any left unconnected are safe no-ops (qemu_set_irq on an
     * unconnected sysbus IRQ output).
     */
    for (i = 0; i < 4; i++) {
        sysbus_init_irq(sbd, &s->ch[i].txdrq);
        sysbus_init_irq(sbd, &s->ch[i].rxdrq);
    }
    memory_region_init_io(&s->iomem, OBJECT(s), &omap_mcspi_ops, s,
                          "omap.mcspi", 0x1000);
    sysbus_init_mmio(sbd, &s->iomem);
}

/*
 * Direct FIFO accessors for omap3_sdma's use (see
 * hw/dma/omap_dma4.c's Omap3SDMAState::fifo_map comment) -- unlike
 * MMC's single FIFO register, McSPI has one TX/RX register pair per
 * channel, so the channel is recovered from the (page-relative-safe)
 * address instead of being implicit.
 */
uint32_t omap_mcspi_fifo_read(DeviceState *dev, hwaddr addr)
{
    OmapMcspiState *s = OMAP_MCSPI(dev);

    return omap_mcspi_read(s, addr & 0xfff, 4);
}

void omap_mcspi_fifo_write(DeviceState *dev, hwaddr addr, uint32_t value)
{
    OmapMcspiState *s = OMAP_MCSPI(dev);

    omap_mcspi_write(s, addr & 0xfff, value, 4);
}

void omap_mcspi_attach(DeviceState *dev, int chnum,
                        uint32_t (*txrx)(void *opaque, uint32_t val, int bits),
                        void *opaque)
{
    OmapMcspiState *s = OMAP_MCSPI(dev);

    assert(chnum >= 0 && chnum < 4);
    s->ch[chnum].txrx = txrx;
    s->ch[chnum].opaque = opaque;
}

static void omap_mcspi_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = omap_mcspi_realize;
    device_class_set_legacy_reset(dc, omap_mcspi_reset);
    dc->user_creatable = false;
}

static const TypeInfo omap_mcspi_info = {
    .name          = TYPE_OMAP_MCSPI,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(OmapMcspiState),
    .class_init    = omap_mcspi_class_init,
};

static void omap_spi_register_types(void)
{
    type_register_static(&omap_mcspi_info);
}

type_init(omap_spi_register_types)
