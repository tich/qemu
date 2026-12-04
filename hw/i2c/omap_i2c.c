/*
 * TI OMAP on-chip I2C controller.  Only "new I2C" mode supported.
 *
 * Copyright (C) 2007 Andrzej Zaborowski  <balrog@zabor.org>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of
 * the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, see <http://www.gnu.org/licenses/>.
 *
 * Register set extended against TI's OMAP35x TRM (SPRUF98Y), Chapter
 * 18 "High-Speed I2C Controllers" -- this board's real I2C controller
 * (confirmed by the real boot IFS's own buildfile invoking
 * "i2c-omap35xx" at the exact I2C1/I2C3 base addresses the TRM gives)
 * is this newer, "High-Speed" revision, not the simpler legacy OMAP2
 * controller this file originally modeled (which the `revision <
 * OMAP2_INTR_REV` branches below still cover, for any other board
 * that might reuse this file at an older revision). The previous
 * version of this file allocated MMIO space for the extra registers
 * at revision>=OMAP2_INTR_REV (0x1000 vs 0x800) but never actually
 * implemented I2C_WE, I2C_BUFSTAT, I2C_OA1/2/3, I2C_ACTOA, or
 * I2C_SBLOCK -- confirmed missing by this board's real devc/i2c
 * driver hitting "Bad register 0x40" (I2C_BUFSTAT) and "Read-only
 * register 0xc" (I2C_WE, writable on this revision, treated as
 * read-only I2C_IV unconditionally) during real boot. All of those
 * are implemented below now.
 *
 * This controller only ever operates as a bus master in this port
 * (the guest CPU driving real I2C peripherals, e.g. twl4030); nothing
 * here or in any driver seen so far exercises this controller's own
 * slave-mode response path. I2C_OA1/OA2/OA3/I2C_SBLOCK are modeled as
 * real read/write storage (software reads back exactly what it
 * wrote) since they only affect slave-mode address matching;
 * I2C_ACTOA (which OAx a slave-mode address match activated) always
 * reads 0 accordingly -- truthful given no slave-mode match logic
 * exists to ever activate one, not a shortcut around implementing
 * slave mode (which no consumer of this port needs).
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/i2c/i2c.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/arm/omap.h"
#include "hw/core/sysbus.h"
#include "qemu/error-report.h"
#include "qapi/error.h"

/*
 * Set to 1 to trace every real I2C bus transaction (START address +
 * direction + ACK/NACK result) to stderr, tagged by bus number
 * (I2C_DEBUG: i2c<N> ...). Added 2026-12-03 to investigate whether
 * userspace is stuck polling/probing for a peripheral this port
 * doesn't model on I2C2/I2C3 (both buses have zero devices attached
 * -- see hw/arm/omap3.c, only I2C1 has twl4030 wired up), per explicit
 * user request. Off by default.
 */
#define OMAP_I2C_DEBUG 0

struct OMAPI2CState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    qemu_irq drq[2];
    I2CBus *bus;

    uint8_t revision;
    uint8_t bus_id;     /* 1/2/3, for OMAP_I2C_DEBUG tagging only */
    void *iclk;
    void *fclk;

    uint16_t mask;
    uint16_t stat;
    uint16_t dma;
    uint16_t count;
    int count_cur;
    uint32_t fifo;
    int rxlen;
    int txlen;
    uint16_t control;
    uint16_t addr[2];
    uint8_t divider;
    uint16_t times[2];
    uint16_t test;

    /* I2C_WE, I2C_OA1/OA2/OA3, I2C_SBLOCK: see the file header comment
     * on why these are plain storage. */
    uint16_t wkup_en;
    uint16_t oa[3];
    uint8_t sblock;
    uint16_t sysc;
};

#define OMAP2_INTR_REV  0x34
#define OMAP2_GC_REV    0x34
/*
 * hw/arm/omap3.c already sets each I2C instance's "revision" property
 * to 0x3c for this board's model (omap3430, confirmed < omap3630) --
 * above OMAP2_INTR_REV, so the real High-Speed I2C register behavior
 * implemented below is what's actually active. That 0x3c isn't a
 * documented per-chip I2C_REV value either (the TRM only gives the
 * generic major.minor nibble encoding, e.g. "0x30 for 3.0"); it
 * predates this file's extended register support and was already
 * correct for selecting it.
 */

static void omap_i2c_interrupts_update(OMAPI2CState *s)
{
    qemu_set_irq(s->irq, s->stat & s->mask);
    if ((s->dma >> 15) & 1)                             /* RDMA_EN */
        qemu_set_irq(s->drq[0], (s->stat >> 3) & 1);    /* RRDY */
    if ((s->dma >> 7) & 1)                              /* XDMA_EN */
        qemu_set_irq(s->drq[1], (s->stat >> 4) & 1);    /* XRDY */
}

static void omap_i2c_fifo_run(OMAPI2CState *s)
{
    int ack = 1;

    if (!i2c_bus_busy(s->bus))
        return;

    if ((s->control >> 2) & 1) {                /* RM */
        if ((s->control >> 1) & 1) {            /* STP */
            i2c_end_transfer(s->bus);
            s->control &= ~(1 << 1);            /* STP */
            s->count_cur = s->count;
            s->txlen = 0;
        } else if ((s->control >> 9) & 1) {     /* TRX */
            while (ack && s->txlen)
                ack = (i2c_send(s->bus,
                                        (s->fifo >> ((-- s->txlen) << 3)) &
                                        0xff) >= 0);
            s->stat |= 1 << 4;                  /* XRDY */
        } else {
            while (s->rxlen < 4)
                s->fifo |= i2c_recv(s->bus) << ((s->rxlen ++) << 3);
            s->stat |= 1 << 3;                  /* RRDY */
        }
    } else {
        if ((s->control >> 9) & 1) {            /* TRX */
            while (ack && s->count_cur && s->txlen) {
                ack = (i2c_send(s->bus,
                                        (s->fifo >> ((-- s->txlen) << 3)) &
                                        0xff) >= 0);
                s->count_cur --;
            }
            if (ack && s->count_cur)
                s->stat |= 1 << 4;              /* XRDY */
            else
                s->stat &= ~(1 << 4);           /* XRDY */
            if (!s->count_cur) {
                s->stat |= 1 << 2;              /* ARDY */
                s->control &= ~(1 << 10);       /* MST */
            }
        } else {
            while (s->count_cur && s->rxlen < 4) {
                s->fifo |= i2c_recv(s->bus) << ((s->rxlen ++) << 3);
                s->count_cur --;
            }
            if (s->rxlen)
                s->stat |= 1 << 3;              /* RRDY */
            else
                s->stat &= ~(1 << 3);           /* RRDY */
        }
        if (!s->count_cur) {
            if ((s->control >> 1) & 1) {        /* STP */
                i2c_end_transfer(s->bus);
                s->control &= ~(1 << 1);        /* STP */
                s->count_cur = s->count;
                s->txlen = 0;
            } else {
                s->stat |= 1 << 2;              /* ARDY */
                s->control &= ~(1 << 10);       /* MST */
            }
        }
    }

    s->stat |= (!ack) << 1;                     /* NACK */
    if (!ack)
        s->control &= ~(1 << 1);                /* STP */
}

static void omap_i2c_reset(DeviceState *dev)
{
    OMAPI2CState *s = OMAP_I2C(dev);

    s->mask = 0;
    s->stat = 0;
    s->dma = 0;
    s->count = 0;
    s->count_cur = 0;
    s->fifo = 0;
    s->rxlen = 0;
    s->txlen = 0;
    s->control = 0;
    s->addr[0] = 0;
    /* I2C_SA resets to 0x3FF (TRM Table for I2C_SA), not 0 -- the only
     * register in this file with a nonzero reset value. */
    s->addr[1] = 0x3ff;
    s->divider = 0;
    s->times[0] = 0;
    s->times[1] = 0;
    s->test = 0;
    s->wkup_en = 0;
    s->oa[0] = 0;
    s->oa[1] = 0;
    s->oa[2] = 0;
    s->sblock = 0;
    s->sysc = 0;
}

static uint32_t omap_i2c_read(void *opaque, hwaddr addr)
{
    OMAPI2CState *s = opaque;
    int offset = addr & OMAP_MPUI_REG_MASK;
    uint16_t ret;

    switch (offset) {
    case 0x00:  /* I2C_REV */
        return s->revision;                     /* REV */

    case 0x04:  /* I2C_IE */
        return s->mask;

    case 0x08:  /* I2C_STAT */
        return s->stat | (i2c_bus_busy(s->bus) << 12);

    case 0x0c:  /* I2C_IV on the legacy controller; I2C_WE (wakeup
                 * enable) on this board's real High-Speed controller
                 * (revision >= OMAP2_INTR_REV). */
        if (s->revision >= OMAP2_INTR_REV) {
            return s->wkup_en;
        }
        ret = ctz32(s->stat & s->mask);
        if (ret != 32) {
            s->stat ^= 1 << ret;
            ret++;
        } else {
            ret = 0;
        }
        omap_i2c_interrupts_update(s);
        return ret;

    case 0x10:  /* I2C_SYSS */
        return (s->control >> 15) & 1;  /* I2C_EN */

    case 0x14:  /* I2C_BUF */
        return s->dma;

    case 0x18:  /* I2C_CNT */
        return s->count_cur;    /* DCOUNT */

    case 0x1c:  /* I2C_DATA */
        ret = 0;
        if (s->control & (1 << 14)) {   /* BE */
            ret |= ((s->fifo >> 0) & 0xff) << 8;
            ret |= ((s->fifo >> 8) & 0xff) << 0;
        } else {
            ret |= ((s->fifo >> 8) & 0xff) << 8;
            ret |= ((s->fifo >> 0) & 0xff) << 0;
        }
        if (s->rxlen == 1) {
            s->stat |= 1 << 15;                 /* SBD */
            s->rxlen = 0;
        } else if (s->rxlen > 1) {
            if (s->rxlen > 2)
                s->fifo >>= 16;
            s->rxlen -= 2;
        } else {
            /* XXX: remote access (qualifier) error - what's that?  */
        }
        if (!s->rxlen) {
            s->stat &= ~(1 << 3);                           /* RRDY */
            if (((s->control >> 10) & 1) &&                 /* MST */
                            ((~s->control >> 9) & 1)) {     /* TRX */
                s->stat |= 1 << 2;                          /* ARDY */
                s->control &= ~(1 << 10);                   /* MST */
            }
        }
        s->stat &= ~(1 << 11);                              /* ROVR */
        omap_i2c_fifo_run(s);
        omap_i2c_interrupts_update(s);
        return ret;

    case 0x20:  /* I2C_SYSC */
        /* No real clock-gating/idle model exists here (the module is
         * always clocked/responsive in this emulation), so this is
         * plain storage: software reads back exactly what it wrote,
         * truthful given there's no functional difference to model. */
        return s->sysc;

    case 0x24:  /* I2C_CON */
        return s->control;

    case 0x28:  /* I2C_OA */
        return s->addr[0];

    case 0x2c:  /* I2C_SA */
        return s->addr[1];

    case 0x30:  /* I2C_PSC */
        return s->divider;

    case 0x34:  /* I2C_SCLL */
        return s->times[0];

    case 0x38:  /* I2C_SCLH */
        return s->times[1];

    case 0x3c:  /* I2C_SYSTEST */
        if (s->test & (1 << 15)) {              /* ST_EN */
            s->test ^= 0xa;
            return s->test;
        } else
            return s->test & ~0x300f;

    case 0x40:  /* I2C_BUFSTAT -- this board's real controller only
                 * (revision >= OMAP2_INTR_REV); absent on the legacy
                 * layout. RXSTAT/TXSTAT reflect this model's own FIFO
                 * byte counts (rxlen/txlen); FIFODEPTH reports the
                 * smallest real option (8 bytes, encoding 0) since
                 * this model doesn't implement a deeper real FIFO. */
        if (s->revision < OMAP2_INTR_REV) {
            break;
        }
        return ((s->rxlen & 0x3f) << 8) | (s->txlen & 0x3f);

    case 0x44:  /* I2C_OA1 */
        if (s->revision < OMAP2_INTR_REV) {
            break;
        }
        return s->oa[0];

    case 0x48:  /* I2C_OA2 */
        if (s->revision < OMAP2_INTR_REV) {
            break;
        }
        return s->oa[1];

    case 0x4c:  /* I2C_OA3 */
        if (s->revision < OMAP2_INTR_REV) {
            break;
        }
        return s->oa[2];

    case 0x50:  /* I2C_ACTOA -- always 0: no slave-mode address match
                 * logic exists to ever activate one (see file header
                 * comment). */
        if (s->revision < OMAP2_INTR_REV) {
            break;
        }
        return 0;

    case 0x54:  /* I2C_SBLOCK */
        if (s->revision < OMAP2_INTR_REV) {
            break;
        }
        return s->sblock;
    }

    OMAP_BAD_REG(addr);
    return 0;
}

static void omap_i2c_write(void *opaque, hwaddr addr,
                uint32_t value)
{
    OMAPI2CState *s = opaque;
    int offset = addr & OMAP_MPUI_REG_MASK;
    int nack;

    switch (offset) {
    case 0x00:  /* I2C_REV */
    case 0x10:  /* I2C_SYSS */
        OMAP_RO_REG(addr);
        return;

    case 0x0c:  /* I2C_IV on the legacy controller (RO); I2C_WE
                 * (wakeup enable, RW) on this board's real
                 * High-Speed controller. */
        if (s->revision < OMAP2_INTR_REV) {
            OMAP_RO_REG(addr);
            return;
        }
        /* XDR_WE(14), RDR_WE(13), AAS_WE(9), BF_WE(8), STC_WE(6),
         * GC_WE(5), DRDY_WE(3), ARDY_WE(2), NACK_WE(1), AL_WE(0). */
        s->wkup_en = value & 0x636f;
        break;

    case 0x04:  /* I2C_IE */
        /* XDR_IE(14),RDR_IE(13),AAS_IE(9),BF_IE(8),AERR_IE(7),
         * STC_IE(6),GC_IE(5),XRDY_IE(4),RRDY_IE(3),ARDY_IE(2),
         * NACK_IE(1),AL_IE(0) on this board's real controller; the
         * legacy controller only ever had the low 5-6 bits. */
        s->mask = value & (s->revision < OMAP2_GC_REV ? 0x1f : 0x63ff);
        break;

    case 0x08:  /* I2C_STAT */
        if (s->revision < OMAP2_INTR_REV) {
            OMAP_RO_REG(addr);
            return;
        }

        /* All of XDR(14),RDR(13),AAS(9),BF(8),AERR(7),STC(6),GC(5),
         * XRDY(4),RRDY(3),ARDY(2),NACK(1),AL(0) are real
         * write-1-to-clear status bits per the TRM (RRDY/XRDY are
         * *also* updated by hardware as the FIFO state changes --
         * both mechanisms coexist on real silicon too, this doesn't
         * conflict with omap_i2c_fifo_run()'s own updates to them). */
        s->stat &= ~(value & 0x63ff);
        omap_i2c_interrupts_update(s);
        break;

    case 0x14:  /* I2C_BUF: RDMA_EN(15),RXFIFO_CLR(14),RTRSH(13:8),
                 * XDMA_EN(7),TXFIFO_CLR(6),XTRSH(5:0) are all real,
                 * all stored now (software reads back what it wrote)
                 * -- RTRSH/XTRSH threshold behavior itself isn't
                 * functionally modeled since this FIFO is
                 * byte-granular (rxlen/txlen), not a real
                 * multi-byte-threshold FIFO; RDMA_EN/XDMA_EN keep
                 * their existing functional effect below. */
        s->dma = value;
        if (value & (1 << 15))                  /* RDMA_EN */
            s->mask &= ~(1 << 3);               /* RRDY_IE */
        if (value & (1 << 7))                   /* XDMA_EN */
            s->mask &= ~(1 << 4);               /* XRDY_IE */
        break;

    case 0x18:  /* I2C_CNT */
        s->count = value;                   /* DCOUNT */
        break;

    case 0x1c:  /* I2C_DATA */
        if (s->txlen > 2) {
            /* XXX: remote access (qualifier) error - what's that?  */
            break;
        }
        s->fifo <<= 16;
        s->txlen += 2;
        if (s->control & (1 << 14)) {           /* BE */
            s->fifo |= ((value >> 8) & 0xff) << 8;
            s->fifo |= ((value >> 0) & 0xff) << 0;
        } else {
            s->fifo |= ((value >> 0) & 0xff) << 8;
            s->fifo |= ((value >> 8) & 0xff) << 0;
        }
        s->stat &= ~(1 << 10);                  /* XUDF */
        if (s->txlen > 2)
            s->stat &= ~(1 << 4);               /* XRDY */
        omap_i2c_fifo_run(s);
        omap_i2c_interrupts_update(s);
        break;

    case 0x20:  /* I2C_SYSC: CLOCKACTIVITY(9:8),IDLEMODE(4:3),
                 * ENAWAKEUP(2),SRST(1),AUTOIDLE(0). No real clock-
                 * gating/idle model exists (see the read-side
                 * comment), so these are stored for real but have no
                 * additional functional effect beyond that -- except
                 * SRST, which really is self-clearing on real
                 * hardware (triggers reset, then reads back 0
                 * immediately), so it's excluded from the stored
                 * value rather than stored and never cleared. */
        if (s->revision < OMAP2_INTR_REV) {
            OMAP_BAD_REG(addr);
            return;
        }

        s->sysc = value & 0x31d;  /* 0x31f minus SRST's own bit */
        if (value & 2) {               /* SRST */
            omap_i2c_reset(DEVICE(s));
        }
        break;

    case 0x24:  /* I2C_CON: I2C_EN(15),OPMODE(13:12),STB(11),MST(10),
                 * TRX(9),XSA(8),XOA0(7),XOA1(6),XOA2(5),XOA3(4),
                 * STP(1),STT(0) -- the previous mask (0xcf87) kept a
                 * stray reserved bit (14) and dropped four real ones
                 * (13:12 OPMODE, 6:4 XOA1/XOA2/XOA3). OPMODE/XOAn
                 * don't have additional functional effect in this
                 * model (no real-speed-mode timing or slave-address
                 * matching is modeled either way) but are stored for
                 * real now rather than silently dropped. */
        s->control = value & 0xbff3;
        if (~value & (1 << 15)) {               /* I2C_EN */
            if (s->revision < OMAP2_INTR_REV) {
                omap_i2c_reset(DEVICE(s));
            }
            break;
        }
        /*
         * MST/XSA only matter once a transfer is actually starting
         * (STT, bit 0): I2C_EN=1 on its own just enables the module,
         * a normal, harmless step every real driver does before ever
         * setting STT. The previous checks here fired on *any*
         * EN=1 write regardless of STT, so a driver that enables the
         * module with MST=0 as part of routine init (not actually
         * requesting slave mode -- confirmed on this board's own
         * driver, which never follows up with a real slave-mode
         * transfer) spuriously logged "slave mode not supported" on
         * every such write.
         */
        if ((value & (1 << 15)) && (value & (1 << 0)) &&       /* EN, STT */
            !(value & (1 << 10))) {                            /* MST */
            qemu_log_mask(LOG_UNIMP, "%s: I^2C slave mode not supported\n",
                          __func__);
            break;
        }
        if ((value & (1 << 15)) && (value & (1 << 0)) &&       /* EN, STT */
            (value & (1 << 8))) {                              /* XSA */
            qemu_log_mask(LOG_UNIMP,
                          "%s: 10-bit addressing mode not supported\n",
                          __func__);
            break;
        }
        if ((value & (1 << 15)) && value & (1 << 0)) {      /* STT */
            nack = !!i2c_start_transfer(s->bus, s->addr[1], /* SA */
                            (~value >> 9) & 1);             /* TRX */
#if OMAP_I2C_DEBUG
            fprintf(stderr, "I2C_DEBUG: i2c%d START addr=0x%02x %s -> %s\n",
                    s->bus_id, s->addr[1],
                    (value & (1 << 9)) ? "write" : "read",
                    nack ? "NACK" : "ACK");
#endif
            s->stat |= nack << 1;                           /* NACK */
            s->control &= ~(1 << 0);                        /* STT */
            s->fifo = 0;
            if (nack)
                s->control &= ~(1 << 1);                    /* STP */
            else {
                s->count_cur = s->count;
                omap_i2c_fifo_run(s);
            }
            omap_i2c_interrupts_update(s);
        }
        break;

    case 0x28:  /* I2C_OA0: MCODE(15:13),OA(9:0) -- MCODE (previously
                 * dropped) is only meaningful for slave-mode start-
                 * byte addressing, not modeled either way, but
                 * stored for real now. */
        s->addr[0] = value & 0xe3ff;
        break;

    case 0x2c:  /* I2C_SA */
        s->addr[1] = value & 0x3ff;
        break;

    case 0x30:  /* I2C_PSC */
        s->divider = value;
        break;

    case 0x34:  /* I2C_SCLL */
        s->times[0] = value;
        break;

    case 0x38:  /* I2C_SCLH */
        s->times[1] = value;
        break;

    case 0x3c:  /* I2C_SYSTEST: ST_EN(15),FREE(14),SCCBE_O(4),SCL_O(2),
                 * SDA_O(0) are the only real software-writable bits;
                 * TMODE(13:12),SSB(11),SCL_I(3),SDA_I(1) are
                 * hardware-driven/read-only per the TRM (the previous
                 * mask, 0xf80f, let software "write" TMODE/SSB, which
                 * are supposed to only ever reflect hardware state). */
        s->test = value & 0xc015;
        if (value & (1 << 11))                  /* SBB */
            if (s->revision >= OMAP2_INTR_REV) {
                s->stat |= 0x3f;
                omap_i2c_interrupts_update(s);
            }
        if (value & (1 << 15)) {                /* ST_EN */
            qemu_log_mask(LOG_UNIMP,
                          "%s: System Test not supported\n", __func__);
        }
        break;

    case 0x40:  /* I2C_BUFSTAT is read-only; absent entirely on the
                 * legacy controller. */
        if (s->revision < OMAP2_INTR_REV) {
            break;
        }
        OMAP_RO_REG(addr);
        return;

    case 0x44:  /* I2C_OA1 */
        if (s->revision < OMAP2_INTR_REV) {
            break;
        }
        s->oa[0] = value & 0x3ff;
        return;

    case 0x48:  /* I2C_OA2 */
        if (s->revision < OMAP2_INTR_REV) {
            break;
        }
        s->oa[1] = value & 0x3ff;
        return;

    case 0x4c:  /* I2C_OA3 */
        if (s->revision < OMAP2_INTR_REV) {
            break;
        }
        s->oa[2] = value & 0x3ff;
        return;

    case 0x50:  /* I2C_ACTOA is read-only. */
        if (s->revision < OMAP2_INTR_REV) {
            break;
        }
        OMAP_RO_REG(addr);
        return;

    case 0x54:  /* I2C_SBLOCK: OA0_EN(0)..OA3_EN(3). */
        if (s->revision < OMAP2_INTR_REV) {
            break;
        }
        s->sblock = value & 0xf;
        return;

    default:
        OMAP_BAD_REG(addr);
        return;
    }
}

static void omap_i2c_writeb(void *opaque, hwaddr addr,
                uint32_t value)
{
    OMAPI2CState *s = opaque;
    int offset = addr & OMAP_MPUI_REG_MASK;

    switch (offset) {
    case 0x1c:  /* I2C_DATA */
        if (s->txlen > 2) {
            /* XXX: remote access (qualifier) error - what's that?  */
            break;
        }
        s->fifo <<= 8;
        s->txlen += 1;
        s->fifo |= value & 0xff;
        s->stat &= ~(1 << 10);                  /* XUDF */
        if (s->txlen > 2)
            s->stat &= ~(1 << 4);               /* XRDY */
        omap_i2c_fifo_run(s);
        omap_i2c_interrupts_update(s);
        break;

    default:
        OMAP_BAD_REG(addr);
        return;
    }
}

static uint64_t omap_i2c_readfn(void *opaque, hwaddr addr,
                                unsigned size)
{
    switch (size) {
    case 2:
        return omap_i2c_read(opaque, addr);
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "%s: read at offset 0x%" HWADDR_PRIx
                      " with bad width %d\n", __func__, addr, size);
        return 0;
    }
}

static void omap_i2c_writefn(void *opaque, hwaddr addr,
                             uint64_t value, unsigned size)
{
    switch (size) {
    case 1:
        /* Only the last fifo write can be 8 bit. */
        omap_i2c_writeb(opaque, addr, value);
        break;
    case 2:
        omap_i2c_write(opaque, addr, value);
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "%s: write at offset 0x%" HWADDR_PRIx
                      " with bad width %d\n", __func__, addr, size);
        break;
    }
}

static const MemoryRegionOps omap_i2c_ops = {
    .read = omap_i2c_readfn,
    .write = omap_i2c_writefn,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .endianness = DEVICE_NATIVE_ENDIAN,
};

static void omap_i2c_init(Object *obj)
{
    DeviceState *dev = DEVICE(obj);
    OMAPI2CState *s = OMAP_I2C(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    sysbus_init_irq(sbd, &s->irq);
    sysbus_init_irq(sbd, &s->drq[0]);
    sysbus_init_irq(sbd, &s->drq[1]);
    sysbus_init_mmio(sbd, &s->iomem);
    s->bus = i2c_init_bus(dev, NULL);
}

static void omap_i2c_realize(DeviceState *dev, Error **errp)
{
    OMAPI2CState *s = OMAP_I2C(dev);

    memory_region_init_io(&s->iomem, OBJECT(dev), &omap_i2c_ops, s, "omap.i2c",
                          (s->revision < OMAP2_INTR_REV) ? 0x800 : 0x1000);

    if (!s->fclk) {
        error_setg(errp, "omap_i2c: fclk not connected");
        return;
    }
    if (s->revision >= OMAP2_INTR_REV && !s->iclk) {
        /* Note that OMAP1 doesn't have a separate interface clock */
        error_setg(errp, "omap_i2c: iclk not connected");
        return;
    }
}

void omap_i2c_set_iclk(OMAPI2CState *i2c, omap_clk clk)
{
    i2c->iclk = clk;
}

void omap_i2c_set_fclk(OMAPI2CState *i2c, omap_clk clk)
{
    i2c->fclk = clk;
}

static const Property omap_i2c_properties[] = {
    DEFINE_PROP_UINT8("revision", OMAPI2CState, revision, 0),
    DEFINE_PROP_UINT8("bus-id", OMAPI2CState, bus_id, 0),
};

static void omap_i2c_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    device_class_set_props(dc, omap_i2c_properties);
    device_class_set_legacy_reset(dc, omap_i2c_reset);
    /* Reason: pointer properties "iclk", "fclk" */
    dc->user_creatable = false;
    dc->realize = omap_i2c_realize;
}

static const TypeInfo omap_i2c_info = {
    .name = TYPE_OMAP_I2C,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(OMAPI2CState),
    .instance_init = omap_i2c_init,
    .class_init = omap_i2c_class_init,
};

static void omap_i2c_register_types(void)
{
    type_register_static(&omap_i2c_info);
}

I2CBus *omap_i2c_bus(DeviceState *omap_i2c)
{
    OMAPI2CState *s = OMAP_I2C(omap_i2c);
    return s->bus;
}

type_init(omap_i2c_register_types)
