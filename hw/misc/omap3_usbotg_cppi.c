/*
 * AM3517 USBOTGSS: CPPI 4.1 DMA controller, scheduler, INTD and queue
 * manager (window offsets 0x1000-0x7fff).
 *
 * Placeholder: plain register storage, no DMA and no queues yet. The real
 * driver (devu-am3517-mg.so) uses CPPI DMA by default for bulk transfers
 * larger than maxpacket, so with this file only PIO transfers (EP0, short
 * bulk) work; see the following commit for the DMA engine.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "omap3_usbotg.h"

void omap3_usbotg_cppi_reset(Omap3UsbOtgState *s)
{
    memset(s->cppi, 0, sizeof(s->cppi));
}

bool omap3_usbotg_cppi_irq_pending(Omap3UsbOtgState *s)
{
    return false;
}

void omap3_usbotg_cppi_tx_kick(Omap3UsbOtgState *s, int ep)
{
}

bool omap3_usbotg_cppi_rx_kick(Omap3UsbOtgState *s, int ep)
{
    return false;
}

uint64_t omap3_usbotg_cppi_read(Omap3UsbOtgState *s, hwaddr off,
                                unsigned size)
{
    uint32_t v = s->cppi[(off - USBOTG_CPPI_BASE) >> 2];

    return extract64(v, (off & 3) * 8, size * 8);
}

void omap3_usbotg_cppi_write(Omap3UsbOtgState *s, hwaddr off, uint64_t val,
                             unsigned size)
{
    uint32_t *r = &s->cppi[(off - USBOTG_CPPI_BASE) >> 2];

    *r = size == 4 ? val : deposit32(*r, (off & 3) * 8, size * 8, val);
}
