/*
 * TI OMAP3 General-Purpose Memory Controller (GPMC) emulation.
 *
 * Register layout and reset values follow the real OMAP35x TRM
 * (SPRUF98Y), Table 11-28 ("GPMC Registers Mapping Summary") and the
 * per-register tables in section 11.1.7.3. GPMC's own register block
 * sits at physical 0x6E000000, outside the L4 interconnect (same
 * pattern as SDRC at 0x6D000000 -- see omap_sdrc_init()), hence the
 * direct memory_region_add_subregion() onto system memory rather than
 * routing through omap_l4ta_init().
 *
 * What this models:
 *  - The full register set (GPMC_REVISION through GPMC_BCH_SWDATA),
 *    with correct reset values and reserved-bit masking throughout.
 *  - The real chip-select base/mask/enable mechanism (GPMC_CONFIG7_i):
 *    writing a valid BASEADDRESS/MASKADDRESS/CSVALID combination maps
 *    a real MemoryRegion for that chip-select's address window into
 *    system memory, sized and positioned exactly as real hardware
 *    would (TRM Figure 11-6, "Chip-Select Address Mapping and
 *    Decoding Mask"), and disabling/reconfiguring a CS unmaps it.
 *
 * What this deliberately does not model, and why:
 *  - Bus timing (GPMC_CONFIG2-6_i's CSOnTime/OEOnTime/WEOnTime/etc.,
 *    and the whole asynchronous/synchronous access timing state
 *    machine in TRM 11.1.5.3-11.1.5.10): there's no TCG-level
 *    equivalent of "hold this bus cycle for N nanoseconds" to model
 *    against; these registers are implemented as real read/write
 *    storage (so software reading back its own configuration sees
 *    exactly what it wrote, reserved bits included), with no
 *    functional effect on access timing. No consumer of this port
 *    has been found that depends on measured GPMC bus timing.
 *  - The NAND-specific machinery (prefetch/write-posting engine,
 *    ECC/BCH calculators, GPMC_NAND_COMMAND/ADDRESS/DATA_i): stored
 *    faithfully (same rationale as above) but not functionally
 *    modeled, because NAND emulation doesn't exist in this QEMU
 *    version and the real unit boots from MMC/SD (see the comment
 *    on `s->gpmc = NULL` this file replaces, in hw/arm/omap3.c,
 *    for the established reasoning behind not wiring up NAND here).
 *  - What's actually attached at any chip-select once mapped: see
 *    omap_gpmc_cs_read/write()'s comment. That's the open
 *    investigation this device's register-level correctness now
 *    unblocks, not something this file guesses at.
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "hw/arm/omap.h"

#define GPMC_NUM_CS 8
#define GPMC_CS_STRIDE 0x30
#define GPMC_CS_BASE 0x60

typedef struct {
    uint32_t config1;
    uint32_t config2;
    uint32_t config3;
    uint32_t config4;
    uint32_t config5;
    uint32_t config6;
    uint32_t config7;
    uint32_t nand_command;
    uint32_t nand_address;
    uint32_t nand_data;

    bool mapped;
    MemoryRegion region;
    MemoryRegion *attached;  /* see omap_gpmc_attach()'s comment */
} OmapGpmcCS;

struct omap_gpmc_s {
    MemoryRegion iomem;
    MemoryRegion *sysmem;

    uint32_t sysconfig;
    uint32_t irqstatus;
    uint32_t irqenable;
    uint32_t timeout_control;
    uint32_t err_address;
    uint32_t err_type;
    uint32_t config;
    uint32_t status;

    uint32_t prefetch_config1;
    uint32_t prefetch_config2;
    uint32_t prefetch_control;

    uint32_t ecc_config;
    uint32_t ecc_control;
    uint32_t ecc_size_config;
    uint32_t ecc_result[9];

    uint32_t bch_result0[GPMC_NUM_CS];
    uint32_t bch_result1[GPMC_NUM_CS];
    uint32_t bch_result2[GPMC_NUM_CS];
    uint32_t bch_result3[GPMC_NUM_CS];
    uint32_t bch_swdata;

    OmapGpmcCS cs[GPMC_NUM_CS];
};

/*
 * Reserved-bit write masks for GPMC_CONFIG2_i through GPMC_CONFIG6_i,
 * computed from the RESERVED bit ranges in TRM tables 11-51/53/55/
 * 57/59. These are pure timing-parameter registers (see the file
 * header); the mask only ensures reserved bits read back 0, same as
 * real hardware, with no other functional effect.
 */
#define GPMC_CONFIG23_MASK 0x001f1f8fu  /* CONFIG2_i and CONFIG3_i share
                                         * the same reserved layout:
                                         * 31:21, 15:13, 6:4 reserved. */
#define GPMC_CONFIG4_MASK  0x1f8f1f8fu  /* 31:29,22:20,15:13,6:4 reserved */
#define GPMC_CONFIG5_MASK  0x0f1f1f1fu  /* 31:28,23:21,15:13,7:5 reserved */
#define GPMC_CONFIG6_MASK  0x1f0f0fcfu  /* 31,30:29,23:20,15:12,5:4 reserved;
                                         * bit31 itself resets to 1 (TI
                                         * internal use, "do not modify") --
                                         * preserved via reset value, not
                                         * the write mask, since it must
                                         * still read back 1 after reset. */

static void omap_gpmc_cs_unmap(struct omap_gpmc_s *s, int cs)
{
    OmapGpmcCS *c = &s->cs[cs];

    if (c->mapped) {
        memory_region_del_subregion(s->sysmem, c->attached ?: &c->region);
        c->mapped = false;
    }
}

/*
 * What's actually wired to a GPMC chip-select is board-specific and
 * not yet identified for this unit (see the "new blocker" writeup in
 * Emulation_QNX.md: QNX polls a byte at a fixed offset waiting for a
 * bit resembling a UART LSR THRE, inside what disassembly now
 * confirms is a GPMC chip-select window, with none of this port's
 * three real UARTs responsible). Until that's identified from the
 * real driver/boot code, these chip-select windows exist (mapped at
 * the right address, right size, right enable semantics) but have no
 * device behind them -- reads return 0 and writes are discarded, with
 * a log line on every access so the next investigation phase (driver
 * disassembly) has a direct record of exactly what QNX probes here
 * and when, without needing to re-instrument anything.
 */
static uint64_t omap_gpmc_cs_read(void *opaque, hwaddr addr, unsigned size)
{
    int cs = (int)(intptr_t)opaque;

    qemu_log_mask(LOG_UNIMP,
                  "omap_gpmc: read from CS%d offset %#08"HWADDR_PRIx
                  " (size %u) -- no device modeled at this chip-select yet\n",
                  cs, addr, size);
    return 0;
}

static void omap_gpmc_cs_write(void *opaque, hwaddr addr, uint64_t value,
                               unsigned size)
{
    int cs = (int)(intptr_t)opaque;

    qemu_log_mask(LOG_UNIMP,
                  "omap_gpmc: write %#08"PRIx64" to CS%d offset %#08"HWADDR_PRIx
                  " (size %u) -- no device modeled at this chip-select yet\n",
                  value, cs, addr, size);
}

static const MemoryRegionOps omap_gpmc_cs_ops = {
    .read = omap_gpmc_cs_read,
    .write = omap_gpmc_cs_write,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

/*
 * Map (or remap) chip-select `cs`'s address window per its current
 * GPMC_CONFIG7_i value, exactly as real hardware decodes it (TRM
 * 11.1.5.1, Figure 11-6): BASEADDRESS (bits[5:0]) gives address bits
 * A29:A24 directly, and MASKADDRESS (bits[11:8]) selects the window
 * size (0xF/16MB, 0xE/32MB, 0xC/64MB, 0x8/128MB; this models those
 * four real encodings and treats any other mask value the same way
 * real hardware's own warning note does -- "must be avoided, creates
 * holes" -- by falling back to the 16MB/0xF decode rather than
 * guessing at undefined behavior).
 */
static void omap_gpmc_cs_update_mapping(struct omap_gpmc_s *s, int cs)
{
    OmapGpmcCS *c = &s->cs[cs];
    uint32_t mask_field = (c->config7 >> 8) & 0xf;
    hwaddr base, size;

    omap_gpmc_cs_unmap(s, cs);

    if (!(c->config7 & (1 << 6))) {
        return; /* CSVALID=0: chip-select disabled, nothing mapped. */
    }

    switch (mask_field) {
    case 0x8: size = 128 * MiB; break;
    case 0xc: size = 64 * MiB; break;
    case 0xe: size = 32 * MiB; break;
    case 0xf: default: size = 16 * MiB; break;
    }

    base = ((hwaddr)(c->config7 & 0x3f)) << 24;

    if (c->attached) {
        /* A real device is wired to this chip-select (see
         * omap_gpmc_attach()); map it at the address software just
         * configured instead of the generic unidentified-device stub. */
        memory_region_add_subregion_overlap(s->sysmem, base, c->attached, 1);
    } else {
        memory_region_init_io(&c->region, NULL, &omap_gpmc_cs_ops,
                              (void *)(intptr_t)cs, "omap.gpmc-cs", size);
        memory_region_add_subregion_overlap(s->sysmem, base, &c->region, 1);
    }
    c->mapped = true;
}

/*
 * Attach a real device's MemoryRegion to chip-select `cs`: once
 * software enables that chip-select via GPMC_CONFIG7_i, `iomem` is
 * mapped at the configured address instead of the generic stub every
 * other, not-yet-identified chip-select gets. Must be called before
 * the chip-select is ever enabled.
 *
 * No current caller: the one device this was built for (the board's
 * 4th UART, initially misidentified as GPMC-attached at a guessed
 * address) turned out to live on the L4 interconnect instead --
 * confirmed via the QEMU monitor's gva2gpa command, see
 * L4ID_UART4_AM35XX's comment in hw/arm/omap3.c. Left in place
 * because the mechanism itself (and GPMC's chip-select base/mask/
 * enable decoding, which IS exercised -- see GPMC_CONFIG7_0's real
 * writes during boot) is still correct and reusable if a genuinely
 * GPMC-attached device is identified later.
 */
void omap_gpmc_attach(struct omap_gpmc_s *s, int cs, MemoryRegion *iomem)
{
    s->cs[cs].attached = iomem;
}

static uint64_t omap_gpmc_read(void *opaque, hwaddr addr, unsigned size)
{
    struct omap_gpmc_s *s = opaque;
    int cs;

    switch (addr) {
    case 0x00: /* GPMC_REVISION */
        return 0x00000020; /* matches this TRM edition's example value */
    case 0x10: /* GPMC_SYSCONFIG */
        return s->sysconfig;
    case 0x14: /* GPMC_SYSSTATUS */
        return 1; /* RESETDONE */
    case 0x18: /* GPMC_IRQSTATUS */
        return s->irqstatus;
    case 0x1c: /* GPMC_IRQENABLE */
        return s->irqenable;
    case 0x40: /* GPMC_TIMEOUT_CONTROL */
        return s->timeout_control;
    case 0x44: /* GPMC_ERR_ADDRESS */
        return s->err_address;
    case 0x48: /* GPMC_ERR_TYPE */
        return s->err_type;
    case 0x50: /* GPMC_CONFIG */
        return s->config;
    case 0x54: /* GPMC_STATUS */
        return s->status;
    case 0x1e0: /* GPMC_PREFETCH_CONFIG1 */
        return s->prefetch_config1;
    case 0x1e4: /* GPMC_PREFETCH_CONFIG2 */
        return s->prefetch_config2;
    case 0x1ec: /* GPMC_PREFETCH_CONTROL */
        return s->prefetch_control;
    case 0x1f0: /* GPMC_PREFETCH_STATUS */
        return 0; /* FIFOPOINTER/COUNTVALUE: engine never started here */
    case 0x1f4: /* GPMC_ECC_CONFIG */
        return s->ecc_config;
    case 0x1f8: /* GPMC_ECC_CONTROL */
        return s->ecc_control;
    case 0x1fc: /* GPMC_ECC_SIZE_CONFIG */
        return s->ecc_size_config;
    case 0x2d0: /* GPMC_BCH_SWDATA */
        return s->bch_swdata;
    }

    if (addr >= 0x200 && addr < 0x224) {
        return s->ecc_result[(addr - 0x200) / 4];
    }

    if (addr >= GPMC_CS_BASE && addr < GPMC_CS_BASE + GPMC_NUM_CS * GPMC_CS_STRIDE) {
        hwaddr off = addr - GPMC_CS_BASE;
        cs = off / GPMC_CS_STRIDE;
        switch (off % GPMC_CS_STRIDE) {
        case 0x00: return s->cs[cs].config1;
        case 0x04: return s->cs[cs].config2;
        case 0x08: return s->cs[cs].config3;
        case 0x0c: return s->cs[cs].config4;
        case 0x10: return s->cs[cs].config5;
        case 0x14: return s->cs[cs].config6;
        case 0x18: return s->cs[cs].config7;
        case 0x24: return s->cs[cs].nand_data;
        }
    }

    if (addr >= 0x240 && addr < 0x240 + GPMC_NUM_CS * 0x10) {
        hwaddr off = addr - 0x240;
        cs = off / 0x10;
        switch (off % 0x10) {
        case 0x0: return s->bch_result0[cs];
        case 0x4: return s->bch_result1[cs];
        case 0x8: return s->bch_result2[cs];
        case 0xc: return s->bch_result3[cs];
        }
    }

    OMAP_BAD_REG(addr);
    return 0;
}

static void omap_gpmc_write(void *opaque, hwaddr addr, uint64_t value,
                            unsigned size)
{
    struct omap_gpmc_s *s = opaque;
    int cs;

    switch (addr) {
    case 0x00: /* GPMC_REVISION */
    case 0x14: /* GPMC_SYSSTATUS */
    case 0x54: /* GPMC_STATUS: all currently-modeled bits are R */
    case 0x1f0: /* GPMC_PREFETCH_STATUS */
        OMAP_RO_REG(addr);
        return;
    case 0x10: /* GPMC_SYSCONFIG: SOFTRESET + IDLEMODE[4:3] */
        s->sysconfig = value & 0x19;
        return;
    case 0x18: /* GPMC_IRQSTATUS: write-1-to-clear */
        s->irqstatus &= ~(value & 0xf0f);
        return;
    case 0x1c: /* GPMC_IRQENABLE */
        s->irqenable = value & 0xf0f;
        return;
    case 0x40: /* GPMC_TIMEOUT_CONTROL */
        s->timeout_control = value & 0x1ff1;
        return;
    case 0x44: /* GPMC_ERR_ADDRESS */
        s->err_address = value & 0x7fffffff;
        return;
    case 0x48: /* GPMC_ERR_TYPE */
        if (value & 1) {
            s->err_type = 0; /* ERRORVALID cleared -> whole status clears */
        }
        return;
    case 0x50: /* GPMC_CONFIG */
        s->config = value & 0xf1f;
        return;
    case 0x1e0: /* GPMC_PREFETCH_CONFIG1 */
        s->prefetch_config1 = value & 0x7ff0ff8f;
        return;
    case 0x1e4: /* GPMC_PREFETCH_CONFIG2 */
        s->prefetch_config2 = value & 0x3fff;
        return;
    case 0x1ec: /* GPMC_PREFETCH_CONTROL */
        s->prefetch_control = value & 1;
        return;
    case 0x1f4: /* GPMC_ECC_CONFIG */
        s->ecc_config = value & 0x11f7f;
        return;
    case 0x1f8: /* GPMC_ECC_CONTROL */
        if (value & 0x100) {
            memset(s->ecc_result, 0, sizeof(s->ecc_result));
        }
        s->ecc_control = value & 0xf;
        return;
    case 0x1fc: /* GPMC_ECC_SIZE_CONFIG */
        s->ecc_size_config = value & 0x3fcff000;
        return;
    case 0x2d0: /* GPMC_BCH_SWDATA */
        s->bch_swdata = value;
        return;
    }

    if (addr >= 0x200 && addr < 0x224) {
        s->ecc_result[(addr - 0x200) / 4] = value;
        return;
    }

    if (addr >= GPMC_CS_BASE && addr < GPMC_CS_BASE + GPMC_NUM_CS * GPMC_CS_STRIDE) {
        hwaddr off = addr - GPMC_CS_BASE;
        OmapGpmcCS *c;

        cs = off / GPMC_CS_STRIDE;
        c = &s->cs[cs];
        switch (off % GPMC_CS_STRIDE) {
        case 0x00: c->config1 = value; return;
        case 0x04: c->config2 = value & GPMC_CONFIG23_MASK; return;
        case 0x08: c->config3 = value & GPMC_CONFIG23_MASK; return;
        case 0x0c: c->config4 = value & GPMC_CONFIG4_MASK; return;
        case 0x10: c->config5 = value & GPMC_CONFIG5_MASK; return;
        case 0x14:
            c->config6 = (value & GPMC_CONFIG6_MASK) | (1u << 31);
            return;
        case 0x18:
            c->config7 = value & 0x00000fffu;
            qemu_log_mask(LOG_UNIMP,
                          "omap_gpmc: CONFIG7_%d=%#08"PRIx32" (base=%#08"HWADDR_PRIx
                          " valid=%d)\n", cs, c->config7,
                          ((hwaddr)(c->config7 & 0x3f)) << 24,
                          !!(c->config7 & (1 << 6)));
            omap_gpmc_cs_update_mapping(s, cs);
            return;
        case 0x1c: c->nand_command = value; return;
        case 0x20: c->nand_address = value; return;
        case 0x24: c->nand_data = value; return;
        }
    }

    if (addr >= 0x240 && addr < 0x240 + GPMC_NUM_CS * 0x10) {
        hwaddr off = addr - 0x240;
        cs = off / 0x10;
        switch (off % 0x10) {
        case 0x0: s->bch_result0[cs] = value; return;
        case 0x4: s->bch_result1[cs] = value; return;
        case 0x8: s->bch_result2[cs] = value; return;
        case 0xc: s->bch_result3[cs] = value; return;
        }
    }

    OMAP_BAD_REG(addr);
}

static const MemoryRegionOps omap_gpmc_ops = {
    .read = omap_gpmc_read,
    .write = omap_gpmc_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
};

void omap_gpmc_reset(struct omap_gpmc_s *s)
{
    int i;

    s->sysconfig = 0;
    s->irqstatus = 0;
    s->irqenable = 0;
    s->timeout_control = 0x1ff0;
    s->err_address = 0;
    s->err_type = 0;
    s->config = 0;
    s->status = 1; /* EMPTYWRITEBUFFERSTATUS */

    s->prefetch_config1 = 0x4000;
    s->prefetch_config2 = 0;
    s->prefetch_control = 0;

    s->ecc_config = 0x1030;
    s->ecc_control = 0;
    s->ecc_size_config = 0x3fcff000;
    memset(s->ecc_result, 0, sizeof(s->ecc_result));

    memset(s->bch_result0, 0, sizeof(s->bch_result0));
    memset(s->bch_result1, 0, sizeof(s->bch_result1));
    memset(s->bch_result2, 0, sizeof(s->bch_result2));
    memset(s->bch_result3, 0, sizeof(s->bch_result3));
    s->bch_swdata = 0;

    for (i = 0; i < GPMC_NUM_CS; i++) {
        OmapGpmcCS *c = &s->cs[i];

        c->config1 = 0;
        c->config2 = 0;
        c->config3 = 0;
        c->config4 = 0;
        c->config5 = 0;
        c->config6 = 1u << 31;
        /* Reset value is 0x1 for CS0 and 0x0 for CS1-7 (TRM Table 11-61
         * footnote): only CS0 (NOR/boot device) starts enabled. */
        c->config7 = (i == 0) ? (1 << 6) : 0;
        c->nand_command = 0;
        c->nand_address = 0;
        c->nand_data = 0;

        omap_gpmc_cs_update_mapping(s, i);
    }
}

struct omap_gpmc_s *omap_gpmc_init(MemoryRegion *sysmem, hwaddr base)
{
    struct omap_gpmc_s *s = g_new0(struct omap_gpmc_s, 1);

    s->sysmem = sysmem;

    memory_region_init_io(&s->iomem, NULL, &omap_gpmc_ops, s, "omap.gpmc",
                          0x1000);
    memory_region_add_subregion(sysmem, base, &s->iomem);

    omap_gpmc_reset(s);

    return s;
}
