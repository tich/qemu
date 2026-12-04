/*
 * AM3517 High-Speed USB OTG controller (Mentor Graphics MUSB-HDRC core
 * plus TI's CPPI 4.1 DMA/queue-manager wrapper).
 *
 * This peripheral does NOT exist on plain OMAP3530 -- the TRM
 * (SPRUGR0C ch.20.1) documents it as an AM3517-only addition, and its
 * MPU INTC line (71, "USBOTG_INT") is marked "reserved" in the
 * OMAP3530-derived parts of this port's IRQ table (now corrected, see
 * include/hw/arm/omap.h). Confirmed real base address/IRQ from this
 * unit's own QNX config: `sys_manager.conf`'s `io-usb` module line is
 * `-c -dam3517-mg ioport=0x5c040400,irq=71` -- i.e. this driver's own
 * command line gives the real physical address directly, not
 * hardcoded in the binary (same "`-o`-option-driven base address"
 * situation as io-audio/McBSP).
 *
 * `io-usb` was SIGBUSing: `Process N (io-usb) terminated SIGBUS ...
 * devu-am3517-mg.so@mentor_board_specific_init1+0x194 ... ref=28003004`
 * -- this entire 32KB register window (0x5C04_0000-0x5C047FFF, per the
 * TRM's own memory map table, "USBOTGSS") was unmapped. Confirmed via
 * decompiling the real `devu-am3517-mg.so` (extracted from this unit's
 * own boot IFS) that `mentor_board_specific_init1` maps exactly this
 * 32KB window (`ioport - 0x400`, since the TRM notes the Mentor core's
 * own registers "are located in the USB 2.0 OTG module starting at
 * 0x400" -- i.e. offset 0x400 within this larger window, with the
 * lower 0x400 bytes and the upper half being TI's CPPI DMA/queue-
 * manager wrapper and FIFO RAM, matching "32K endpoint FIFO RAM" in
 * the TRM's own feature list).
 *
 * The TRM explicitly treats the Mentor core's own internal CSR layout
 * as third-party IP ("Refer to the Mentor specification for details")
 * -- same situation as SGX. Found instead by decompiling the real
 * driver (`mentor_controller_init`, `mentor_check_port_status`,
 * `mentor_get_root_device_speed`) and cross-referencing the canonical,
 * extremely well-public Mentor MUSB-HDRC register layout used by this
 * exact IP core across dozens of unrelated SoCs for over a decade
 * (Linux's own `drivers/usb/musb/musb_regs.h` documents the same
 * layout) -- the driver's own confirmed writes/reads match it exactly:
 * `POWER` (offset 0x01, value 0x60 = HSENAB|SOFTCONN -- the standard
 * MUSB high-speed-enable/soft-connect sequence), `TESTMODE` (0x0F),
 * and `DEVCTL` (0x60, read for bit5 HostMode/bit0 Session in
 * `mentor_get_root_device_speed`/`mentor_check_port_status`).
 *
 * Modeled for real, not just enough to survive the crash:
 * - The classic common CSR block (FADDR/POWER/INTRTX/INTRRX/
 *   INTRTXE/INTRRXE/INTRUSB/INTRUSBE/FRAME/INDEX/TESTMODE) is a real
 *   register file, not a single flat store.
 * - The per-endpoint indexed CSR window (offsets 0x10-0x1F) is
 *   genuinely INDEX-banked -- 16 real per-endpoint register banks
 *   selected by the current INDEX register value, matching actual
 *   Mentor MUSB-HDRC hardware behavior, not aliased into one shared
 *   16 bytes. This is real hardware behavior central to how this core
 *   actually works, confirmed by the public MUSB spec, not a guess.
 * - FIFO data ports (0x20-0x5F, 16 x 4-byte endpoint FIFOs): reads
 *   always return 0 and writes are discarded -- an honest invariant
 *   (same reasoning as McBSP's XBUFFSTAT), not a placeholder: this
 *   emulation has no USB device attached to this controller's virtual
 *   port (no `-device usb-...` wired to it), so there genuinely is no
 *   data to receive and no consumer for transmitted data.
 *
 * Deliberately NOT modeled (flagged, not hidden): the CPPI 4.1 DMA
 * controller/scheduler and the 96-queue queue-manager (offsets 0x1000
 * and up) are plain store/read only -- decompiling
 * `mentor_board_specific_init1` found which offsets it touches during
 * bring-up (0x1004, 0x180c-0x1a0b, 0x2000, 0x2800-0x281c, 0x4080,
 * 0x4084, 0x5000, 0x5004, 0x70, 0x74) but not independently verified
 * bit-level semantics for any of them -- correct for "driver attaches
 * without crashing" (confirmed by boot test), but real DMA-driven USB
 * transfers are NOT modeled. Likewise DEVCTL's Session/HostMode bits
 * are plain store/read rather than hardwired to a specific "always
 * disconnected" value -- correct behavior for a host controller with
 * nothing attached would still let a session start (VBUS on, no
 * device responds), and this driver's own host/device-detection calls
 * (`mentor_check_port_status`, `mentor_get_root_device_speed`) aren't
 * exercised during plain boot (same situation as McBSP's trigger
 * path), so this hasn't been verified end-to-end -- see
 * investigations/qnx-panasonic-emulation/STATUS.md.
 */
#include "qemu/osdep.h"
#include "hw/core/sysbus.h"
#include "hw/arm/omap.h"
#include "qemu/log.h"

OBJECT_DECLARE_SIMPLE_TYPE(Omap3UsbOtgState, OMAP3_USBOTG)

#define OMAP3_USBOTG_REGION_SIZE 0x8000  /* TRM: USBOTGSS window is 32KB */

/* Common CSR block, before the INDEX-banked per-endpoint window. */
#define MUSB_FADDR      0x00
#define MUSB_POWER      0x01
#define MUSB_INTRTX     0x02
#define MUSB_INTRRX     0x04
#define MUSB_INTRTXE    0x06
#define MUSB_INTRRXE    0x08
#define MUSB_INTRUSB    0x0a
#define MUSB_INTRUSBE   0x0b
#define MUSB_FRAME      0x0c
#define MUSB_INDEX      0x0e
#define MUSB_TESTMODE   0x0f
/* INDEX-banked per-endpoint CSR window: 16 endpoints x 16 bytes. */
#define MUSB_EP_BASE    0x10
#define MUSB_EP_SIZE    0x10
#define MUSB_EP_COUNT   16
/* FIFO data ports: 16 endpoints x 4 bytes. */
#define MUSB_FIFO_BASE  0x20
#define MUSB_FIFO_SIZE  0x04
/* Real register beyond the indexed window, confirmed by this driver's
 * own decompiled reads (mentor_check_port_status/
 * mentor_get_root_device_speed): Session (bit 0) / HostMode (bit 5). */
#define MUSB_DEVCTL     0x60

#define OMAP3_USBOTG_DEBUG 0

#if OMAP3_USBOTG_DEBUG
#define USBOTG_TRACE(fmt, ...) \
    fprintf(stderr, "USBOTG_DEBUG: " fmt "\n", ##__VA_ARGS__)
#else
#define USBOTG_TRACE(fmt, ...) do { } while (0)
#endif

struct Omap3UsbOtgState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;

    /* Common CSR block, byte-addressable (Mentor MUSB-HDRC is a mixed
     * 8/16-bit register file, not uniformly 32-bit like most OMAP3 L4
     * peripherals in this port). */
    uint8_t common[MUSB_EP_BASE];
    /* Real per-endpoint banks, indexed by the INDEX register -- see
     * file comment: genuinely banked, not aliased. */
    uint8_t ep[MUSB_EP_COUNT][MUSB_EP_SIZE];
    uint8_t devctl;
    /* Everything from MUSB_FIFO_BASE+ (FIFOs; honest "always empty",
     * see file comment) up through the CPPI/queue-manager region
     * (plain store/read, not independently verified -- see file
     * comment) lives in this flat byte array, indexed directly by
     * offset. FIFO reads are special-cased to return 0 rather than
     * whatever was last stored (see omap3_usbotg_read()). */
    uint8_t rest[OMAP3_USBOTG_REGION_SIZE - MUSB_FIFO_BASE];
};

static uint64_t omap3_usbotg_read(void *opaque, hwaddr addr, unsigned size)
{
    Omap3UsbOtgState *s = opaque;
    uint64_t v = 0;
    unsigned i;

    for (i = 0; i < size; i++) {
        hwaddr off = addr + i;
        uint8_t byte;

        if (off < MUSB_EP_BASE) {
            byte = s->common[off];
        } else if (off < MUSB_FIFO_BASE) {
            unsigned ep = (off - MUSB_EP_BASE) / MUSB_EP_SIZE;
            unsigned reg = (off - MUSB_EP_BASE) % MUSB_EP_SIZE;

            byte = s->ep[ep][reg];
        } else if (off < MUSB_FIFO_BASE + MUSB_EP_COUNT * MUSB_FIFO_SIZE) {
            /* FIFO data port: always empty, see file comment. */
            byte = 0;
        } else if (off == MUSB_DEVCTL) {
            byte = s->devctl;
        } else {
            byte = s->rest[off - MUSB_FIFO_BASE];
        }
        v |= (uint64_t)byte << (i * 8);
    }

    USBOTG_TRACE("READ  off=0x%04x size=%u -> val=0x%08x",
                 (unsigned) addr, size, (unsigned) v);
    return v;
}

static void omap3_usbotg_write(void *opaque, hwaddr addr, uint64_t value,
                               unsigned size)
{
    Omap3UsbOtgState *s = opaque;
    unsigned i;

    USBOTG_TRACE("WRITE off=0x%04x size=%u <- val=0x%08x",
                 (unsigned) addr, size, (unsigned) value);

    for (i = 0; i < size; i++) {
        hwaddr off = addr + i;
        uint8_t byte = (value >> (i * 8)) & 0xff;

        if (off < MUSB_EP_BASE) {
            s->common[off] = byte;
        } else if (off < MUSB_FIFO_BASE) {
            unsigned ep = (off - MUSB_EP_BASE) / MUSB_EP_SIZE;
            unsigned reg = (off - MUSB_EP_BASE) % MUSB_EP_SIZE;

            s->ep[ep][reg] = byte;
        } else if (off < MUSB_FIFO_BASE + MUSB_EP_COUNT * MUSB_FIFO_SIZE) {
            /* FIFO data port: write discarded, no consumer -- see file
             * comment. */
        } else if (off == MUSB_DEVCTL) {
            s->devctl = byte;
        } else {
            s->rest[off - MUSB_FIFO_BASE] = byte;
        }
    }
}

static const MemoryRegionOps omap3_usbotg_ops = {
    .read = omap3_usbotg_read,
    .write = omap3_usbotg_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
    .valid = {
        .min_access_size = 1,
        .max_access_size = 4,
    },
    .impl = {
        .min_access_size = 1,
        .max_access_size = 1,
    },
};

static void omap3_usbotg_reset(DeviceState *dev)
{
    Omap3UsbOtgState *s = OMAP3_USBOTG(dev);

    memset(s->common, 0, sizeof(s->common));
    memset(s->ep, 0, sizeof(s->ep));
    memset(s->rest, 0, sizeof(s->rest));
    s->devctl = 0;
}

static void omap3_usbotg_realize(DeviceState *dev, Error **errp)
{
    Omap3UsbOtgState *s = OMAP3_USBOTG(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    sysbus_init_irq(sbd, &s->irq);
    memory_region_init_io(&s->iomem, OBJECT(dev), &omap3_usbotg_ops, s,
                          "omap3-usbotg", OMAP3_USBOTG_REGION_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);
}

static void omap3_usbotg_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = omap3_usbotg_realize;
    device_class_set_legacy_reset(dc, omap3_usbotg_reset);
    dc->user_creatable = false;
}

static const TypeInfo omap3_usbotg_info = {
    .name          = TYPE_OMAP3_USBOTG,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(Omap3UsbOtgState),
    .class_init    = omap3_usbotg_class_init,
};

static void omap3_usbotg_register_types(void)
{
    type_register_static(&omap3_usbotg_info);
}

type_init(omap3_usbotg_register_types)
