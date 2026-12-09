/*
 * TI OMAP3/AM35x Display Subsystem (DSS top + DISPC + RFBI + VENC).
 *
 * Real register behavior for the full 4KB block (DSS top 0x000-0x3FF,
 * DISPC 0x400-0x7FF, RFBI 0x800-0xBFF, VENC 0xC00-0xFFF -- real TRM
 * SPRUGR0C chapter 12 physical map, relative to base 0x48050000), plus
 * actual pixel output for the DISPC graphics (GFX) overlay -- the
 * plane a framebuffer-style UI driver uses.
 *
 * What's real:
 * - Every register in the 4KB block is a plain read/write store
 *   (so nothing in this range SIGBUSes the guest the way an
 *   entirely-unmapped region would), with these specific behaviors
 *   layered on top:
 *   - DSS_SYSSTATUS/DISPC_SYSSTATUS/RFBI_SYSSTATUS (each block's own
 *     SYSSTATUS, offset 0x014 from that block's base) always read
 *     back RESETDONE (bit 0) set: the real driver
 *     (QNX/GM_Volt_22222221/fs0_extracted/devg-omap35xx.so,
 *     omap_mode_init()) writes SOFTRESET to DSS_SYSCONFIG/
 *     DISPC_SYSCONFIG and busy-waits on exactly this bit.
 *   - VENC_F_CONTROL (offset 0xC08, i.e. VENC-relative 0x008) clears
 *     bit 8 (RSZ) on every write before storing: the same real driver
 *     writes 0x100 there and busy-waits for bit 8 to clear (a
 *     self-clearing reset-style bit on real hardware).
 *   - The DISPC graphics overlay (DISPC_CONTROL LCDENABLE,
 *     DISPC_GFX_ATTRIBUTES/SIZE/BA0/ROW_INC/PIXEL_INC/TABLE_BA) is
 *     rendered for real into a QemuConsole on every
 *     `graphic_hw_update()` (console refresh, or an explicit
 *     `screendump`), blitting from guest memory. All 11 real
 *     DISPC_GFX_ATTRIBUTES GFXFORMAT encodings are implemented
 *     (BITMAP1/2/4/8 CLUT, RGB12, ARGB16, RGB16, RGB24 unpacked/
 *     packed, ARGB32, RGBA32, RGBx32), with exact bit layouts taken
 *     from the real TRM (SPRUGR0C section 12.4.2.2, the per-format
 *     "data memory organization" diagrams) -- not guessed.
 *
 * Known, deliberate simplifications (real hardware does more):
 * - Only the GFX (graphics) overlay is rendered. VID1/VID2 (the two
 *   video/YUV overlay pipelines) are register-stored but never
 *   composited -- no YUV->RGB conversion, no alpha blending between
 *   planes. Fine for a framebuffer-style UI; wrong if QNX ever drives
 *   a camera/video overlay through DISPC.
 * - DISPC_GFX_POSITION is ignored: the overlay is rendered at (0,0)
 *   sized to DISPC_GFX_SIZE, not composited onto a separately-sized
 *   DISPC_SIZE_LCD canvas with a background color showing through
 *   elsewhere. Correct for the common case (a full-screen UI
 *   framebuffer, GFX_SIZE == SIZE_LCD, GFX_POSITION == 0,0).
 * - DISPC_GFX_BA1 (the alternate/double-buffer base address) is
 *   ignored; always renders from GFX_BA0.
 * - No shadow-register/GOLCD latching: register writes take effect
 *   immediately, not on the next vertical blank as real silicon does.
 * - DISPC_GFX_PIXEL_INC != 1 (non-contiguous pixels) isn't supported
 *   -- logged once (LOG_UNIMP) and treated as contiguous.
 * - DISPC interrupt generation (FRAMEDONE/VSYNC/PROGRAMMEDLINENUMBER)
 *   is real but frame-boundary-granularity, not scanline-accurate: a
 *   single periodic timer, running only while DISPC_CONTROL LCDENABLE
 *   is set, fires all three of FRAMEDONE/VSYNC/PROGRAMMEDLINENUMBER
 *   into DISPC_IRQSTATUS together once per frame (real hardware fires
 *   PROGRAMMEDLINENUMBER when the scanline counter reaches
 *   DISPC_LINE_NUMBER specifically, and VSYNC/FRAMEDONE at the actual
 *   vsync/frame-end points -- distinct moments within a frame, not
 *   simultaneous). The frame period itself is a fixed 60Hz
 *   approximation, not derived from DISPC_TIMING_H/V/DIVISOR's real
 *   pixel clock -- doing that accurately would need the DSS/PRCM
 *   clock-source tree (DPLL4, CM_CLKSEL_DSS, etc.), which this fork
 *   doesn't model. IRQENABLE gates the actual IRQ line (real
 *   semantics); IRQSTATUS is real write-1-to-clear. Verified this
 *   actually changes guest behavior (DISPC_IRQSTATUS gets read and
 *   ack'd for the first time ever in this investigation's boot
 *   captures, and the prior eternal register-poll loop disappears --
 *   see investigations/qnx-panasonic-emulation/LOG.md, 2026-12-03).
 *   NOT confirmed to be what gates `SS_RVC`'s VID1_ATTRIBUTES.
 *   VIDENABLE ever getting set, though -- that was this session's
 *   working hypothesis and it turned out wrong: with this interrupt
 *   now firing for real, VIDENABLE still never gets set and the guest
 *   disables DISPC_IRQENABLE again after a few ticks. Whatever
 *   actually gates VIDENABLE is still unknown -- see LOG.md.
 * - CLUT (BITMAP1/2/4/8) palette entry format in memory (pointed to
 *   by DISPC_GFX_TABLE_BA) is *assumed* to match the TRM's RGB24
 *   "unpacked in 32-bit container" layout (byte0=B,1=G,2=R,3=unused)
 *   -- this is the real layout for pixel *data* in that format, but
 *   the palette/gamma table's own entry layout isn't separately
 *   diagrammed in SPRUGR0C's palette section (12.4.2.2.2); not
 *   independently verified. Revisit if a CLUT-mode plane ever renders
 *   visibly wrong.
 *
 * Confirmed against the real AM35x/OMAP35x TRM (SPRUGR0C) chapter 12
 * register offset tables and the real decompiled driver -- see
 * investigations/qnx-panasonic-emulation/LOG.md, 2026-12-03.
 */
#include "qemu/osdep.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/arm/omap.h"
#include "qapi/error.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "ui/console.h"
#include "ui/pixel_ops.h"
#include "framebuffer.h"
#include "hw/ccr/gles/gles_wire.h"
#include "system/address-spaces.h"
#include "system/physmem.h"

OBJECT_DECLARE_SIMPLE_TYPE(OmapDssState, OMAP_DSS)

#define OMAP_DSS_REGION_SIZE 0x1000

/* Fixed frame-rate approximation -- see file header comment. */
#define OMAP_DSS_FRAME_PERIOD_NS (NANOSECONDS_PER_SECOND / 60)

struct OmapDssState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    uint32_t regs[OMAP_DSS_REGION_SIZE / 4];
    QEMUTimer *frame_timer;

    MemoryRegion *sysmem;
    MemoryRegionSection fbsection;
    QemuConsole *con;
    int invalidate;
    bool vid_was_on;
};

#define DSS_SYSSTATUS           0x014
#define DISPC_BASE              0x400
#define DISPC_SYSSTATUS         0x414
#define DISPC_IRQSTATUS         0x418
#define DISPC_IRQENABLE         0x41c
#define DISPC_IRQ_FRAMEDONE            (1 << 0)
#define DISPC_IRQ_VSYNC                (1 << 1)
#define DISPC_IRQ_PROGRAMMEDLINENUMBER (1 << 5)
#define DISPC_CONTROL           0x440
#define DISPC_CONTROL_LCDENABLE (1 << 0)
#define DISPC_CONTROL_GO_MASK   ((1 << 5) | (1 << 6))  /* GOLCD, GODIGITAL */
#define DISPC_GFX_BA0            0x480
#define DISPC_GFX_SIZE           0x48c
#define DISPC_GFX_ATTRIBUTES     0x4a0
#define DISPC_GFX_ROW_INC        0x4ac
#define DISPC_GFX_PIXEL_INC      0x4b0
#define DISPC_GFX_TABLE_BA       0x4b8
#define RFBI_SYSSTATUS          0x814
#define VENC_F_CONTROL          0xc08

/*
 * Temporary: log every DSS/DISPC/RFBI/VENC access so we can see
 * whether/when the guest ever touches the GFX overlay registers past
 * `io-display`'s own init. Strip before commit unless still actively
 * debugging -- see investigations/qnx-panasonic-emulation/PROCESS.md's
 * debug instrumentation convention.
 */
#define DSS_DEBUG 0

#if DSS_DEBUG
static const char *omap_dss_block_name(hwaddr aligned)
{
    if (aligned < 0x400) {
        return "DSS";
    } else if (aligned < 0x800) {
        return "DISPC";
    } else if (aligned < 0xc00) {
        return "RFBI";
    } else {
        return "VENC";
    }
}
#endif

/*
 * Real semantics: IRQENABLE gates which pending IRQSTATUS bits
 * actually drive the physical interrupt line (status bits latch
 * regardless of enable -- TRM: "the register indicates the source of
 * the interrupt," independent of IRQENABLE). Call after any write
 * that can change either register, or from the frame timer.
 */
static void omap_dss_update_irq(OmapDssState *s)
{
    uint32_t pending = s->regs[DISPC_IRQSTATUS / 4] & s->regs[DISPC_IRQENABLE / 4];

    qemu_set_irq(s->irq, pending != 0);
}

static void omap_dss_frame_tick(void *opaque)
{
    OmapDssState *s = opaque;

    s->regs[DISPC_IRQSTATUS / 4] |= DISPC_IRQ_FRAMEDONE | DISPC_IRQ_VSYNC |
                                     DISPC_IRQ_PROGRAMMEDLINENUMBER;
    omap_dss_update_irq(s);

    if (s->regs[DISPC_CONTROL / 4] & DISPC_CONTROL_LCDENABLE) {
        timer_mod(s->frame_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  OMAP_DSS_FRAME_PERIOD_NS);
    }
}

static uint64_t omap_dss_read(void *opaque, hwaddr addr, unsigned size)
{
    OmapDssState *s = opaque;
    hwaddr aligned = addr & ~3;
    uint32_t v;

    switch (aligned) {
    case DSS_SYSSTATUS:
    case DISPC_SYSSTATUS:
    case RFBI_SYSSTATUS:
        v = s->regs[aligned / 4] | 1;
        break;
    default:
        v = s->regs[aligned / 4];
        break;
    }

#if DSS_DEBUG
    fprintf(stderr, "DSS_DEBUG: READ  %-5s off=0x%03x (abs=0x%08x) "
            "size=%u -> val=0x%08x\n",
            omap_dss_block_name(aligned), (unsigned) aligned,
            (unsigned) (0x48050000 + aligned), size, v);
#endif

    if (size != 4) {
        v >>= (addr & 3) << 3;
    }
    return v;
}

static void omap_dss_write(void *opaque, hwaddr addr, uint64_t value,
                           unsigned size)
{
    OmapDssState *s = opaque;
    hwaddr aligned = addr & ~3;
    uint32_t v = value;

    if (size != 4) {
        int shift = (addr & 3) << 3;
        uint32_t mask = (size == 1 ? 0xff : 0xffff) << shift;

        v = (s->regs[aligned / 4] & ~mask) | ((v << shift) & mask);
    }

    if (aligned == VENC_F_CONTROL) {
        v &= ~(1 << 8);
    }

    if (aligned == DISPC_IRQSTATUS) {
        /*
         * TRM SPRUGR0C 12.7.3.9 Table 12-159: "A write of 1 to a given
         * bit resets the bit" (write-1-to-clear, not a plain store).
         * We never set any status bit ourselves (no real IRQ
         * generation -- see file header), so in this boot the only
         * way a bit is ever 1 is if the guest itself just wrote it
         * that way; without this, that write would read back as
         * "still pending" instead of clearing, same class of bug as
         * the GOLCD-not-self-clearing one below. Not observed to
         * matter yet (nothing in this boot capture ever reads
         * DISPC_IRQSTATUS back -- see
         * investigations/qnx-panasonic-emulation/LOG.md, 2026-12-03),
         * but correct either way and free to get right.
         */
        v = s->regs[aligned / 4] & ~v;
    }

    if (aligned == DISPC_CONTROL) {
        /*
         * GOLCD/GODIGITAL (bits 5/6): real hardware latches the
         * shadowed DISPC_* registers at the next frame boundary and
         * clears the bit itself -- software sets it, then polls this
         * same register waiting for it to clear (TRM SPRUGR0C
         * 12.5.3.4.2.2's programming flow does exactly this: "Set
         * GOLCD bit to 1" -> "Read GOLCD bit" -> loop until "GOLCD =
         * 0x0"). We don't model shadow-register timing at all
         * (changes already apply immediately), so the only thing
         * that matters is that this bit doesn't stay stuck: leaving
         * it set, as a plain store would, means the real driver
         * busy-waits on it forever. Confirmed as a real, observed
         * hang via DSS_DEBUG logging -- see
         * investigations/qnx-panasonic-emulation/LOG.md, 2026-12-03.
         */
        v &= ~DISPC_CONTROL_GO_MASK;

        /*
         * Real DISPC only generates FRAMEDONE/VSYNC/PROGRAMMEDLINENUMBER
         * while it's actually scanning out a panel -- start/stop the
         * frame timer on LCDENABLE's edges rather than running it
         * unconditionally, so a guest that never enables the LCD
         * never sees a DSS interrupt (matches real hardware, and
         * avoids firing into a device state nothing has initialized
         * yet).
         */
        if (v & DISPC_CONTROL_LCDENABLE) {
            timer_mod(s->frame_timer,
                      qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      OMAP_DSS_FRAME_PERIOD_NS);
        } else {
            timer_del(s->frame_timer);
        }
    }

#if DSS_DEBUG
    fprintf(stderr, "DSS_DEBUG: WRITE %-5s off=0x%03x (abs=0x%08x) "
            "size=%u val=0x%08x (raw=0x%08x)\n",
            omap_dss_block_name(aligned), (unsigned) aligned,
            (unsigned) (0x48050000 + aligned), size, v,
            (unsigned) value);
#endif

    s->regs[aligned / 4] = v;

    if (aligned >= DISPC_BASE && aligned < DISPC_BASE + 0x400) {
        s->invalidate = 1;
    }

    omap_dss_update_irq(s);
}

static const MemoryRegionOps omap_dss_ops = {
    .read = omap_dss_read,
    .write = omap_dss_write,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .endianness = DEVICE_NATIVE_ENDIAN,
};

/*
 * GFXFORMAT draw functions. Bit layouts are the real TRM SPRUGR0C
 * section 12.4.2.2 "data memory organization" diagrams for each
 * format, not guesses. All produce PIXMAN_x8r8g8b8 (the format
 * qemu_console_resize()'s surface always uses), via rgb_to_pixel32().
 */

static void draw_gfx_bitmap1_32(void *opaque, uint8_t *d, const uint8_t *s,
                                int width, int deststep)
{
    uint32_t *pal = opaque;
    uint8_t v = 0;
    int bit = 0;

    for (; width > 0; width--, d += 4) {
        if (bit == 0) {
            v = ldub_p(s++);
        }
        ((uint32_t *) d)[0] = pal[(v >> bit) & 1];
        bit = (bit + 1) & 7;
    }
}

static void draw_gfx_bitmap2_32(void *opaque, uint8_t *d, const uint8_t *s,
                                int width, int deststep)
{
    uint32_t *pal = opaque;
    uint8_t v = 0;
    int shift = 0;

    for (; width > 0; width--, d += 4) {
        if (shift == 0) {
            v = ldub_p(s++);
        }
        ((uint32_t *) d)[0] = pal[(v >> shift) & 3];
        shift = (shift + 2) & 7;
    }
}

static void draw_gfx_bitmap4_32(void *opaque, uint8_t *d, const uint8_t *s,
                                int width, int deststep)
{
    uint32_t *pal = opaque;
    uint8_t v = 0;
    int shift = 0;

    for (; width > 0; width--, d += 4) {
        if (shift == 0) {
            v = ldub_p(s++);
        }
        ((uint32_t *) d)[0] = pal[(v >> shift) & 0xf];
        shift ^= 4;
    }
}

static void draw_gfx_bitmap8_32(void *opaque, uint8_t *d, const uint8_t *s,
                                int width, int deststep)
{
    uint32_t *pal = opaque;

    do {
        ((uint32_t *) d)[0] = pal[ldub_p(s)];
        s++;
        d += 4;
    } while (--width);
}

static void draw_gfx_rgb12_32(void *opaque, uint8_t *d, const uint8_t *s,
                              int width, int deststep)
{
    uint16_t v;
    uint8_t r, g, b;

    do {
        v = lduw_le_p(s);
        r = ((v >> 8) & 0xf) << 4;
        g = ((v >> 4) & 0xf) << 4;
        b = (v & 0xf) << 4;
        ((uint32_t *) d)[0] = rgb_to_pixel32(r, g, b);
        s += 2;
        d += 4;
    } while (--width);
}

static void draw_gfx_argb16_32(void *opaque, uint8_t *d, const uint8_t *s,
                               int width, int deststep)
{
    uint16_t v;
    uint8_t r, g, b;

    do {
        v = lduw_le_p(s);
        r = ((v >> 10) & 0x1f) << 3;
        g = ((v >> 5) & 0x1f) << 3;
        b = (v & 0x1f) << 3;
        ((uint32_t *) d)[0] = rgb_to_pixel32(r, g, b);
        s += 2;
        d += 4;
    } while (--width);
}

static void draw_gfx_rgb16_32(void *opaque, uint8_t *d, const uint8_t *s,
                              int width, int deststep)
{
    uint16_t v;
    uint8_t r, g, b;

    do {
        v = lduw_le_p(s);
        r = (v >> 8) & 0xf8;
        g = (v >> 3) & 0xfc;
        b = (v << 3) & 0xf8;
        ((uint32_t *) d)[0] = rgb_to_pixel32(r, g, b);
        s += 2;
        d += 4;
    } while (--width);
}

static void draw_gfx_rgbx_32(void *opaque, uint8_t *d, const uint8_t *s,
                             int width, int deststep)
{
    /*
     * RGB24-unpacked-in-32-bit and ARGB32: low 3 bytes are B,G,R in
     * that order -- the same byte layout PIXMAN_x8r8g8b8 uses on a
     * little-endian host, so just drop the top byte (alpha/padding;
     * this fork never blends).
     */
    do {
        uint32_t v = ldl_le_p(s);
        ((uint32_t *) d)[0] = v & 0x00ffffff;
        s += 4;
        d += 4;
    } while (--width);
}

static void draw_gfx_rgb24packed_32(void *opaque, uint8_t *d,
                                    const uint8_t *s, int width,
                                    int deststep)
{
    do {
        ((uint32_t *) d)[0] = rgb_to_pixel32(s[2], s[1], s[0]);
        s += 3;
        d += 4;
    } while (--width);
}

static void draw_gfx_bgrx_le_32(void *opaque, uint8_t *d, const uint8_t *s,
                                int width, int deststep)
{
    /* RGBA32 and RGBx32: both place R,G,B in bytes 3,2,1 (LE), with
     * byte 0 either alpha or padding -- ignored either way. */
    do {
        ((uint32_t *) d)[0] = rgb_to_pixel32(s[3], s[2], s[1]);
        s += 4;
        d += 4;
    } while (--width);
}

static void omap_dss_load_clut(OmapDssState *s, uint32_t *clut, int n)
{
    uint8_t buf[256 * 4];
    hwaddr base = s->regs[DISPC_GFX_TABLE_BA / 4];
    int i;

    physical_memory_read(base, buf, n * 4);
    for (i = 0; i < n; i++) {
        clut[i] = rgb_to_pixel32(buf[i * 4 + 2], buf[i * 4 + 1],
                                 buf[i * 4 + 0]);
    }
}


/*
 * VID1/VID2 overlay pipelines.  Register offsets (from the DSS base, like the GFX ones above):
 * BA0, POSITION (x | y << 16), SIZE ((w-1) | (h-1) << 16), ATTRIBUTES (bit0 enable,
 * bits 4:1 format), ROW_INC, PIXEL_INC.  Pipelines stack GFX < VID1 < VID2 and are drawn
 * opaque (no colour key / alpha blender / scaling / YUV yet -- a layer needing those is
 * logged once and skipped).
 */
static const struct { uint32_t ba0, pos, size, attr, rowinc, pixinc; } omap_dss_vid[2] = {
    { 0x4bc, 0x4c4, 0x4c8, 0x4cc, 0x4d8, 0x4dc },
    { 0x54c, 0x554, 0x558, 0x55c, 0x568, 0x56c },
};

static bool omap_dss_vid_enabled(OmapDssState *s, int i)
{
    return (s->regs[DISPC_CONTROL / 4] & 1) && (s->regs[omap_dss_vid[i].attr / 4] & 1);
}

/* Draw video pipeline i over the console surface.  Returns true if anything was drawn. */
static bool omap_dss_vid_draw(OmapDssState *s, int i, DisplaySurface *surface)
{
    uint32_t attr = s->regs[omap_dss_vid[i].attr / 4];
    uint32_t size = s->regs[omap_dss_vid[i].size / 4];
    uint32_t pos = s->regs[omap_dss_vid[i].pos / 4];
    uint32_t rowinc = s->regs[omap_dss_vid[i].rowinc / 4];
    uint32_t pixinc = s->regs[omap_dss_vid[i].pixinc / 4];
    int format = (attr >> 1) & 0xf;
    int w = (size & 0x7ff) + 1, h = ((size >> 16) & 0x7ff) + 1;
    int x0 = pos & 0x7ff, y0 = (pos >> 16) & 0x7ff;
    int sw = surface_width(surface), sh = surface_height(surface);
    int bpp, y, x;
    hwaddr base = s->regs[omap_dss_vid[i].ba0 / 4];
    uint32_t step;
    uint8_t *row, *dst = surface_data(surface);
    static uint32_t warned;

    switch (format) {
    case 0x4: case 0x5: case 0x6: bpp = 2; break;
    case 0x9: bpp = 3; break;
    case 0x8: case 0xc: case 0xd: case 0xe: bpp = 4; break;
    default:
        if (!(warned & (1u << i))) {
            warned |= 1u << i;
            qemu_log_mask(LOG_UNIMP, "omap_dss: VID%d format 0x%x not composited\n",
                          i + 1, format);
        }
        return false;
    }
    if (attr & 0x60 || (pixinc && pixinc != 1)) {   /* RESIZEENABLE / non-contiguous */
        if (!(warned & (0x10u << i))) {
            warned |= 0x10u << i;
            qemu_log_mask(LOG_UNIMP, "omap_dss: VID%d resize/pixinc not supported\n", i + 1);
        }
    }
    step = w * bpp + (rowinc > 1 ? rowinc - 1 : 0);
    row = g_malloc(w * bpp);
    for (y = 0; y < h && y0 + y < sh; y++) {
        uint32_t *d = (uint32_t *)(dst + (y0 + y) * surface_stride(surface)) + x0;
        int n = MIN(w, sw - x0);

        if (x0 >= sw) {
            break;
        }
        physical_memory_read(base + (hwaddr)y * step, row, w * bpp);
        for (x = 0; x < n; x++) {
            uint8_t r, g, b;
            const uint8_t *p = row + x * bpp;

            switch (format) {
            case 0x4: { uint16_t v = lduw_le_p(p);
                        r = (v >> 4) & 0xf0; g = v & 0xf0; b = (v << 4) & 0xf0; break; }
            case 0x5: { uint16_t v = lduw_le_p(p);          /* ARGB 4444 */
                        r = (v >> 4) & 0xf0; g = v & 0xf0; b = (v << 4) & 0xf0; break; }
            case 0x6: { uint16_t v = lduw_le_p(p);
                        r = (v >> 8) & 0xf8; g = (v >> 3) & 0xfc; b = (v << 3) & 0xf8; break; }
            case 0x9: b = p[0]; g = p[1]; r = p[2]; break;
            case 0xd: case 0xe: r = p[3]; g = p[2]; b = p[1]; break;
            default:  b = p[0]; g = p[1]; r = p[2]; break;      /* 0x8, 0xc */
            }
            d[x] = rgb_to_pixel32(r, g, b);
        }
    }
    g_free(row);
    return true;
}

static bool omap_dss_gfx_update(void *opaque)
{
    OmapDssState *s = opaque;
    DisplaySurface *surface;
    drawfn draw_line;
    uint32_t attr, size, rowinc, pixinc;
    uint32_t clut[256];
    int width, height, format, bpp_bits;
    int step, linesize, first, last;
    hwaddr base;

    if (!(s->regs[DISPC_CONTROL / 4] & 1)) {
        return true;                    /* LCDENABLE clear */
    }

    attr = s->regs[DISPC_GFX_ATTRIBUTES / 4];
    if (!(attr & 1)) {
        return true;                    /* GFXENABLE clear */
    }

    format = (attr >> 1) & 0xf;
    switch (format) {
    case 0x0:
        omap_dss_load_clut(s, clut, 2);
        draw_line = draw_gfx_bitmap1_32;
        bpp_bits = 1;
        break;
    case 0x1:
        omap_dss_load_clut(s, clut, 4);
        draw_line = draw_gfx_bitmap2_32;
        bpp_bits = 2;
        break;
    case 0x2:
        omap_dss_load_clut(s, clut, 16);
        draw_line = draw_gfx_bitmap4_32;
        bpp_bits = 4;
        break;
    case 0x3:
        omap_dss_load_clut(s, clut, 256);
        draw_line = draw_gfx_bitmap8_32;
        bpp_bits = 8;
        break;
    case 0x4:
        draw_line = draw_gfx_rgb12_32;
        bpp_bits = 16;
        break;
    case 0x5:
        draw_line = draw_gfx_argb16_32;
        bpp_bits = 16;
        break;
    case 0x6:
        draw_line = draw_gfx_rgb16_32;
        bpp_bits = 16;
        break;
    case 0x8:
    case 0xc:
        draw_line = draw_gfx_rgbx_32;
        bpp_bits = 32;
        break;
    case 0x9:
        draw_line = draw_gfx_rgb24packed_32;
        bpp_bits = 24;
        break;
    case 0xd:
    case 0xe:
        draw_line = draw_gfx_bgrx_le_32;
        bpp_bits = 32;
        break;
    default:
        qemu_log_mask(LOG_UNIMP,
                     "omap_dss: unsupported DISPC_GFX_ATTRIBUTES "
                     "GFXFORMAT 0x%x\n", format);
        return true;
    }

    size = s->regs[DISPC_GFX_SIZE / 4];
    width = (size & 0x7ff) + 1;
    height = ((size >> 16) & 0x7ff) + 1;

    surface = qemu_console_surface(s->con);
    if (width != surface_width(surface) || height != surface_height(surface)) {
        qemu_console_resize(s->con, width, height);
        surface = qemu_console_surface(s->con);
        s->invalidate = 1;
    }

    pixinc = s->regs[DISPC_GFX_PIXEL_INC / 4];
    if (pixinc != 1) {
        qemu_log_mask(LOG_UNIMP,
                     "omap_dss: DISPC_GFX_PIXEL_INC=0x%x unsupported, "
                     "treating pixels as contiguous\n", pixinc);
    }

    rowinc = s->regs[DISPC_GFX_ROW_INC / 4];
    step = (width * bpp_bits) / 8 + (rowinc ? rowinc - 1 : 0);
    linesize = surface_stride(surface);

    base = s->regs[DISPC_GFX_BA0 / 4];
    {   /* host-rendered (GLES offload) frame -> the buffer being scanned out */
        static uint32_t last_seq;
        static uint8_t *frame;
        uint32_t fw, fh;
        size_t fn;

        if (!frame) {
            frame = g_malloc(1920 * 1080 * 4);
        }
        fn = gles_host_take_frame(&last_seq, frame, 1920 * 1080 * 4, &fw, &fh);
        if (fn && fw == width && fh == height) {
            address_space_write(&address_space_memory, base, MEMTXATTRS_UNSPECIFIED,
                                frame, fn);
            s->invalidate = 1;
        }
    }
    if (s->invalidate) {
        framebuffer_update_memory_section(&s->fbsection, s->sysmem, base,
                                          height, step);
    }

    {   /* a video pipeline turning off must restore the graphics layer underneath */
        bool vid_on = omap_dss_vid_enabled(s, 0) || omap_dss_vid_enabled(s, 1);

        if (vid_on != s->vid_was_on) {
            s->invalidate = 1;
            s->vid_was_on = vid_on;
        }
        if (vid_on) {
            s->invalidate = 1;      /* redraw GFX, then overlay: the overlays are CPU-drawn */
        }
    }
    first = 0;
    framebuffer_update_display(surface, &s->fbsection, width, height,
                               step, linesize, 0, s->invalidate,
                               draw_line, clut, &first, &last);

    {
        bool drew = false;
        int i;

        for (i = 0; i < 2; i++) {
            if (omap_dss_vid_enabled(s, i)) {
                drew |= omap_dss_vid_draw(s, i, surface);
            }
        }
        if (drew) {
            first = 0;
            last = height - 1;
        }
    }
    if (first >= 0) {
        qemu_console_update(s->con, 0, first, width, last - first + 1);
    }
    s->invalidate = 0;

    return true;
}

static void omap_dss_invalidate_display(void *opaque)
{
    OmapDssState *s = opaque;
    s->invalidate = 1;
}

static const GraphicHwOps omap_dss_hw_ops = {
    .invalidate = omap_dss_invalidate_display,
    .gfx_update = omap_dss_gfx_update,
};

static void omap_dss_reset(DeviceState *dev)
{
    OmapDssState *s = OMAP_DSS(dev);

    memset(s->regs, 0, sizeof(s->regs));
    s->regs[DISPC_GFX_ROW_INC / 4] = 1;
    s->regs[DISPC_GFX_PIXEL_INC / 4] = 1;
    s->invalidate = 1;

    if (s->frame_timer) {
        timer_del(s->frame_timer);
    }
    qemu_set_irq(s->irq, 0);
}

static void omap_dss_realize(DeviceState *dev, Error **errp)
{
    OmapDssState *s = OMAP_DSS(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    sysbus_init_irq(sbd, &s->irq);
    memory_region_init_io(&s->iomem, OBJECT(dev), &omap_dss_ops, s,
                          "omap_dss", OMAP_DSS_REGION_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);

    s->frame_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, omap_dss_frame_tick, s);

    s->sysmem = get_system_memory();
    s->con = qemu_graphic_console_create(dev, 0, &omap_dss_hw_ops, s);
}

static void omap_dss_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = omap_dss_realize;
    device_class_set_legacy_reset(dc, omap_dss_reset);
    dc->user_creatable = false;
}

static const TypeInfo omap_dss_info = {
    .name          = TYPE_OMAP_DSS,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(OmapDssState),
    .class_init    = omap_dss_class_init,
};

static void omap_dss_register_types(void)
{
    type_register_static(&omap_dss_info);
}

type_init(omap_dss_register_types)
