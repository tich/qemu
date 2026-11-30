/*
 * TI OMAP3 High-Speed USB Host and OTG Controller emulation.
 *
 * Copyright (C) 2009 Nokia Corporation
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
 *
 * omap3_hsusb_otg below is a register-level stub, not a full OTG/device-mode
 * controller: the MUSB IP core it originally wrapped (hw/usb/hcd-musb.c in
 * the 2014 qemu-linaro source) no longer exists in this QEMU version and
 * has not been ported back. The real unit's external USB port enumerates
 * host-mode devices through omap3_hsusb_host's OHCI/EHCI/TLL glue below
 * (feeding a real, unmodified upstream sysbus-ohci device, wired up in
 * hw/arm/omap3.c) -- that path is unaffected. OTG is only needed for
 * device/peripheral-mode operation, which is out of scope for testing
 * io-usb's handling of a plugged-in USB device.
 */
#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "hw/usb/usb.h"
#include "hw/arm/omap.h"
#include "hw/core/irq.h"
#include "hw/core/sysbus.h"
#include "qapi/error.h"
#include "migration/vmstate.h"

//#define OMAP3_HSUSB_DEBUG

#ifdef OMAP3_HSUSB_DEBUG
#define TRACE(fmt,...) fprintf(stderr, "%s: " fmt "\n", __FUNCTION__, ##__VA_ARGS__)
#else
#define TRACE(...)
#endif

#define TYPE_OMAP3_HSUSB_OTG "omap3_hsusb_otg"
#define OMAP3_HSUSB_OTG(obj) OBJECT_CHECK(OMAP3HSUSBOTGState, \
                                          (obj), TYPE_OMAP3_HSUSB_OTG)

typedef struct OMAP3HSUSBOTGState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq mc_irq;
    qemu_irq dma_irq;
    qemu_irq stdby_irq;

    uint8_t rev;
    uint16_t sysconfig;
    uint8_t interfsel;
    uint8_t simenable;
    uint8_t forcestdby;
} OMAP3HSUSBOTGState;

static const VMStateDescription vmstate_omap3_hsusb_otg = {
    .name = TYPE_OMAP3_HSUSB_OTG,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT16(sysconfig, OMAP3HSUSBOTGState),
        VMSTATE_UINT8(interfsel, OMAP3HSUSBOTGState),
        VMSTATE_UINT8(simenable, OMAP3HSUSBOTGState),
        VMSTATE_UINT8(forcestdby, OMAP3HSUSBOTGState),
        VMSTATE_END_OF_LIST()
    }
};

static void omap3_hsusb_otg_stdby_update(OMAP3HSUSBOTGState *s)
{
    if (s->stdby_irq) {
        qemu_set_irq(s->stdby_irq, s->forcestdby);
    }
}

static void omap3_hsusb_otg_reset(DeviceState *dev)
{
    OMAP3HSUSBOTGState *s = OMAP3_HSUSB_OTG(dev);

    s->rev = 0x33;
    s->sysconfig = 0;
    s->interfsel = 0x1;
    s->simenable = 0;
    s->forcestdby = 1;
    omap3_hsusb_otg_stdby_update(s);
}

static uint64_t omap3_hsusb_otg_read(void *opaque, hwaddr addr, unsigned size)
{
    OMAP3HSUSBOTGState *s = opaque;

    if (addr < 0x400) {
        /* MUSB core register window -- not emulated, see file comment. */
        return 0;
    }
    switch (addr) {
        case 0x400: /* OTG_REVISION */
            TRACE("OTG_REVISION: 0x%08x", s->rev);
            return s->rev;
        case 0x404: /* OTG_SYSCONFIG */
            TRACE("OTG_SYSCONFIG: 0x%08x", s->sysconfig);
            return s->sysconfig;
        case 0x408: /* OTG_SYSSTATUS */
            TRACE("OTG_SYSSTATUS: 0x00000001");
            return 1; /* reset finished */
        case 0x40c: /* OTG_INTERFSEL */
            TRACE("OTG_INTERFSEL: 0x%08x", s->interfsel);
            return s->interfsel;
        case 0x410: /* OTG_SIMENABLE */
            TRACE("OTG_SIMENABLE: 0x%08x", s->simenable);
            return s->simenable;
        case 0x414: /* OTG_FORCESTDBY */
            TRACE("OTG_FORCESTDBY: 0x%08x", s->forcestdby);
            return s->forcestdby;
        default:
            break;
    }
    OMAP_BAD_REG(addr);
    return 0;
}

static void omap3_hsusb_otg_write(void *opaque, hwaddr addr,
                                  uint64_t value, unsigned size)
{
    OMAP3HSUSBOTGState *s = opaque;

    if (addr < 0x400) {
        /* MUSB core register window -- not emulated, see file comment. */
        return;
    }
    switch (addr) {
        case 0x400: /* OTG_REVISION */
        case 0x408: /* OTG_SYSSTATUS */
            OMAP_RO_REG(addr);
            break;
        case 0x404: /* OTG_SYSCONFIG */
            TRACE("OTG_SYSCONFIG = 0x%08x", (unsigned)value);
            if (value & 2) /* SOFTRESET */
                omap3_hsusb_otg_reset(DEVICE(s));
            s->sysconfig = value & 0x301f;
            break;
        case 0x40c: /* OTG_INTERFSEL */
            TRACE("OTG_INTERFSEL = 0x%08x", (unsigned)value);
            s->interfsel = value & 0x3;
            break;
        case 0x410: /* OTG_SIMENABLE */
            TRACE("OTG_SIMENABLE = 0x%08x", (unsigned)value);
            qemu_log_mask(LOG_UNIMP,
                      "%s: USB simulation mode not supported\n",
                      __FUNCTION__);
            break;
        case 0x414: /* OTG_FORCESTDBY */
            TRACE("OTG_FORCESTDBY = 0x%08x", (unsigned)value);
            s->forcestdby = value & 1;
            omap3_hsusb_otg_stdby_update(s);
            break;
        default:
            OMAP_BAD_REG(addr);
            break;
    }
}

static const MemoryRegionOps omap3_hsusb_otg_ops = {
    .read = omap3_hsusb_otg_read,
    .write = omap3_hsusb_otg_write,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .endianness = DEVICE_NATIVE_ENDIAN,
};

static void omap3_hsusb_otg_realize(DeviceState *dev, Error **errp)
{
    OMAP3HSUSBOTGState *s = OMAP3_HSUSB_OTG(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    sysbus_init_irq(sbd, &s->mc_irq);
    sysbus_init_irq(sbd, &s->dma_irq);
    sysbus_init_irq(sbd, &s->stdby_irq);
    memory_region_init_io(&s->iomem, OBJECT(s), &omap3_hsusb_otg_ops, s,
                          "omap3_hsusb_otg", 0x1000);
    sysbus_init_mmio(sbd, &s->iomem);
}

static void omap3_hsusb_otg_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    dc->realize = omap3_hsusb_otg_realize;
    dc->vmsd = &vmstate_omap3_hsusb_otg;
    device_class_set_legacy_reset(dc, omap3_hsusb_otg_reset);
}

static const TypeInfo omap3_hsusb_otg_info = {
    .name = TYPE_OMAP3_HSUSB_OTG,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(OMAP3HSUSBOTGState),
    .class_init = omap3_hsusb_otg_class_init,
};

#define TYPE_OMAP3_HSUSB_HOST "omap3_hsusb_host"
#define OMAP3_HSUSB_HOST(obj) OBJECT_CHECK(OMAP3HSUSBHostState, (obj), \
                                           TYPE_OMAP3_HSUSB_HOST)

typedef struct OMAP3HSUSBHostState {
    SysBusDevice parent_obj;

    MemoryRegion tll_iomem;
    MemoryRegion host_iomem;
    MemoryRegion ehci_iomem;
    qemu_irq ehci_irq;
    qemu_irq tll_irq;

    uint32_t uhh_sysconfig;
    uint32_t uhh_hostconfig;
    uint32_t uhh_debug_csr;
    uint32_t tll_sysconfig;
    uint32_t insnreg05_ulpi;
} OMAP3HSUSBHostState;

static const VMStateDescription vmstate_omap3_hsusb_host = {
    .name = TYPE_OMAP3_HSUSB_HOST,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(uhh_sysconfig, OMAP3HSUSBHostState),
        VMSTATE_UINT32(uhh_hostconfig, OMAP3HSUSBHostState),
        VMSTATE_UINT32(uhh_debug_csr, OMAP3HSUSBHostState),
        VMSTATE_UINT32(tll_sysconfig, OMAP3HSUSBHostState),
        VMSTATE_UINT32(insnreg05_ulpi, OMAP3HSUSBHostState),
        VMSTATE_END_OF_LIST()
    }
};

static void omap3_hsusb_host_reset(DeviceState *dev)
{
    OMAP3HSUSBHostState *s = OMAP3_HSUSB_HOST(dev);

    s->uhh_sysconfig = 1;
    s->uhh_hostconfig = 0x700;
    s->uhh_debug_csr = 0x20;
    /* TODO: perform OHCI & EHCI reset */
    s->tll_sysconfig = 1;
}

static uint64_t omap3_hsusb_host_read(void *opaque, hwaddr addr, unsigned size)
{
    OMAP3HSUSBHostState *s = opaque;
    TRACE(OMAP_FMT_plx, addr);

    switch (addr) {
        case 0x00: /* UHH_REVISION */
            return 0x10;
        case 0x10: /* UHH_SYSCONFIG */
            return s->uhh_sysconfig;
        case 0x14: /* UHH_SYSSTATUS */
            return 0x7; /* EHCI_RESETDONE | OHCI_RESETDONE | RESETDONE */
        case 0x40: /* UHH_HOSTCONFIG */
            return s->uhh_hostconfig;
        case 0x44: /* UHH_DEBUG_CSR */
            return s->uhh_debug_csr;
        default:
            break;
    }
    OMAP_BAD_REG(addr);
    return 0;
}

static void omap3_hsusb_host_write(void *opaque, hwaddr addr,
                                   uint64_t value, unsigned size)
{
    OMAP3HSUSBHostState *s = opaque;
    TRACE(OMAP_FMT_plx " = 0x%08x", addr, (unsigned)value);

    switch (addr) {
        case 0x00: /* UHH_REVISION */
        case 0x14: /* UHH_SYSSTATUS */
            OMAP_RO_REG(addr);
            break;
        case 0x10: /* UHH_SYSCONFIG */
            s->uhh_sysconfig = value & 0x311d;
            if (value & 2) { /* SOFTRESET */
                omap3_hsusb_host_reset(DEVICE(s));
            }
            break;
        case 0x40: /* UHH_HOSTCONFIG */
            s->uhh_hostconfig = value & 0x1f3d;
            break;
        case 0x44: /* UHH_DEBUG_CSR */
            s->uhh_debug_csr = value & 0xf00ff;
            break;
        default:
            OMAP_BAD_REG(addr);
            break;
    }
}

static const MemoryRegionOps omap3_hsusb_host_ops = {
    .read = omap3_hsusb_host_read,
    .write = omap3_hsusb_host_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
};

static uint64_t omap3_hsusb_ehci_read(void *opaque, hwaddr addr, unsigned size)
{
    OMAP3HSUSBHostState *s = opaque;
    TRACE(OMAP_FMT_plx, addr);
    switch (addr) {
        case 0xa4: /* INSNREG05_ULPI */
            return s->insnreg05_ulpi;
        default:
            break;
    }
    return 0;
}

static void omap3_hsusb_ehci_write(void *opaque, hwaddr addr,
                                   uint64_t value, unsigned size)
{
    OMAP3HSUSBHostState *s = opaque;
    TRACE(OMAP_FMT_plx " = 0x%08x", addr, (unsigned)value);

    switch (addr) {
        case 0xa4: /* INSNREG05_ULPI */
            s->insnreg05_ulpi = value & 0xF0000000;
            break;
        default:
            break;
     }
}

static const MemoryRegionOps omap3_hsusb_ehci_ops = {
    .read = omap3_hsusb_ehci_read,
    .write = omap3_hsusb_ehci_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
};

static uint64_t omap3_hsusb_tll_read(void *opaque, hwaddr addr, unsigned size)
{
    OMAP3HSUSBHostState *s = opaque;
    TRACE(OMAP_FMT_plx, addr);

    switch (addr) {
        case 0x00: /* USBTLL_REVISION */
            return 0x1;
        case 0x10: /* USBTLL_SYSCONFIG */
            return s->tll_sysconfig;
        case 0x14: /* USBTLL_SYSSTATUS */
            return 0x1; /* RESETDONE */
        case 0x18: /* USBTLL_IRQSTATUS */
            return 0;
        case 0x1C: /* USBTLL_IRQENABLE */
            return 0;
        default:
            break;
    }
    return 0;
}

static void omap3_hsusb_tll_write(void *opaque, hwaddr addr,
                                  uint64_t value, unsigned size)
{
    OMAP3HSUSBHostState *s = opaque;
    TRACE(OMAP_FMT_plx " = 0x%08x", addr, (unsigned)value);

    switch (addr) {
        case 0x00: /* USBTLL_REVISION */
        case 0x14: /* USBTLL_SYSSTATUS */
            OMAP_RO_REG(addr);
            break;
        case 0x10: /* USBTLL_SYSCONFIG */
            s->tll_sysconfig = value & 0xFFFFFEE0;
            break;
        default:
            OMAP_BAD_REG(addr);
            break;
    }
}

static const MemoryRegionOps omap3_hsusb_tll_ops = {
    .read = omap3_hsusb_tll_read,
    .write = omap3_hsusb_tll_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
};

static void omap3_hsusb_host_realize(DeviceState *dev, Error **errp)
{
    OMAP3HSUSBHostState *s = OMAP3_HSUSB_HOST(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    sysbus_init_irq(sbd, &s->ehci_irq);
    sysbus_init_irq(sbd, &s->tll_irq);

    memory_region_init_io(&s->tll_iomem, OBJECT(s), &omap3_hsusb_tll_ops, s,
                              "omap_usb.tll", 0x1000);
    memory_region_init_io(&s->host_iomem, OBJECT(s), &omap3_hsusb_host_ops, s,
                              "omap_usb.host", 0x400);
    memory_region_init_io(&s->ehci_iomem, OBJECT(s), &omap3_hsusb_ehci_ops, s,
                              "omap_usb.ehci", 0x400);
    sysbus_init_mmio(sbd, &s->tll_iomem);
    sysbus_init_mmio(sbd, &s->host_iomem);
    sysbus_init_mmio(sbd, &s->ehci_iomem);
    /* OHCI is instantiated by omap3.c */
}

static void omap3_hsusb_host_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    dc->realize = omap3_hsusb_host_realize;
    dc->vmsd = &vmstate_omap3_hsusb_host;
    device_class_set_legacy_reset(dc, omap3_hsusb_host_reset);
}

static const TypeInfo omap3_hsusb_host_info = {
    .name = "omap3_hsusb_host",
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(OMAP3HSUSBHostState),
    .class_init = omap3_hsusb_host_class_init,
};

static void omap3_hsusb_register_types(void)
{
    type_register_static(&omap3_hsusb_otg_info);
    type_register_static(&omap3_hsusb_host_info);
}

type_init(omap3_hsusb_register_types)
