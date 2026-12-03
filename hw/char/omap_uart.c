/*
 * TI OMAP processors UART emulation.
 *
 * Copyright (C) 2006-2008 Andrzej Zaborowski  <balrog@zabor.org>
 * Copyright (C) 2007-2009 Nokia Corporation
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 or
 * (at your option) version 3 of the License.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, see <http://www.gnu.org/licenses/>.
 */
#include "qemu/osdep.h"
#include "chardev/char.h"
#include "hw/arm/omap.h"
#include "hw/char/serial-mm.h"
#include "system/address-spaces.h"

/* UARTs */
struct omap_uart_s {
    MemoryRegion container;
    MemoryRegion ext_iomem;
    hwaddr base;
    SerialMM *serial; /* TODO */
    omap_clk fclk;
    qemu_irq irq;

    uint8_t eblr;
    uint8_t syscontrol;
    uint8_t wkup;
    uint8_t cfps;
    uint8_t clksel;
    uint8_t mdr[2];
    uint8_t blr;
    uint8_t acreg;
    uint8_t scr;
};

void omap_uart_reset(struct omap_uart_s *s)
{
    s->eblr = 0x00;
    s->syscontrol = 0;
    s->wkup = 0x3f;
    s->cfps = 0x69;
    s->clksel = 0;
    s->mdr[0] = 0;
    s->mdr[1] = 0;
    s->blr = 0x40;
    s->acreg = 0;
    s->scr = 0;
}

/*
 * The base 16550A-compatible register set (0x00-0x1c) is handled
 * entirely by SerialMM below, mapped directly into this device's
 * container at offset 0. This covers the TI-specific extension
 * registers above that (MDR1/MDR2, RESUME, EBLR, MVR, SYSC/SYSS,
 * WER, CFPS, etc.) that plain serial_mm_init() knows nothing about --
 * QNX's MLO reads/writes MDR1 (offset 0x20) as part of normal UART
 * bring-up before it ever gets to use the UART for console output, so
 * leaving this whole block unmapped turns into an unhandled data
 * abort partway through boot (see
 * investigations/qnx-panasonic-emulation/LOG.md, 2026-12-03).
 * Ported from the original qemu-linaro omap_uart.c's omap_uart_read/
 * write (which piggybacked on the 16550 model directly instead of
 * using a container+subregion split -- not available the same way
 * against this QEMU version's serial-mm.c API). The enhanced-mode
 * register shadowing at 0x08/0x10/0x14/0x18/0x1c (EFR/XON/XOFF/TCR/
 * TLR, gated by LCR=0xBF "config mode B") is dropped: it would
 * require intercepting those offsets too, and nothing in this boot
 * path exercises 16750 enhanced mode.
 */
static uint64_t omap_uart_ext_read(void *opaque, hwaddr addr, unsigned size)
{
    struct omap_uart_s *s = opaque;

    addr += 0x20;
    switch (addr) {
    case 0x20:	/* MDR1 */
        return s->mdr[0];
    case 0x24:	/* MDR2 */
        return s->mdr[1];
    case 0x28: /* SFLSR */
        return 0;
    case 0x2c: /* RESUME */
        return 0;
    case 0x30: /* SFREGL */
        return 0;
    case 0x34: /* SFREGH */
        return 0;
    case 0x38: /* UASR/BLR */
        return s->blr;
    case 0x3c: /* ACREG */
        return s->acreg;
    case 0x40:	/* SCR */
        return s->scr;
    case 0x44:	/* SSR */
        return 0x0;
    case 0x48:	/* EBLR (OMAP2) */
        return s->eblr;
    case 0x50:	/* MVR */
        return 0x30;
    case 0x54:	/* SYSC (OMAP2) */
        return s->syscontrol;
    case 0x58:	/* SYSS (OMAP2) */
        return 1;
    case 0x5c:	/* WER (OMAP2) */
        return s->wkup;
    case 0x60:	/* CFPS (OMAP2) */
        return s->cfps;
    }

    OMAP_BAD_REG(addr);
    return 0;
}

static void omap_uart_ext_write(void *opaque, hwaddr addr,
                                uint64_t value, unsigned size)
{
    struct omap_uart_s *s = opaque;

    addr += 0x20;
    switch (addr) {
    case 0x20:	/* MDR1 */
        s->mdr[0] = value & 0x7f;
        break;
    case 0x24:	/* MDR2 */
        s->mdr[1] = value & 0xff;
        break;
    case 0x28: /* TXFLL */
    case 0x2c: /* TXFLH */
    case 0x30: /* RXFLL */
    case 0x34: /* RXFLH */
        /* ignored */
        break;
    case 0x38: /* BLR */
        s->blr = value & 0xc0;
        break;
    case 0x3c: /* ACREG */
        s->acreg = value & 0xff;
        break;
    case 0x40:	/* SCR */
        s->scr = value & 0xff;
        break;
    case 0x44:	/* SSR */
        OMAP_RO_REG(addr);
        break;
    case 0x48:	/* EBLR (OMAP2) */
        s->eblr = value & 0xff;
        break;
    case 0x50:	/* MVR */
        OMAP_RO_REG(addr);
        break;
    case 0x54:	/* SYSC (OMAP2) */
        s->syscontrol = value & 0x1d;
        if (value & 2) {
            omap_uart_reset(s);
        }
        break;
    case 0x58:	/* SYSS (OMAP2) */
        OMAP_RO_REG(addr);
        break;
    case 0x5c:	/* WER (OMAP2) */
        s->wkup = value & 0x7f;
        break;
    case 0x60:	/* CFPS (OMAP2) */
        s->cfps = value & 0xff;
        break;
    default:
        OMAP_BAD_REG(addr);
    }
}

static const MemoryRegionOps omap_uart_ext_ops = {
    .read = omap_uart_ext_read,
    .write = omap_uart_ext_write,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .endianness = DEVICE_NATIVE_ENDIAN,
};

struct omap_uart_s *omap_uart_init(hwaddr base,
                qemu_irq irq, omap_clk fclk, omap_clk iclk,
                qemu_irq txdma, qemu_irq rxdma,
                const char *label, Chardev *chr)
{
    struct omap_uart_s *s = g_new0(struct omap_uart_s, 1);

    s->base = base;
    s->fclk = fclk;
    s->irq = irq;
    omap_uart_reset(s);

    memory_region_init(&s->container, NULL, "omap_uart", 0x1000);
    memory_region_init_io(&s->ext_iomem, NULL, &omap_uart_ext_ops, s,
                          "omap_uart-ext", 0x48);
    memory_region_add_subregion(&s->container, 0x20, &s->ext_iomem);

    s->serial = serial_mm_init(&s->container, 0, 2, irq,
                               omap_clk_getrate(fclk) / 16,
                               chr ?: qemu_chr_new(label, "null", NULL),
                               DEVICE_NATIVE_ENDIAN);
    memory_region_add_subregion(get_system_memory(), base, &s->container);
    return s;
}

/*
 * Exposes the real UART's own MemoryRegion so a caller can move it
 * under different management than the fixed `base` passed to
 * omap_uart_init() above -- e.g. hw/arm/omap3.c's board-specific
 * wiring for the GPMC-attached "ser4" UART, which needs GPMC's own
 * chip-select enable/base logic to own where (and whether) this UART
 * is mapped, instead of the fixed mapping every other real UART on
 * the L4 interconnect uses. Now returns the whole container (base
 * 16550 registers plus the TI extension block), not just the
 * SerialMM part, so a future caller remapping this still gets both.
 */
MemoryRegion *omap_uart_get_iomem(struct omap_uart_s *s)
{
    return &s->container;
}
