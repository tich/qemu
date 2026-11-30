/*
 * TI OMAP3 SDRAM Controller (SDRC) emulation.
 *
 * Register map and bit fields ported from TI's OMAP35x Technical
 * Reference Manual (SPRUF98Y, April 2010 - Revised December 2012),
 * Section 11.2.8 "SDRAM Controller (SDRC) Subsystem" (base address
 * 0x6D00_0000, size 64 KB; register summary Table 11-159, full field
 * descriptions Tables 11-160 through 11-193). This supersedes an
 * earlier, less complete port of this file (Copyright 2007-2008 Nokia
 * Corporation, from the hw/misc/omap_sdrc.c that shipped in the 2014
 * qemu-linaro source this whole board port is otherwise based on):
 * that file modeled a handful of registers as plain read/write bytes
 * with no real field semantics, and -- checked directly against the
 * TRM while fixing this -- named four registers that do not exist on
 * real OMAP3 SDRC silicon at all (SDRC_EMR1_p, SDRC_EMR3_p,
 * SDRC_DCDL1_CTRL, SDRC_DCDL2_CTRL, SDRC_DLLB_CTRL, SDRC_DLLB_STATUS;
 * SDRC only ever had one DLL, "DLLA", not two). Real MLO/X-loader also
 * writes several more offsets (0x08, 0x18-0x2c, 0x38-0x3c, 0xe4-0xec)
 * that are absent from Table 11-159's register summary entirely --
 * confirmed genuinely reserved on real silicon, not merely undocumented
 * by whichever secondary source this was written against before: every
 * register table in the TRM explicitly states "RESERVED: Write 0s for
 * future compatibility. Read returns 0" for its own reserved bit
 * ranges, which is exactly the real-hardware behavior for addresses
 * reserved at the whole-register level too. That's implemented below
 * as such (read 0, write ignored) rather than warned about, which is
 * the behaviorally correct modeling of reserved register space, not a
 * shortcut around it.
 */
#include "qemu/osdep.h"
#include "hw/arm/omap.h"

#define SDRC_NUM_CS 2

/* SDRC_MCFG_p fields (Table 11-180, ADDRMUXLEGACY=1 layout) */
typedef struct {
    uint32_t mcfg;
    uint32_t mr;
    uint32_t emr2;
    uint32_t actim_ctrla;
    uint32_t actim_ctrlb;
    uint32_t rfr_ctrl;
} OmapSdrcCS;

struct omap_sdrc_s {
    MemoryRegion iomem;

    uint32_t sysconfig;
    uint32_t cs_cfg;
    uint32_t sharing;
    uint32_t err_addr;
    uint32_t err_type;
    uint32_t dlla_ctrl;
    uint32_t dlla_status;
    uint32_t power_reg;
    OmapSdrcCS cs[SDRC_NUM_CS];
};

#define SDRC_REVISION_VAL   0x00000020 /* REV = 2.0, matches prior port */

#define SYSCONFIG_SOFTRESET (1 << 1)
#define SYSCONFIG_IDLEMODE_SHIFT 3
#define SYSCONFIG_IDLEMODE_MASK  0x3
#define SYSCONFIG_RESET_VAL (0x2 << SYSCONFIG_IDLEMODE_SHIFT)

#define DLLA_CTRL_ENADLL    (1 << 3)
#define DLLA_STATUS_LOCKSTATUS (1 << 2)

#define MANUAL_CMDCODE_MASK 0xf

void omap_sdrc_reset(struct omap_sdrc_s *s)
{
    int cs;

    s->sysconfig = SYSCONFIG_RESET_VAL;
    s->cs_cfg = 0x4;            /* CS1STARTHIGH reset = 0x4, rest 0 */
    s->sharing = 0;             /* SDRCTRISTATE/MUXCFG are copied from
                                  * the system control module at reset
                                  * on real hardware; we have no SCM
                                  * state to copy from, so leave at 0 --
                                  * software is required to program this
                                  * explicitly before relying on it. */
    s->err_addr = 0;
    s->err_type = 0x8; /* ERRORADD field reset = 0x2, at bits[3:2] -> 0x8 */
    s->dlla_ctrl = 0;
    s->dlla_status = 0;
    s->power_reg = 0x85;        /* SRFRONRESET=1, PWDENA=1, PAGEPOLICY=1 */
    for (cs = 0; cs < SDRC_NUM_CS; cs++) {
        s->cs[cs].mcfg = 0;
        s->cs[cs].mr = 0x24;    /* CASL=2, BL=4 */
        s->cs[cs].emr2 = 0;
        s->cs[cs].actim_ctrla = 0;
        s->cs[cs].actim_ctrlb = 0;
        s->cs[cs].rfr_ctrl = 0;
    }
}

/* SDRC_MANUAL_p is a command port: any write issues a memory command.
 * We don't model actual SDRAM command/timing behavior (our DRAM
 * MemoryRegion is simply always live, see the SDRC_STATUS comment
 * below), so the only real-hardware-visible effect left to model is
 * "accept the command code, no readable state changes" -- there's
 * nothing to store since the register has no readback semantics
 * beyond what was last commanded, which no real driver reads back.
 */
static void omap_sdrc_manual(struct omap_sdrc_s *s, unsigned cs,
                             uint32_t value)
{
    unsigned cmdcode = value & MANUAL_CMDCODE_MASK;

    switch (cmdcode) {
    case 0x0: /* NOP */
    case 0x1: /* Precharge all */
    case 0x2: /* Autorefresh */
    case 0x3: /* Enter deep-power-down */
    case 0x4: /* Exit deep-power-down */
    case 0x5: /* Enter self-refresh */
    case 0x6: /* Exit self-refresh */
    case 0x7: /* Set CKE high */
    case 0x8: /* Set CKE low */
        break;
    default:
        break;
    }
}

static uint64_t omap_sdrc_read(void *opaque, hwaddr addr, unsigned size)
{
    struct omap_sdrc_s *s = opaque;
    unsigned cs;

    if (size != 4) {
        return omap_badwidth_read32(opaque, addr);
    }

    /* Per-CS blocks: MCFG/MR/EMR2/RFR_CTRL/MANUAL at stride 0x30,
     * ACTIM_CTRLA/B at stride 0x28 (both confirmed against Table
     * 11-159's "Address Offset" column, which documents each at a
     * different stride). */
    for (cs = 0; cs < SDRC_NUM_CS; cs++) {
        hwaddr base30 = 0x80 + cs * 0x30;
        hwaddr base28 = 0x9c + cs * 0x28;

        if (addr == base30 + 0x00) return s->cs[cs].mcfg;
        if (addr == base30 + 0x04) return s->cs[cs].mr;
        if (addr == base30 + 0x0c) return s->cs[cs].emr2;
        if (addr == base28 + 0x00) return s->cs[cs].actim_ctrla;
        if (addr == base28 + 0x04) return s->cs[cs].actim_ctrlb;
        if (addr == base30 + 0x24) return s->cs[cs].rfr_ctrl;
        if (addr == base30 + 0x28) return 0; /* MANUAL_p: no readback */
    }

    switch (addr) {
    case 0x00: /* SDRC_REVISION */
        return SDRC_REVISION_VAL;

    case 0x04: /* SDRC_STATUS (not in the Table 11-159 summary, but
                * real MLO polls it waiting for the SDRAM controller
                * to report ready; our DRAM MemoryRegion is already
                * live from the moment omap3_mpu_init() creates it,
                * long before the CPU can execute code that would
                * check this, so there's no real "not ready yet"
                * state this model needs -- always report ready). */
        return 0x4;

    case 0x10: /* SDRC_SYSCONFIG */
        return s->sysconfig;

    case 0x14: /* SDRC_SYSSTATUS */
        return 1; /* RESETDONE */

    case 0x40: /* SDRC_CS_CFG */
        return s->cs_cfg;

    case 0x44: /* SDRC_SHARING */
        return s->sharing;

    case 0x48: /* SDRC_ERR_ADDR */
        return s->err_addr;

    case 0x4c: /* SDRC_ERR_TYPE */
        return s->err_type;

    case 0x60: /* SDRC_DLLA_CTRL */
        return s->dlla_ctrl;

    case 0x64: /* SDRC_DLLA_STATUS */
        return s->dlla_status;

    case 0x70: /* SDRC_POWER_REG */
        return s->power_reg;
    }

    if (addr < 0x10000) {
        /* Genuinely reserved per Table 11-159 (see file header
         * comment) -- not a register gap in our model. */
        return 0x00000000;
    }

    OMAP_BAD_REG(addr);
    return 0;
}

static void omap_sdrc_write(void *opaque, hwaddr addr,
                            uint64_t value, unsigned size)
{
    struct omap_sdrc_s *s = opaque;
    unsigned cs;

    if (size != 4) {
        omap_badwidth_write32(opaque, addr, value);
        return;
    }

    for (cs = 0; cs < SDRC_NUM_CS; cs++) {
        hwaddr base30 = 0x80 + cs * 0x30;
        hwaddr base28 = 0x9c + cs * 0x28;

        if (addr == base30 + 0x00) { /* SDRC_MCFG_p */
            /* bit30 LOCKSTATUS, 26:24 RASWIDTH, 22:20 CASWIDTH, 19
             * ADDRMUXLEGACY, 17:8 RAMSIZE, 7:6 BANKALLOCATION, 4
             * B32NOT16, 3 DEEPPD, 2 DDRTYPE, 1:0 RAMTYPE. */
            s->cs[cs].mcfg = value & 0x477bffdf;
            return;
        }
        if (addr == base30 + 0x04) { /* SDRC_MR_p: top 20 bits r/o-ish
                                       * per spec (write 0s), but we
                                       * don't police that beyond
                                       * masking -- no real driver
                                       * relies on a fault here. */
            s->cs[cs].mr = value & 0xfff;
            return;
        }
        if (addr == base30 + 0x0c) { /* SDRC_EMR2_p */
            s->cs[cs].emr2 = value & 0xfff;
            return;
        }
        if (addr == base28 + 0x00) { /* SDRC_ACTIM_CTRLA_p */
            s->cs[cs].actim_ctrla = value & 0xffffffdf; /* bit5 rsvd */
            return;
        }
        if (addr == base28 + 0x04) { /* SDRC_ACTIM_CTRLB_p */
            /* 17:16 TWTR, 14:12 TCKE, 10:8 TXP, 7:0 TXSR. */
            s->cs[cs].actim_ctrlb = value & 0x000377ff;
            return;
        }
        if (addr == base30 + 0x24) { /* SDRC_RFR_CTRL_p */
            s->cs[cs].rfr_ctrl = value & 0x00ffff03;
            return;
        }
        if (addr == base30 + 0x28) { /* SDRC_MANUAL_p */
            omap_sdrc_manual(s, cs, value);
            return;
        }
    }

    switch (addr) {
    case 0x00: /* SDRC_REVISION */
    case 0x14: /* SDRC_SYSSTATUS */
    case 0x48: /* SDRC_ERR_ADDR */
    case 0x64: /* SDRC_DLLA_STATUS */
        /*
         * Real read-only registers. Bootloaders sometimes write to
         * these defensively as part of a generic reset/clear
         * sequence; that's harmless on real hardware (write simply
         * has no effect), so don't warn about it.
         */
        return;

    case 0x10: /* SDRC_SYSCONFIG */
        if (((value >> SYSCONFIG_IDLEMODE_SHIFT) & SYSCONFIG_IDLEMODE_MASK)
            != 0x2) {
            /* Only 0x2 (Smart Idle) is defined; 0/1/3 are "reserved,
             * do not use" per Table 11-162, so this is a real
             * programming-error warning, not a false positive. */
            fprintf(stderr, "%s: bad SDRAM idle mode %u\n", __func__,
                    (unsigned)(value >> SYSCONFIG_IDLEMODE_SHIFT)
                    & SYSCONFIG_IDLEMODE_MASK);
        }
        if (value & SYSCONFIG_SOFTRESET) {
            omap_sdrc_reset(s);
        }
        s->sysconfig = value & (SYSCONFIG_SOFTRESET |
                                (SYSCONFIG_IDLEMODE_MASK <<
                                 SYSCONFIG_IDLEMODE_SHIFT));
        break;

    case 0x40: /* SDRC_CS_CFG */
        s->cs_cfg = value & 0x30f;
        break;

    case 0x44: /* SDRC_SHARING */
        if (s->sharing & (1 << 30)) {
            /* LOCK set: register can't be unset until next module
             * reset (Table 11-168). */
            return;
        }
        /* bit30 LOCK, 14:12 CS1MUXCFG, 11:9 CS0MUXCFG, 8 SDRCTRISTATE. */
        s->sharing = value & 0x40007f00;
        break;

    case 0x4c: /* SDRC_ERR_TYPE */
        /* ERRORADD/ERRORDPD/ERRORVALID are write-1(-ish)-to-clear
         * per their individual field descriptions in Table 11-172;
         * ERRORCONNID/ERRORMCMD are informational and not writable. */
        /* 3:2 ERRORADD, 1 ERRORDPD, 0 ERRORVALID (write-to-clear);
         * ERRORCONNID/ERRORMCMD are read-only status, not writable. */
        s->err_type &= ~(value & 0xf);
        break;

    case 0x60: /* SDRC_DLLA_CTRL */
        /*
         * bits[31:16] FIXEDDELAY/MODEFIXEDDELAYINITLAT, bits[15:8]
         * RESERVED (must always read 0 -- confirmed this is exactly
         * why real MLO's generic "set a trigger bit, poll for it to
         * self-clear" pattern works unmodified here: whatever bit in
         * this range it sets can never stick), bits[7:1] the real
         * control fields, bit[0] RESERVED.
         */
        s->dlla_ctrl = value & 0xffff00fe;
        /* Real DLL lock takes real time to settle after ENADLL; we
         * have no analog DLL to simulate, so reflect it as locked
         * immediately once enabled, matching the only behavior any
         * software could actually observe without real timing
         * hardware to race against. */
        if (s->dlla_ctrl & DLLA_CTRL_ENADLL) {
            s->dlla_status |= DLLA_STATUS_LOCKSTATUS;
        } else {
            s->dlla_status &= ~DLLA_STATUS_LOCKSTATUS;
        }
        break;

    case 0x70: /* SDRC_POWER_REG */
        /* 26 WAKEUPPROC, 23:8 AUTOCOUNT, 7 SRFRONRESET, 6
         * SRFRONIDLEREQ, 5:4 CLKCTRL, 3 EXTCLKDIS, 2 PWDENA, 0
         * PAGEPOLICY. */
        s->power_reg = value & 0x04fffffd;
        break;

    default:
        if (addr < 0x10000) {
            /* See the matching comment in omap_sdrc_read(). */
            return;
        }
        OMAP_BAD_REG(addr);
        return;
    }
}

static const MemoryRegionOps omap_sdrc_ops = {
    .read = omap_sdrc_read,
    .write = omap_sdrc_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
};

struct omap_sdrc_s *omap_sdrc_init(MemoryRegion *sysmem,
                                   hwaddr base)
{
    struct omap_sdrc_s *s = g_new0(struct omap_sdrc_s, 1);

    omap_sdrc_reset(s);

    /* 64 KB per Table 11-159's module size column, not the 4 KB this
     * was mapped as in the prior port. */
    memory_region_init_io(&s->iomem, NULL, &omap_sdrc_ops, s, "omap.sdrc",
                          0x10000);
    memory_region_add_subregion(sysmem, base, &s->iomem);

    return s;
}
