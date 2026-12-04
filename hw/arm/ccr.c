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
#include "qemu/error-report.h"
#include "system/system.h"
#include "hw/arm/boot.h"
#include "hw/arm/omap.h"
#include "hw/arm/machines-qom.h"
#include "hw/core/boards.h"
#include "hw/i2c/i2c.h"
#include "hw/misc/twl4030.h"
#include "net/net.h"
#include "system/blockdev.h"
#include "system/address-spaces.h"

/*
 * RAM sizing: not yet confirmed from a real memory map/config file --
 * this is the BeagleBoard (non-XM) reference default for OMAP3530.
 * Revisit if boot behavior suggests a mismatch.
 */
#define CCR_SDRAM_SIZE    (256 * 1024 * 1024)

struct ccr_s {
    struct omap_mpu_state_s *cpu;
    void *twl4030;
};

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

    s->cpu = omap3_mpu_init(sysmem, omap3430, CCR_SDRAM_SIZE,
                            serial_hd(0), serial_hd(1),
                            serial_hd(2), serial_hd(3));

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
}

static const TypeInfo ccr_machine_type = {
    .name = MACHINE_TYPE_NAME("ccr"),
    .parent = TYPE_MACHINE,
    .class_init = ccr_machine_class_init,
    .interfaces = arm_machine_interfaces,
};

static void ccr_machine_init(void)
{
    type_register_static(&ccr_machine_type);
}

type_init(ccr_machine_init)
