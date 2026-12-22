/*
 * GM "CCR" (Cruze/Volt-shared radio platform) MyLink head unit emulation.
 *
 * Real hardware: TI AM3517 (per the user's direct correction,
 * 2026-12-02 -- supersedes an earlier OMAP3530 attribution recorded in
 * chevy/FINDINGS.md SA16 and chevy/Emulation_QNX.md; that earlier
 * "confirmed" write-up is wrong and needs its own correction pass).
 * AM3517 is pin/peripheral-compatible with OMAP3530 for everything
 * this port touches (same MPU subsystem, INTCPS layout, and MMCHS IP
 * block), so reusing omap3430/omap3_mpu_init() here is still correct.
 * QNX Neutrino (SDP 6.5-era), booting via a
 * FAT-formatted MMC/SD card with X-Loader ("MLO") + a combined
 * QNX startup+imagefs image ("QNX001"). Boot script confirms
 * BOARD=beagle at the QNX level, i.e. this platform's own BSP already
 * treats itself as beagle-class OMAP3530 hardware -- this board file
 * exists as a distinct machine (not an alias of "beagle") because the
 * real unit's boot media is "superfloppy"-formatted (FAT directly on
 * sector 0, no MBR partition table), because board-level details (no
 * DDC/EDID monitor on this unit, specific RAM sizing) differ from the
 * BeagleBoard reference design this code was originally written for,
 * and because the real unit's GPMC CS0 is wired to MMC/SD boot media,
 * not NAND (NAND emulation support -- hw/block/nand.c -- no longer
 * exists in this QEMU version at all, so it is simply not wired up
 * here rather than ported back for no real use).
 *
 * Copyright (c) 2009 Nokia Corporation (original Beagle board code
 * this file is derived from)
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
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston,
 * MA 02111-1301 USA.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "qemu/error-report.h"
#include "system/system.h"
#include "hw/ccr/p17/char-p17fake.h"
#include "hw/ccr/v850/v850fake.h"
#include "hw/ccr/gles/gles_dev.h"
#include "hw/ccr/hostfs/hostfs_dev.h"
#include "hw/ccr/audio/ccr_audio_dev.h"
#include "hw/arm/boot.h"
#include "hw/arm/omap.h"
#include "hw/arm/machines-qom.h"
#include "hw/core/boards.h"
#include "hw/i2c/i2c.h"
#include "hw/misc/twl4030.h"
#include "net/net.h"
#include "system/blockdev.h"
#include "system/address-spaces.h"
#include "hw/core/sysbus.h"
#include "hw/core/qdev-properties.h"
#include "ui/console.h"
#include "hw/ccr/panel/ccr_panel.h"
#include "monitor/monitor.h"
#include "monitor/hmp.h"
#include "qobject/qdict.h"
#include "qemu/timer.h"

/*
 * RAM sizing: strapped, not fixed. The boot IFS's kernel startup program
 * reads the same GPIO2 straps as hwid and calls add_ram(0x80000000, size)
 * with 256 MB or 512 MB (disassembly of _startup_program.bin, investigations
 * LOG 2026-12-12), so the emulated SDRAM follows variant/hwrev too:
 *   variants 2, 3, 6, 7, 8        -> 512 MB
 *   variant 5, hwrev > 3 (rev D+) -> 512 MB, hwrev 0-3 -> 256 MB
 *   everything else               -> 256 MB
 * (hwid prints RAM_SIZE=512 for variant 3 at any revision, the kernel
 * startup only above revision C: the larger is used, which is harmless when
 * the guest adds less.) Our unit: variant 5, rev E (5) = 512 MB.
 */
#define CCR_SDRAM_256M    (256 * 1024 * 1024)
#define CCR_SDRAM_512M    (512 * 1024 * 1024)

struct ccr_s {
    struct omap_mpu_state_s *cpu;
    void *twl4030;
};

/*
 * Machine options: -M ccr,hostfs=<dir>[,hostfs-readonly=on][,variant=N][,hwrev=N]
 *
 * variant/hwrev (0-15 each) are the board-strap values the guest's
 * /proc/boot/hwid reads from GPIO2 input pins and turns into
 * MY/RADIO_TYPE/DATA_FLASH/RAM_SIZE/HW_REVISION (startup_ccr.sh sources
 * its output). Decoded from hwid (investigations LOG 2026-12-11 (4)):
 *   variant bit0..3 = flat GPIO lines 36, 37, 38, 45
 *   hwrev   bit0..3 = flat GPIO lines 39, 40, 42, 46
 * Default 0/0 = "MY=12 RADIO_TYPE=ECR DATA_FLASH=FALSE" (all pins low, the
 * historical behaviour). variant=5,hwrev=5 = MY13 CCR with data flash,
 * 512 MB, HW_REVISION=E (our unit); hwrev=0 is the earlier 256 MB
 * "SAMPLE" board. hwrev names: 0 SAMPLE, 1-4 A-D, 5 E, 6-8 F-H, 9 J,
 * 10 K, 11 L, 12 M, 13 N, 14 P, 15 R. Any DATA_FLASH=TRUE variant needs a second
 * SD image (-drive if=sd,index=1) carrying partition type 183 (QNX6),
 * or startup_ccr.sh's MOUNT_DATA_FLASH gives up and shuts the guest down.
 */
typedef struct CcrMachineState {
    MachineState parent_obj;
    char *hostfs_dir;
    bool hostfs_readonly;
    uint8_t variant;
    uint8_t hwrev;
} CcrMachineState;

#define TYPE_CCR_MACHINE MACHINE_TYPE_NAME("ccr")
OBJECT_DECLARE_SIMPLE_TYPE(CcrMachineState, CCR_MACHINE)

static uint64_t ccr_sdram_size(const CcrMachineState *cms)
{
    switch (cms->variant) {
    case 2:
    case 3:
    case 6:
    case 7:
    case 8:
        return CCR_SDRAM_512M;
    case 5:
        return cms->hwrev > 3 ? CCR_SDRAM_512M : CCR_SDRAM_256M;
    default:
        return CCR_SDRAM_256M;
    }
}

static char *ccr_get_hostfs(Object *obj, Error **errp)
{
    return g_strdup(CCR_MACHINE(obj)->hostfs_dir);
}

static void ccr_set_hostfs(Object *obj, const char *value, Error **errp)
{
    CcrMachineState *cms = CCR_MACHINE(obj);

    g_free(cms->hostfs_dir);
    cms->hostfs_dir = g_strdup(value);
}

static bool ccr_get_hostfs_ro(Object *obj, Error **errp)
{
    return CCR_MACHINE(obj)->hostfs_readonly;
}

static void ccr_set_hostfs_ro(Object *obj, bool value, Error **errp)
{
    CCR_MACHINE(obj)->hostfs_readonly = value;
}

static void ccr_get_strap(Object *obj, Visitor *v, const char *name,
                          void *opaque, Error **errp)
{
    CcrMachineState *cms = CCR_MACHINE(obj);
    uint8_t val = !strcmp(name, "variant") ? cms->variant : cms->hwrev;

    visit_type_uint8(v, name, &val, errp);
}

static void ccr_set_strap(Object *obj, Visitor *v, const char *name,
                          void *opaque, Error **errp)
{
    CcrMachineState *cms = CCR_MACHINE(obj);
    uint8_t val;

    if (!visit_type_uint8(v, name, &val, errp)) {
        return;
    }
    if (val > 15) {
        error_setg(errp, "%s must be 0..15", name);
        return;
    }
    if (!strcmp(name, "variant")) {
        cms->variant = val;
    } else {
        cms->hwrev = val;
    }
}

/*
 * Feeds the QEMU display window's mouse/touch events into chardev-
 * p17fake (SS_TSI's touch poll reply -- see char-p17fake.c's
 * p17fake_build_reply10() comment for the confirmed wire semantics).
 * This has to be a separate DeviceState, not part of char-p17fake.c
 * itself: qemu_input_handler_register() requires a real DeviceState,
 * and Chardev objects (TYPE_CHARDEV) aren't one -- same situation
 * musicpal.c's own TYPE_MUSICPAL_KEY solves the same way (a tiny
 * dedicated device whose only job is owning a QemuInputHandlerState).
 */
#define TYPE_CCR_TOUCH "ccr-touch"
OBJECT_DECLARE_SIMPLE_TYPE(CCRTouchState, CCR_TOUCH)

struct CCRTouchState {
    SysBusDevice parent_obj;

    Chardev *p17fake_chr;
    QemuInputHandlerState *hs;
    bool btn_down;
    bool prev_down;
    int grab;               /* 0 none, 1 drag started on the screen, 2 on the panel strip */
    int axis[INPUT_AXIS__MAX];
};

static void ccr_touch_event(DeviceState *dev, QemuConsole *src,
                             QemuInputEvent *evt)
{
    CCRTouchState *s = CCR_TOUCH(dev);

    switch (evt->type) {
    case INPUT_EVENT_KIND_BTN:
        if (evt->btn.button == INPUT_BUTTON_LEFT) {
            s->btn_down = evt->btn.down;
        }
        break;
    case INPUT_EVENT_KIND_ABS:
        s->axis[evt->abs.axis] = evt->abs.value;
        break;
    default:
        break;
    }
}

static void ccr_touch_sync(DeviceState *dev)
{
    CCRTouchState *s = CCR_TOUCH(dev);
    int top = ccr_panel_top(), total = ccr_panel_total_height();
    int64_t ay = s->axis[INPUT_AXIS_Y];
    uint8_t x, y;
    bool down = s->btn_down;

    x = (uint8_t)((int64_t)s->axis[INPUT_AXIS_X] * 255 / INPUT_EVENT_ABS_MAX);
    if (!top) {                     /* no panel strip: console == head-unit image */
        ccr_panel_cursor_set((int)((int64_t)s->axis[INPUT_AXIS_X] * 800 / INPUT_EVENT_ABS_MAX),
                             (int)(ay * 480 / INPUT_EVENT_ABS_MAX));
        y = (uint8_t)(ay * 255 / INPUT_EVENT_ABS_MAX);
        p17fake_chr_touch_event(s->p17fake_chr, down, x, y);
        return;
    }
    /*
     * The console is the 800 x top head-unit image plus the panel strip below it; pointer axes are
     * normalized over the whole thing.  A press decides where the drag belongs: on the screen
     * (touch, y clamped to the image) or on the strip (panel button, never reaches the guest touch).
     */
    int ypix = (int)(ay * total / INPUT_EVENT_ABS_MAX);
    int xpix = (int)((int64_t)s->axis[INPUT_AXIS_X] * ccr_panel_width() / INPUT_EVENT_ABS_MAX);

    ccr_panel_cursor_set(xpix, ypix);
    if (down && !s->prev_down) {
        s->grab = ypix < top ? 1 : 2;
    }
    if (s->grab == 2) {
        ccr_panel_pointer(xpix, ypix - top, down);
        p17fake_chr_touch_event(s->p17fake_chr, false, x, 254);
    } else {
        /* same 0..255 scale as before: 255 == the image height */
        int64_t t = ay * total * 255 / ((int64_t)top * INPUT_EVENT_ABS_MAX);
        int tmax = (top - 1) * 255 / top;

        y = (uint8_t)(t > tmax ? tmax : t);
        p17fake_chr_touch_event(s->p17fake_chr, down, x, y);
    }
    if (!down) {
        s->grab = 0;
    }
    s->prev_down = down;
}

static const QemuInputHandler ccr_touch_handler = {
    .name = "P17 touch panel",
    .mask = INPUT_EVENT_MASK_BTN | INPUT_EVENT_MASK_ABS,
    .event = ccr_touch_event,
    .sync = ccr_touch_sync,
};

/*
 * HMP "ccr_touch X Y [down|up]": scripted touch at head-unit pixel X,Y
 * (0..799, 0..479), injected at exactly the point a real click in the
 * display window enters (p17fake's touch state, same 0..255 scaling as
 * ccr_touch_sync()) -- so it exercises the whole real chain P17 -> SS_TSI
 * -> HMI_AL -> /eMsgBoxIDGui, unlike posting onto the guest queue
 * directly. No state = tap: press now, release 300 ms of virtual time
 * later (long enough for SS_TSI's poll to see the press).
 */
static CCRTouchState *ccr_touch_dev;
static QEMUTimer *ccr_touch_release_timer;
static uint8_t ccr_touch_inj_x, ccr_touch_inj_y;

static void ccr_touch_release_cb(void *opaque)
{
    CCRTouchState *s = opaque;

    p17fake_chr_touch_event(s->p17fake_chr, false, ccr_touch_inj_x, ccr_touch_inj_y);
}

void hmp_ccr_touch(Monitor *mon, const QDict *qdict)
{
    int x = qdict_get_int(qdict, "x"), y = qdict_get_int(qdict, "y");
    const char *st = qdict_get_try_str(qdict, "state");

    if (!ccr_touch_dev) {
        monitor_printf(mon, "no ccr-touch device\n");
        return;
    }
    x = x < 0 ? 0 : x > 799 ? 799 : x;
    y = y < 0 ? 0 : y > 479 ? 479 : y;
    ccr_touch_inj_x = (uint8_t)(x * 255 / 800);
    ccr_touch_inj_y = (uint8_t)(y * 255 / 480);
    ccr_panel_cursor_set(x, y);
    if (st && !strcmp(st, "up")) {
        p17fake_chr_touch_event(ccr_touch_dev->p17fake_chr, false, ccr_touch_inj_x, ccr_touch_inj_y);
    } else {
        p17fake_chr_touch_event(ccr_touch_dev->p17fake_chr, true, ccr_touch_inj_x, ccr_touch_inj_y);
        if (!st || strcmp(st, "down")) {
            timer_mod(ccr_touch_release_timer,
                      qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + 300);
        }
    }
    monitor_printf(mon, "ok (p17 %u,%u)\n", ccr_touch_inj_x, ccr_touch_inj_y);
}

static void ccr_touch_realize(DeviceState *dev, Error **errp)
{
    CCRTouchState *s = CCR_TOUCH(dev);

    s->hs = qemu_input_handler_register(dev, &ccr_touch_handler);
    ccr_touch_dev = s;
    ccr_touch_release_timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, ccr_touch_release_cb, s);
}

static void ccr_touch_unrealize(DeviceState *dev)
{
    CCRTouchState *s = CCR_TOUCH(dev);

    g_clear_pointer(&s->hs, qemu_input_handler_unregister);
}

static void ccr_touch_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = ccr_touch_realize;
    dc->unrealize = ccr_touch_unrealize;
}

static const TypeInfo ccr_touch_type_info = {
    .name = TYPE_CCR_TOUCH,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(CCRTouchState),
    .class_init = ccr_touch_class_init,
};

static void ccr_touch_register_types(void)
{
    type_register_static(&ccr_touch_type_info);
}

type_init(ccr_touch_register_types)

static void ccr_init(MachineState *machine)
{
    MemoryRegion *sysmem = get_system_memory();
    struct ccr_s *s = g_new0(struct ccr_s, 1);
    DriveInfo *dsd = drive_get(IF_SD, 0, 0);
    DriveInfo *dsd1 = drive_get(IF_SD, 0, 1);

    if (!dsd) {
        error_report("ccr: an SD/MMC card image is required (-sd <image>)");
        exit(1);
    }

    /*
     * UART4 (= QNX's "/dev/ser3", confirmed via sys_manager.conf's
     * devc-seromap base/IRQ entries against the real TRM) is SS_TSI's
     * own retry/poll protocol wire -- originally assumed to be the V850
     * "CNR" microcontroller, but the user's own independent analysis
     * (2026-12-05) found it's almost certainly a display/touch
     * controller instead (dimming out, touch count/X/Y back; GPIO reset
     * on repeated failure). Independent of SS_SCM_IPC's separate
     * DMA-based SRDY handshake. We don't model whatever's really there,
     * so this always ran into serial_hd(3) (always `null` in practice)
     * and timed out forever. p17fake_chr_new() stands in for it on just
     * this wire: recognizes the known request opcodes (0x10/0x11/0x12),
     * replies with a correctly-framed ACK, and logs (LOG_UNIMP) anything
     * else -- see investigations/qnx-panasonic-emulation/LOG.md's
     * "AM3517-side pivot," "Full SS_TSI<->V850 state machine decoded,"
     * and "Correction: not the V850 at all" entries (2026-12-04/05) for
     * the reverse-engineering, and hw/ccr/p17/char-p17fake.c for what it
     * does and doesn't model.
     */
    Chardev *p17fake_chr = p17fake_chr_new("p17fake-uart4");

    /*
     * UART3 (= QNX's "/dev/ser1", confirmed via sys_manager.conf's
     * devc-seromap entries: the first devc-seromap started, matching
     * both the base address 0x49020000 against the real TRM and
     * SS_XM_DataService's own "XM_UART3_Initialize" function setting
     * 115200 baud) is SS_XM_DataService's link to the real SXM tuner
     * module. With nothing real on the other end, SS_XM_DataService can
     * never leave its "Unavailable" state, which gates the Movies/Fuel
     * (and presumably Stocks/Sports/WeatherF) home tiles regardless of
     * any CAL value. This project doesn't need a real or fake SXM tuner
     * peer, so serial_hd(2) stays plain: it is also the port
     * vm/ccrvm.py's "ser1 console" uses as the primary way of observing
     * and driving the guest.
     */
    Chardev *uart3_chr = serial_hd(2);
    s->cpu = omap3_mpu_init(sysmem, omap3430,
                            ccr_sdram_size(CCR_MACHINE(machine)),
                            serial_hd(0), serial_hd(1), uart3_chr,
                            p17fake_chr);

    /*
     * SS_TSI resets the real P17 module via GPIO2 (module index 1)
     * bit 27 after 30 failed/missing replies -- see
     * hw/ccr/p17/char-p17fake.c's p17fake_reset_in() comment for how
     * this was found. hw/gpio/omap_gpio.c exposes all 6 modules'
     * outputs as one flat qdev_init_gpio_out() array, 32 lines per
     * module in module order, so GPIO2 bit 27 is flat line
     * 1*32+27=59.
     */
    qdev_connect_gpio_out(s->cpu->gpio, 59,
                           p17fake_chr_get_reset_irq(p17fake_chr));

    /*
     * The display link's own wake/sleep control ("CAN wakeup" in
     * SS_TSI's own naming) -- GPIO6 (module index 5) bit 23, flat line
     * 5*32+23=183, confirmed by the user's own independent analysis
     * (2026-12-05). See p17fake_link_in()'s comment in char-p17fake.c.
     */
    qdev_connect_gpio_out(s->cpu->gpio, 183,
                           p17fake_chr_get_link_irq(p17fake_chr));

    /*
     * SS_SCM_IPC's own link to the real V850 "CNR" microcontroller --
     * confirmed by decompiling the real binary (elf_0x20777000) to be
     * physical McSPI2 (QNX's "/dev/spi2", channel 0 -- that instance's
     * num_cs=1) plus two more GPIO6 lines, immediate neighbors of the
     * GPIO183 "CAN wakeup" bit above: bit 22 (flat line 182) = SRDY,
     * bit 21 (flat line 181) = SREQ, both AM3517-side inputs (i.e.
     * driven by the V850, not us). See hw/ccr/v850/v850fake.c's header
     * comment for the full trace and for the 140-byte link-layer
     * frame format it now implements (confirmed working end-to-end
     * 2026-12-06: the handshake completes and real messages flow --
     * see investigations/qnx-panasonic-emulation/LOG.md). The message
     * layer above this link (what the 140-byte payloads actually
     * mean) is still unimplemented -- v850fake.c logs each received
     * message instead of acting on it.
     */
    DeviceState *v850fake = v850fake_create();
    omap_mcspi_attach(s->cpu->mcspi[1], 0, v850fake_txrx, v850fake);
    qdev_connect_gpio_out_named(v850fake, "srdy", 0,
                                 qdev_get_gpio_in(s->cpu->gpio, 182));
    qdev_connect_gpio_out_named(v850fake, "sreq", 0,
                                 qdev_get_gpio_in(s->cpu->gpio, 181));

    /*
     * Real touch input: clicking/dragging in the QEMU display window
     * now reaches SS_TSI's touch poll for real -- see ccr_touch_event()
     * above and p17fake_build_reply10()'s comment in char-p17fake.c for
     * the confirmed wire semantics this is driving.
     */
    DeviceState *ccr_touch = qdev_new(TYPE_CCR_TOUCH);
    CCR_TOUCH(ccr_touch)->p17fake_chr = p17fake_chr;
    sysbus_realize_and_unref(SYS_BUS_DEVICE(ccr_touch), &error_fatal);

    /* Guest-side GLES command device (see hw/ccr/gles/gles_dev.h). */
    {
        DeviceState *gles = qdev_new(TYPE_CCR_GLES);
        sysbus_realize_and_unref(SYS_BUS_DEVICE(gles), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(gles), 0, CCR_GLES_MMIO_BASE);
    }

    /*
     * Guest PCM output device (see hw/ccr/audio/ccr_audio_dev.h): HLE audio,
     * same transport as ccr-gles. Uses -M ccr,audiodev=<id> if given, else
     * QEMU's default backend, opened only on the guest's first stream.
     */
    {
        DeviceState *aud = qdev_new(TYPE_CCR_AUDIO);

        if (machine->audiodev) {
            qdev_prop_set_string(aud, "audiodev", machine->audiodev);
        }
        sysbus_realize_and_unref(SYS_BUS_DEVICE(aud), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(aud), 0, CCR_AUDIO_MMIO_BASE);
    }

    /*
     * LLE audio: the five McBSPs play what io-audio DMAs into them through
     * the same host backend as ccr-audio (QEMU mixes the voices). Board
     * wiring the McBSP registers cannot show (hw/misc/omap3_mcbsp.c):
     * - the sample-rate generator's mcbsp_clks input is 12.288 MHz: the
     *   constant deva-ctrl-omap35xx.so divides (0xbb8000) when it programs
     *   CLKGDV for the frame-master instances;
     * - McBSP2 and McBSP3 are frame slaves (sys_manager.conf `clk_mode=0`)
     *   clocked by the external master at 44.1 kHz (`rate=44100`); the
     *   frame masters (McBSP1 48 kHz, McBSP4 8-48 kHz, McBSP5 16 kHz) have
     *   their rate decoded from their own SRGR registers instead.
     */
    {
        static const uint32_t ext_fs_hz[5] = { 0, 44100, 44100, 0, 0 };
        int i;

        for (i = 0; i < 5; i++) {
            omap3_mcbsp_set_board(s->cpu->mcbsp[i], machine->audiodev,
                                  12288000, ext_fs_hz[i]);
        }
    }

    /*
     * Optional paravirtual host-directory export (hw/ccr/hostfs/
     * hostfs_dev.h), only when -M ccr,hostfs=<dir> is given. Not real
     * CCR hardware: the guest needs ccr-dev's guest/hostfs resource
     * manager to mount it.
     */
    {
        CcrMachineState *cms = CCR_MACHINE(machine);

        if (cms->hostfs_dir && cms->hostfs_dir[0]) {
            DeviceState *hfs = qdev_new(TYPE_CCR_HOSTFS);

            qdev_prop_set_string(hfs, "dir", cms->hostfs_dir);
            qdev_prop_set_bit(hfs, "readonly", cms->hostfs_readonly);
            sysbus_realize_and_unref(SYS_BUS_DEVICE(hfs), &error_fatal);
            sysbus_mmio_map(SYS_BUS_DEVICE(hfs), 0, HOSTFS_MMIO_BASE);
        }
    }

    omap3_mmc_attach(s->cpu->omap3_mmc[0], blk_by_legacy_dinfo(dsd), 0, 0);

    /*
     * Real hardware has a second, physically separate MMCHS/SD host
     * controller (MMC3, base 0x480AD000, irq 94) for QNX's "hd1" --
     * confirmed from the real system-manager config's second
     * devb-mmcsd-pasa-ccr invocation (see
     * investigations/qnx-panasonic-emulation/LOG.md, 2026-12-03).
     * omap3_mpu_init() already models this controller in full
     * (omap3.c's omap3_mmc[2]) as stock OMAP3 BeagleBoard-derived
     * code; this board file just never attached a card to it.
     * Optional -- an extra -drive if=sd,index=1,... is needed to use
     * it; without one, MMC3 is present but cardless, same as before
     * this change for any existing invocation.
     */
    if (dsd1) {
        omap3_mmc_attach(s->cpu->omap3_mmc[2], blk_by_legacy_dinfo(dsd1), 0, 0);
    }

    /*
     * Board straps read by the guest's hwid (see CcrMachineState).
     * omap2_gpio_set() only latches the input level; module reset leaves
     * inputs alone, so setting them once here survives system reset.
     */
    {
        static const int variant_pins[4] = { 36, 37, 38, 45 };
        static const int hwrev_pins[4] = { 39, 40, 42, 46 };
        CcrMachineState *cms = CCR_MACHINE(machine);
        int i;

        for (i = 0; i < 4; i++) {
            qemu_set_irq(qdev_get_gpio_in(s->cpu->gpio, variant_pins[i]),
                         (cms->variant >> i) & 1);
            qemu_set_irq(qdev_get_gpio_in(s->cpu->gpio, hwrev_pins[i]),
                         (cms->hwrev >> i) & 1);
        }
    }

    s->twl4030 = twl4030_init(omap_i2c_bus(s->cpu->i2c[0]),
                              qdev_get_gpio_in(DEVICE(s->cpu->ih[0]),
                                               OMAP_INT_3XXX_SYS_NIRQ),
                              NULL, NULL);

    /*
     * TPS6507x PMIC (ADC sub-block only) on I2C3 at 0x48 -- this
     * board's real `SS_TSI` process (/mp/apps/SS_TSI) continuously
     * polls this bus/address's ADC registers (not a touch controller
     * -- two earlier guesses, TSC2007 and ADS7828, were both ruled
     * out by decompiling SS_TSI and checking the real datasheets; see
     * investigations/qnx-panasonic-emulation/LOG.md, 2026-12-03,
     * "TPS6507x ADC identification confirmed" entry for the full,
     * register-exact validation).
     */
    i2c_slave_create_simple(omap_i2c_bus(s->cpu->i2c[2]), "tps6507x-adc", 0x48);

    /*
     * TVP5150 composite video decoder on I2C1 at 0x5c -- this board's
     * real `SS_RVC` ("Rear View Camera") process continuously NACKs
     * writing to this bus/address at boot (the user asked whether it
     * could be an MPR121 capacitive touch sensor instead; decompiling
     * SS_RVC and checking the real TVP5150 datasheet ruled that out
     * and confirmed this chip and address exactly -- see
     * investigations/qnx-panasonic-emulation/LOG.md, 2026-12-03,
     * "I2C1 device identified: TVP5150, not MPR121" entry).
     */
    i2c_slave_create_simple(omap_i2c_bus(s->cpu->i2c[0]), "tvp5150", 0x5c);

    /*
     * Deliberately no I2C DDC/EDID monitor stub here (unlike
     * beagle.c), and no DSS/display attach -- see the comment in
     * omap3_mpu_init() (hw/arm/omap3.c) for why display support isn't
     * wired up in this port.
     */
}

static void ccr_machine_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "GM CCR MyLink head unit (AM3517)";
    mc->init = ccr_init;
    /*
     * Was `true` since this board file's very first commit (copied from
     * the BeagleBoard-derived code it's based on). Set to `false`
     * (2026-12-03) -- this port still has several peripherals
     * deliberately unmapped (GPIO, McSPI, display; see comments in
     * ccr_init() and omap3_mpu_init()), and silently returning zero for
     * any access to them was masking real guest-visible failures behind
     * silent infinite hangs (see
     * investigations/qnx-panasonic-emulation/LOG.md, 2026-12-03) instead
     * of a real external abort QNX could report. Revisit per-board if
     * this proves too noisy once more peripherals are modeled.
     */
    mc->ignore_memory_transaction_failures = false;
    mc->default_cpu_type = ARM_CPU_TYPE_NAME("cortex-a8");
    machine_add_audiodev_property(mc);

    object_class_property_add_str(oc, "hostfs", ccr_get_hostfs, ccr_set_hostfs);
    object_class_property_set_description(oc, "hostfs",
        "Host directory exported to the guest via the paravirtual ccr-hostfs device");
    object_class_property_add_bool(oc, "hostfs-readonly", ccr_get_hostfs_ro,
                                   ccr_set_hostfs_ro);
    object_class_property_set_description(oc, "hostfs-readonly",
        "Export the hostfs directory read-only");
    object_class_property_add(oc, "variant", "uint8", ccr_get_strap,
                              ccr_set_strap, NULL, NULL);
    object_class_property_set_description(oc, "variant",
        "Board variant strap read by the guest's hwid (0-15; 5 = MY13 CCR with data flash)");
    object_class_property_add(oc, "hwrev", "uint8", ccr_get_strap,
                              ccr_set_strap, NULL, NULL);
    object_class_property_set_description(oc, "hwrev",
        "Board hardware-revision strap read by the guest's hwid (0-15; 0 = SAMPLE)");
}

static const TypeInfo ccr_machine_type = {
    .name = TYPE_CCR_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(CcrMachineState),
    .class_init = ccr_machine_class_init,
    .interfaces = arm_machine_interfaces,
};

static void ccr_machine_init(void)
{
    type_register_static(&ccr_machine_type);
}

type_init(ccr_machine_init)
