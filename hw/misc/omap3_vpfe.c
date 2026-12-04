/*
 * AM3517 Video Processing Front End (VPFE, a.k.a. CCDC -- camera
 * capture front-end), TRM SPRUGR0C ch.10. Base 0x5C06_0000, 64KB
 * (TRM memory-map table), though the only consumer in this port
 * (`SS_RVC`, the rear-view-camera process) maps just the first 4KB.
 *
 * `SS_RVC` was SIGBUSing: `Process N (SS_RVC) terminated SIGBUS ...
 * ref=29000004` -- confirmed via decompiling the real `SS_RVC` binary
 * (extracted from this unit's own `/mp/apps/SS_RVC` on `fs0.img`) that
 * it `mmap_device_memory(0, 0x1000, ..., 0x5c060000, 0)`s this region
 * directly (a literal in the binary, unlike the config-driven base
 * addresses for io-audio/io-usb) and writes offset 0x4 on it during
 * init -- matching this port's own "Invalid write at addr 0x5C060004"
 * diagnostic already visible in earlier boot logs (previously
 * misread as an unrelated, separate issue; it's this same crash).
 *
 * Per explicit user instruction, this is a deliberate, scoped
 * exception to this project's usual "implement the real function, not
 * just a register store" standard: the user does not care about real
 * rear-view-camera functionality in this emulation, so a plain
 * register store (just enough to stop the crash) is correct scope
 * here, not a shortcut taken without asking. The TRM does fully
 * document this peripheral's real register semantics (ch. 10.5,
 * PID/VPFE_PCR/SYN_MODE/HORZ_INFO/.../DMA_CNTL) if real capture
 * behavior is ever wanted later.
 */
#include "qemu/osdep.h"
#include "hw/core/sysbus.h"
#include "hw/arm/omap.h"

OBJECT_DECLARE_SIMPLE_TYPE(Omap3VpfeState, OMAP3_VPFE)

#define OMAP3_VPFE_REGION_SIZE 0x10000  /* TRM: VPFE window is 64KB */

struct Omap3VpfeState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    uint32_t regs[OMAP3_VPFE_REGION_SIZE / 4];
};

static uint64_t omap3_vpfe_read(void *opaque, hwaddr addr, unsigned size)
{
    Omap3VpfeState *s = opaque;
    hwaddr aligned = addr & ~3;
    uint32_t v = s->regs[aligned / 4];

    if (size != 4) {
        v >>= (addr & 3) << 3;
    }
    return v;
}

static void omap3_vpfe_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    Omap3VpfeState *s = opaque;
    hwaddr aligned = addr & ~3;
    uint32_t v = value;

    if (size != 4) {
        int shift = (addr & 3) << 3;
        uint32_t mask = (size == 1 ? 0xff : 0xffff) << shift;

        v = (s->regs[aligned / 4] & ~mask) | ((v << shift) & mask);
    }

    s->regs[aligned / 4] = v;
}

static const MemoryRegionOps omap3_vpfe_ops = {
    .read = omap3_vpfe_read,
    .write = omap3_vpfe_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
    .valid = {
        .min_access_size = 1,
        .max_access_size = 4,
    },
};

static void omap3_vpfe_reset(DeviceState *dev)
{
    Omap3VpfeState *s = OMAP3_VPFE(dev);

    memset(s->regs, 0, sizeof(s->regs));
}

static void omap3_vpfe_realize(DeviceState *dev, Error **errp)
{
    Omap3VpfeState *s = OMAP3_VPFE(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    sysbus_init_irq(sbd, &s->irq);
    memory_region_init_io(&s->iomem, OBJECT(dev), &omap3_vpfe_ops, s,
                          "omap3-vpfe", OMAP3_VPFE_REGION_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);
}

static void omap3_vpfe_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = omap3_vpfe_realize;
    device_class_set_legacy_reset(dc, omap3_vpfe_reset);
    dc->user_creatable = false;
}

static const TypeInfo omap3_vpfe_info = {
    .name          = TYPE_OMAP3_VPFE,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(Omap3VpfeState),
    .class_init    = omap3_vpfe_class_init,
};

static void omap3_vpfe_register_types(void)
{
    type_register_static(&omap3_vpfe_info);
}

type_init(omap3_vpfe_register_types)
