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
#include "hw/ccr/panel/ccr_panel.h"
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
    /* head-unit rows the last refresh rewrote in the surface (-1: none, the frame was unchanged) */
    int rep_first, rep_last;
    /* latest host-rendered (GLES offload) frame: the HMI window, a synthetic VID1 layer */
    uint32_t *gl_buf;
    uint32_t gl_w, gl_h, gl_seq;
    bool gl_valid;
    /* in-window control panel strip (hw/ccr/panel): head-unit rows, and the surface it was drawn on */
    int panel_top;
    DisplaySurface *panel_surface;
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

    /*
     * Repaint when a DISPC register that shapes the picture actually changes.  Interrupt
     * bookkeeping (SYSCONFIG/SYSSTATUS/IRQSTATUS/IRQENABLE, written every frame by the guest's
     * vsync handler) and same-value rewrites (e.g. a GOLCD write: GO is cleared above) leave
     * the picture as it is; framebuffer memory changes are tracked separately (dirty bitmap).
     */
    if (aligned >= DISPC_BASE && aligned < DISPC_BASE + 0x400 &&
        aligned != DISPC_BASE + 0x10 && aligned != DISPC_SYSSTATUS &&
        aligned != DISPC_IRQSTATUS && aligned != DISPC_IRQENABLE &&
        s->regs[aligned / 4] != v) {
        s->invalidate = 1;
    }

    s->regs[aligned / 4] = v;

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
 * opaque here (colour key / alpha blending live in the compositor; fetch, YUV and scaling
 * are in omap_dss_vid_fetch() below).
 */
static const struct { uint32_t ba0, pos, size, attr, rowinc, pixinc; } omap_dss_vid[2] = {
    { 0x4bc, 0x4c4, 0x4c8, 0x4cc, 0x4d8, 0x4dc },
    { 0x54c, 0x554, 0x558, 0x55c, 0x568, 0x56c },
};


/*
 * Video pipeline PIXEL FETCH (TRM SPRUGR0C ch.12): omap_dss_vid_fetch() reads pipeline i's
 * frame from guest memory and produces a tightly packed ARGB8888 buffer (A in bits 31:24,
 * 0xff for formats without alpha) of the OUTPUT window size (DISPC_VIDn_SIZE).  Blending /
 * z-order / colour key is NOT done here.
 *
 * Register offsets from the DSS base = 0x400 (DISPC) + TRM offset + (n-1)*0x90 (TRM
 * 12.7 register map: ATTRIBUTES 0x0CC, ROW_INC 0x0D8, PIXEL_INC 0x0DC, FIR 0x0E0,
 * PICTURE_SIZE 0x0E4, ACCU0 0x0E8, CONV_COEF0..4 0x130..0x140).
 *
 * - Memory layouts (12.4.2.3.1, little endian words): RGB12 / ARGB16 (A[15:12] R G B
 *   nibbles) / RGB16 565; RGB24 unpacked (bytes B,G,R,x) and packed (B,G,R); ARGB32 word
 *   A:R:G:B (bytes B,G,R,A); RGBA32 word R:G:B:A (bytes A,B,G,R); RGBx32 word R:G:B:x;
 *   YUV2 word Cr0:Y1:Cb0:Y0 (bytes Y0,Cb0,Y1,Cr0 = YUYV); UYVY word Y1:Cr0:Y0:Cb0
 *   (bytes Cb0,Y0,Cr0,Y1).  VIDENDIANNESS (big endian) is not implemented.
 * - Colour space conversion (12.4.2.3.2, Fig. 12-75/76): R = (RY*Y + RCr*(Cr-128) +
 *   RCb*(Cb-128)) / 256, likewise G, B, clipped to 0..255; VIDFULLRANGE=0 subtracts 16
 *   from Y first.  Coefficients are signed 11-bit from CONV_COEF0..4 (RCR/RY, GY/RCB,
 *   GCB/GCR, BCR/BY, BCB) when VIDCOLORCONVENABLE, otherwise the 12.6.5.4.3 values.
 *   Missing chroma of odd pixels is the average of the two neighbouring samples (last
 *   pixel: duplicated), as in Fig. 12-72.
 * - Resize (12.4.2.2 / 12.5.3.3.4): VIDRESIZEENABLE bit5 = horizontal, bit6 = vertical;
 *   source size = PICTURE_SIZE+1 on a resized axis, else SIZE+1.  Source step per output
 *   pixel = FIR increment (1024 = 1:1, in 1/1024 pixel; if zero derived as
 *   1024*src/dst, per eq. (5)), start phase from ACCU0.  Filtering is bilinear (not the
 *   programmable FIR_COEF 5/3-tap polyphase filters, which are ignored).
 * - Addressing (12.5.3.2, Table 12-49): next pixel = +BPP+(PIXEL_INC-1), next row start =
 *   last pixel + BPP + ROW_INC - 1; PIXEL_INC/ROW_INC are signed.
 * - Rotation (VIDROTATION, VIDROWREPEATENABLE) is logged as unimplemented, not applied.
 */
#define DSS_VREG(i, off)  (s->regs[(0x400 + (off) + (i) * 0x90) / 4])

typedef struct OmapVidFetchCfg {
    int format, bpp, srcw, srch;
    hwaddr base;
    int32_t pstep;              /* bytes between pixel starts */
    int64_t rstride;            /* bytes between row starts */
    int32_t coef[3][3];         /* [R,G,B][Y,Cr,Cb] */
    bool fullrange;
} OmapVidFetchCfg;

static int32_t omap_dss_sext11(uint32_t v)
{
    return (int32_t)((v & 0x7ff) ^ 0x400) - 0x400;
}

static inline uint32_t omap_dss_yuv_rgb(const OmapVidFetchCfg *c, int y, int cb, int cr)
{
    int32_t v[3];
    int k;

    if (!c->fullrange) {
        y -= 16;
    }
    cb -= 128;
    cr -= 128;
    for (k = 0; k < 3; k++) {
        v[k] = (c->coef[k][0] * y + c->coef[k][1] * cr + c->coef[k][2] * cb) >> 8;
        v[k] = v[k] < 0 ? 0 : v[k] > 255 ? 255 : v[k];
    }
    return 0xff000000u | (v[0] << 16) | (v[1] << 8) | v[2];
}

static inline uint32_t omap_dss_n4(uint32_t n)      /* 4-bit -> 8-bit */
{
    return (n & 0xf) * 0x11;
}

/* Convert source row y to ARGB8888 (c->srcw pixels). */
static void omap_dss_vid_row(const OmapVidFetchCfg *c, int y, uint32_t *out)
{
    static uint8_t raw[2048 * 4 + 16];
    hwaddr a = c->base + (int64_t)y * c->rstride;
    int x, n = c->srcw;

    if (c->format == 0xa || c->format == 0xb) {
        n = (n + 1) & ~1;
        physical_memory_read(a, raw, n * 2);
    } else if (c->pstep == c->bpp) {
        physical_memory_read(a, raw, n * c->bpp);
    } else {
        for (x = 0; x < n; x++) {
            physical_memory_read(a + (int64_t)x * c->pstep, raw + x * c->bpp, c->bpp);
        }
    }

    if (c->format == 0xa || c->format == 0xb) {
        int yo = c->format == 0xa ? 0 : 1;      /* byte of Y0 in the macropixel */
        int uo = c->format == 0xa ? 1 : 0;      /* Cb0 */
        int vo = c->format == 0xa ? 3 : 2;      /* Cr0 */
        int w = c->srcw;

        for (x = 0; x < w; x++) {
            const uint8_t *m = raw + (x & ~1) * 2;
            int cb, cr;

            if (!(x & 1)) {
                cb = m[uo]; cr = m[vo];
            } else if (x + 1 < n) {
                cb = (m[uo] + m[4 + uo] + 1) >> 1;
                cr = (m[vo] + m[4 + vo] + 1) >> 1;
            } else {
                cb = m[uo]; cr = m[vo];         /* last pixel: duplicate */
            }
            out[x] = omap_dss_yuv_rgb(c, m[yo + (x & 1) * 2], cb, cr);
        }
        return;
    }
    for (x = 0; x < c->srcw; x++) {
        const uint8_t *p = raw + x * c->bpp;
        uint32_t r, g, b, al = 0xff;

        switch (c->format) {
        case 0x4: { uint32_t v = lduw_le_p(p);
                    r = omap_dss_n4(v >> 8); g = omap_dss_n4(v >> 4); b = omap_dss_n4(v); break; }
        case 0x5: { uint32_t v = lduw_le_p(p);
                    al = omap_dss_n4(v >> 12);
                    r = omap_dss_n4(v >> 8); g = omap_dss_n4(v >> 4); b = omap_dss_n4(v); break; }
        case 0x6: { uint32_t v = lduw_le_p(p);
                    r = (v >> 11) & 0x1f; r = (r << 3) | (r >> 2);
                    g = (v >> 5) & 0x3f;  g = (g << 2) | (g >> 4);
                    b = v & 0x1f;         b = (b << 3) | (b >> 2); break; }
        case 0xc: b = p[0]; g = p[1]; r = p[2]; al = p[3]; break;       /* ARGB32 */
        case 0xd: al = p[0]; b = p[1]; g = p[2]; r = p[3]; break;       /* RGBA32 */
        case 0xe: b = p[1]; g = p[2]; r = p[3]; break;                  /* RGBx32 */
        default:  b = p[0]; g = p[1]; r = p[2]; break;                  /* 0x8, 0x9 */
        }
        out[x] = (al << 24) | (r << 16) | (g << 8) | b;
    }
}

static inline uint32_t omap_dss_lerp(uint32_t a, uint32_t b, uint32_t f /* 0..256 */)
{
    uint32_t rb = ((a & 0x00ff00ff) * (256 - f) + (b & 0x00ff00ff) * f) >> 8;
    uint32_t ag = (((a >> 8) & 0x00ff00ff) * (256 - f) + ((b >> 8) & 0x00ff00ff) * f) >> 8;

    return (rb & 0x00ff00ff) | ((ag & 0x00ff00ff) << 8);
}

static uint32_t omap_dss_vid_warned;

static void omap_dss_vid_warn(int i, int bit, const char *what)
{
    if (!(omap_dss_vid_warned & (1u << (bit * 2 + i)))) {
        omap_dss_vid_warned |= 1u << (bit * 2 + i);
        qemu_log_mask(LOG_UNIMP, "omap_dss: VID%d %s not implemented\n", i + 1, what);
    }
}

/*
 * Fetch pipeline i into dst (ARGB8888, caller-owned, >= 1920*1080 pixels, packed with
 * stride *w).  Returns false if the format is unsupported / nothing to fetch.
 */
static bool omap_dss_vid_fetch(OmapDssState *s, int i, uint32_t *dst, int *w, int *h)
{
    uint32_t attr = DSS_VREG(i, 0x0cc), size = DSS_VREG(i, 0x0c8);
    uint32_t fir = DSS_VREG(i, 0x0e0), psz = DSS_VREG(i, 0x0e4), accu = DSS_VREG(i, 0x0e8);
    int32_t pixinc = (int16_t)DSS_VREG(i, 0x0dc), rowinc = (int32_t)DSS_VREG(i, 0x0d8);
    OmapVidFetchCfg c = { .format = (attr >> 1) & 0xf, .fullrange = (attr >> 11) & 1 };
    static const int16_t defc[3][3] = { { 298, 409, 0 }, { 298, -208, -100 }, { 298, 0, 517 } };
    int ow = (size & 0x7ff) + 1, oh = ((size >> 16) & 0x7ff) + 1;
    bool hrs = attr & 0x20, vrs = attr & 0x40;
    int hinc = 1024, vinc = 1024;
    int64_t hacc, vacc;
    uint32_t *lines[2] = { NULL, NULL }, *cur;
    int lid[2] = { -1, -1 };
    int x, y;

    switch (c.format) {
    case 0x4: case 0x5: case 0x6: case 0xa: case 0xb: c.bpp = 2; break;
    case 0x9: c.bpp = 3; break;
    case 0x8: case 0xc: case 0xd: case 0xe: c.bpp = 4; break;
    default:
        omap_dss_vid_warn(i, 0, "pixel format");
        return false;
    }
    if (attr & (3 << 12) || (attr & (1 << 18))) {
        omap_dss_vid_warn(i, 1, "rotation");
    }
    if (attr & (1 << 17)) {
        omap_dss_vid_warn(i, 2, "big-endian pixel data");
    }
    ow = MIN(ow, 1920);
    oh = MIN(oh, 1080);
    if (pixinc == 0) {
        pixinc = 1;
    }
    if (rowinc == 0) {
        rowinc = 1;
    }
    c.base = DSS_VREG(i, 0x0bc);
    c.pstep = c.bpp + pixinc - 1;
    c.srcw = hrs ? (psz & 0x7ff) + 1 : ow;
    c.srch = vrs ? ((psz >> 16) & 0x7ff) + 1 : oh;
    c.srcw = MIN(c.srcw, 2048);
    c.srch = MIN(c.srch, 2048);
    c.rstride = (int64_t)(c.srcw - 1) * c.pstep + c.bpp + rowinc - 1;
    if (c.format == 0xa || c.format == 0xb) {
        if (pixinc != 1) {
            omap_dss_vid_warn(i, 3, "YUV PIXEL_INC != 1");
        }
        c.pstep = 2;
        c.rstride = (int64_t)c.srcw * 2 + rowinc - 1;
    }

    if (hrs) {
        hinc = (fir & 0x1fff) ? MIN(fir & 0x1fff, 4096)
                              : MIN(1024 * c.srcw / ow, 4096);
    }
    if (vrs) {
        vinc = ((fir >> 16) & 0x1fff) ? MIN((fir >> 16) & 0x1fff, 4096)
                                      : MIN(1024 * c.srch / oh, 4096);
    }
    hacc = hrs ? (accu & 0x3ff) : 0;
    vacc = vrs ? ((accu >> 16) & 0x3ff) : 0;

    /* CSC coefficients: COEF0 = RCR:RY, COEF1 = GY:RCB, COEF2 = GCB:GCR, COEF3 = BCR:BY,
     * COEF4 = BCB (TRM tables 12-235..12-243). */
    if (attr & (1 << 9)) {
        uint32_t k0 = DSS_VREG(i, 0x130), k1 = DSS_VREG(i, 0x134), k2 = DSS_VREG(i, 0x138),
                 k3 = DSS_VREG(i, 0x13c), k4 = DSS_VREG(i, 0x140);

        c.coef[0][0] = omap_dss_sext11(k0);       c.coef[0][1] = omap_dss_sext11(k0 >> 16);
        c.coef[0][2] = omap_dss_sext11(k1);
        c.coef[1][0] = omap_dss_sext11(k1 >> 16); c.coef[1][1] = omap_dss_sext11(k2);
        c.coef[1][2] = omap_dss_sext11(k2 >> 16);
        c.coef[2][0] = omap_dss_sext11(k3);       c.coef[2][1] = omap_dss_sext11(k3 >> 16);
        c.coef[2][2] = omap_dss_sext11(k4);
    } else {
        for (y = 0; y < 3; y++) {
            for (x = 0; x < 3; x++) {
                c.coef[y][x] = defc[y][x];
            }
        }
    }

    lines[0] = g_new(uint32_t, c.srcw);
    lines[1] = g_new(uint32_t, c.srcw);
    for (y = 0; y < oh; y++) {
        int64_t vp = (((int64_t)(2 * y + 1) * vinc) >> 1) - 512 + vacc;
        int r0, r1;
        uint32_t fy;
        const uint32_t *l0, *l1;

        vp = MAX(vp, 0);
        vp = MIN(vp, (int64_t)(c.srch - 1) * 1024);
        r0 = vp >> 10;
        r1 = MIN(r0 + 1, c.srch - 1);
        fy = (vp & 1023) >> 2;
        for (x = 0; x < 2; x++) {       /* parity-indexed 2-line cache */
            int r = x ? r1 : r0;

            if (lid[r & 1] != r && (x == 0 || fy)) {
                omap_dss_vid_row(&c, r, lines[r & 1]);
                lid[r & 1] = r;
            }
        }
        l0 = lines[r0 & 1];
        l1 = fy ? lines[r1 & 1] : l0;
        cur = dst + (size_t)y * ow;
        for (x = 0; x < ow; x++) {
            int64_t hp = (((int64_t)(2 * x + 1) * hinc) >> 1) - 512 + hacc;
            int c0, c1;
            uint32_t fx, p0, p1;

            hp = MAX(hp, 0);
            hp = MIN(hp, (int64_t)(c.srcw - 1) * 1024);
            c0 = hp >> 10;
            c1 = MIN(c0 + 1, c.srcw - 1);
            fx = (hp & 1023) >> 2;
            p0 = fx ? omap_dss_lerp(l0[c0], l0[c1], fx) : l0[c0];
            if (fy) {
                p1 = fx ? omap_dss_lerp(l1[c0], l1[c1], fx) : l1[c0];
                p0 = omap_dss_lerp(p0, p1, fy);
            }
            cur[x] = p0;
        }
    }
    g_free(lines[0]);
    g_free(lines[1]);
    *w = ow;
    *h = oh;
    return true;
}


/* ==== BEGIN OVERLAY MANAGER (compositing policy) ==== */
/*
 * DISPC overlay manager / alpha blender -- compositing POLICY only.  Pixel fetch
 * (format decode, YUV->RGB, scaling) is somebody else's job; this code consumes one
 * ARGB8888 buffer per pipeline and produces the final LCD pixels.
 *
 * Everything below follows TRM SPRUGR0C section 12.4.2.4 "Overlay Support"
 * (12.4.2.4.1 Priority Rule, 12.4.2.4.2 Transparency Color Keys, Figure 12-84 alpha
 * blender), 12.5.3.5.3 "LCD Overlay", and the register descriptions of DISPC_CONFIG
 * (Table 12-165), DISPC_DEFAULT_COLOR_m (12-167), DISPC_TRANS_COLOR_m (12-169),
 * DISPC_GLOBAL_ALPHA (12-183).  Only the LCD output (channel 0) is modelled; a pipeline
 * whose GFXCHANNELOUT/VIDCHANNELOUT bit selects the digital output is not on the LCD.
 *
 * Normal mode (DISPC_CONFIG[18] LCDALPHABLENDERENABLE = 0), 12.4.2.4.1: stacking is
 *   background < GFX < VID1 < VID2, opaque, no blending.  Colour key
 *   (TCKLCDENABLE bit 10, TCKLCDSELECTION bit 11, key = DISPC_TRANS_COLOR0[23:0]):
 *   - SELECTION=1 "video source key": a VID1/VID2 pixel whose encoded colour equals the
 *     key is not displayed; what is underneath (lower layer / background) shows.
 *   - SELECTION=0 "graphics destination key": only where GFX overlaps a video layer,
 *     GFX pixels that differ from the key are displayed OVER the video; GFX pixels that
 *     equal the key let the video show.  Outside overlap the key is ignored.
 *   (The TRM says the two keys cannot be active at once; the single SELECTION bit
 *   makes that automatic.)
 * Alpha mode (LCDALPHABLENDERENABLE = 1), 12.4.2.4.1 + Figure 12-84: stacking is
 *   background < VID1 < VID2 < GFX, blended:
 *     c = background; if VID1: c = VID1 (VID1 has no alpha, Figure 12-84)
 *     if VID2: a = VID2pixelalpha * VID2GLOBALALPHA/255 ; c = VID2*a + c*(1-a)
 *     if GFX : a = GFXpixelalpha  * GFXGLOBALALPHA/255  ; c = GFX *a + c*(1-a)
 *   Pixel alpha is 0xFF for formats without alpha (12.4.2.4 text).  Only the GFX
 *   source key exists in alpha mode (12.4.2.4.2.2): GFX pixel == key is treated as
 *   absent.  With the key's SELECTION=1 in alpha mode the key is ignored (LOG_UNIMP).
 *   The colour-key comparison uses only the RGB part of an ARGB pixel.
 * Background colour: DISPC_DEFAULT_COLOR0[23:0] shows wherever no layer contributes.
 *
 * The AM35x DISPC has no "premultiplied alpha" control (that is OMAP4); the layer
 * flag `premult` exists for callers whose fetch stage yields premultiplied data and
 * defaults to false.
 */
enum { OMAP_DSS_L_GFX, OMAP_DSS_L_VID1, OMAP_DSS_L_VID2, OMAP_DSS_NLAYERS };

/*
 * Per-pipeline compositor input.  `argb` is a window-sized buffer of x8r8g8b8/a8r8g8b8
 * pixels (alpha in bits 31:24, only looked at when has_alpha), row pitch `stride`
 * in PIXELS, covering LCD rectangle (x,y,w,h).  For OMAP_DSS_L_GFX only, argb == NULL
 * means "the GFX pixels are already in the console surface" (current GFX path through
 * framebuffer_update_display); they are then taken as fully opaque and the GFX
 * window is the whole surface.
 */
typedef struct OmapDssLayer {
    bool enabled;       /* pipeline enabled, on the LCD channel, and buffer valid */
    int x, y, w, h;     /* window position/size on the LCD (already scaled size) */
    const uint32_t *argb;
    int stride;         /* pixels */
    bool has_alpha;     /* format carries a per-pixel alpha in bits 31:24 */
    bool premult;       /* colour channels are premultiplied by pixel alpha */
    int key_bits;       /* encoding for key compare: 24 (RGB24/32), 16 (RGB565),
                           12 (RGB444); 0 = cannot compare (CLUT/YUV): key ignored */
} OmapDssLayer;

typedef struct OmapDssOverlayCfg {
    bool alpha_mode;    /* DISPC_CONFIG[18] LCDALPHABLENDERENABLE */
    bool key_en;        /* DISPC_CONFIG[10] TCKLCDENABLE */
    bool key_src;       /* DISPC_CONFIG[11] TCKLCDSELECTION: 1 video source key */
    uint32_t key;       /* DISPC_TRANS_COLOR0[23:0] */
    uint32_t bg;        /* DISPC_DEFAULT_COLOR0[23:0] */
    uint8_t galpha[OMAP_DSS_NLAYERS]; /* GFXGLOBALALPHA, 255, VID2GLOBALALPHA */
} OmapDssOverlayCfg;

/* Does the encoded pixel `px` (8-bit-per-channel RGB) equal the TRANS_COLOR key? */
static bool omap_dss_key_match(uint32_t px, uint32_t key, int bits)
{
    switch (bits) {
    case 24:
        return (px & 0xffffff) == (key & 0xffffff);
    case 16:
        return ((((px >> 19) & 0x1f) << 11) | (((px >> 10) & 0x3f) << 5) |
                ((px >> 3) & 0x1f)) == (key & 0xffff);
    case 12:
        return ((((px >> 20) & 0xf) << 8) | (((px >> 12) & 0xf) << 4) |
                ((px >> 4) & 0xf)) == (key & 0xfff);
    default:
        return false;
    }
}

/* dst*(1-a) + src*a per channel, a in 0..255; premult: src already scaled by a */
static uint32_t omap_dss_mix(uint32_t src, uint32_t dst, unsigned a, bool premult,
                             unsigned ga)
{
    uint32_t out = 0;
    int sh;

    for (sh = 0; sh < 24; sh += 8) {
        unsigned s = (src >> sh) & 0xff, d = (dst >> sh) & 0xff, o;

        if (premult) {
            s = (s * ga + 127) / 255;           /* apply global alpha to premult src */
            o = s + (d * (255 - a) + 127) / 255;
            if (o > 255) {
                o = 255;
            }
        } else {
            o = (s * a + d * (255 - a) + 127) / 255;
        }
        out |= o << sh;
    }
    return out;
}

/*
 * Final colour of one LCD pixel.  px[i] valid iff (present >> i) & 1.
 */
static uint32_t omap_dss_compose_px(const OmapDssOverlayCfg *c, const uint32_t px[3],
                                    unsigned present, const OmapDssLayer *l)
{
    uint32_t out = c->bg & 0xffffff;
    int i;

    if (!c->alpha_mode) {
        if (c->key_en && c->key_src) {                  /* video source key */
            for (i = OMAP_DSS_L_VID1; i <= OMAP_DSS_L_VID2; i++) {
                if (((present >> i) & 1) &&
                    omap_dss_key_match(px[i], c->key, l[i].key_bits)) {
                    present &= ~(1u << i);
                }
            }
        }
        if (c->key_en && !c->key_src && (present & 1) && (present & 6) &&
            !omap_dss_key_match(px[0], c->key, l[0].key_bits)) {
            return px[0] & 0xffffff;        /* destination key: GFX over the video */
        }
        for (i = OMAP_DSS_L_VID2; i >= OMAP_DSS_L_GFX; i--) {   /* VID2 > VID1 > GFX */
            if ((present >> i) & 1) {
                return px[i] & 0xffffff;
            }
        }
        return out;
    }

    /* alpha mode: background < VID1 < VID2 < GFX */
    if (c->key_en && !c->key_src && (present & 1) &&
        omap_dss_key_match(px[0], c->key, l[0].key_bits)) {
        present &= ~1u;                                 /* GFX source key */
    }
    if (present & 2) {
        out = px[1] & 0xffffff;
    }
    for (i = OMAP_DSS_L_VID2; ; i = OMAP_DSS_L_GFX) {   /* VID2 first, then GFX */
        if ((present >> i) & 1) {
            unsigned pa = l[i].has_alpha ? px[i] >> 24 : 255;
            unsigned ga = c->galpha[i];
            unsigned a = (pa * ga + 127) / 255;

            out = omap_dss_mix(px[i], out, a, l[i].premult && l[i].has_alpha, ga);
        }
        if (i == OMAP_DSS_L_GFX) {
            break;
        }
    }
    return out;
}
/* ==== END OVERLAY MANAGER CORE ==== */


#define DISPC_CONFIG             0x444
#define DISPC_CONFIG_TCKLCDENABLE      (1 << 10)
#define DISPC_CONFIG_TCKLCDSELECTION   (1 << 11)
#define DISPC_CONFIG_LCDALPHABLENDER   (1 << 18)
#define DISPC_DEFAULT_COLOR0     0x44c
#define DISPC_TRANS_COLOR0       0x454
#define DISPC_GLOBAL_ALPHA       0x474
#define DISPC_GFX_ATTR_CHANNELOUT      (1 << 8)     /* GFXCHANNELOUT: 1 = digital */
#define DISPC_VID_ATTR_CHANNELOUT      (1 << 16)    /* VIDCHANNELOUT: 1 = digital */

/* Is pipeline i (OMAP_DSS_L_*) enabled and routed to the LCD output? */
static bool omap_dss_pipe_on_lcd(OmapDssState *s, int i)
{
    uint32_t attr = s->regs[(i == OMAP_DSS_L_GFX ? 0x4a0 : omap_dss_vid[i - 1].attr) / 4];

    if (!(s->regs[DISPC_CONTROL / 4] & 1) || !(attr & 1)) {
        return false;
    }
    return !(attr & (i == OMAP_DSS_L_GFX ? DISPC_GFX_ATTR_CHANNELOUT
                                         : DISPC_VID_ATTR_CHANNELOUT));
}

/*
 * True when the LCD overlay has to be composited by omap_dss_compose() at all: some
 * video pipeline is on the LCD, or the alpha blender is on (global alpha / colour key
 * can then modify even a lone GFX layer).  Otherwise GFX alone is already the output.
 */
static bool omap_dss_overlay_active(OmapDssState *s)
{
    return s->gl_valid ||
           omap_dss_pipe_on_lcd(s, OMAP_DSS_L_VID1) ||
           omap_dss_pipe_on_lcd(s, OMAP_DSS_L_VID2) ||
           (s->regs[DISPC_CONFIG / 4] & DISPC_CONFIG_LCDALPHABLENDER);
}

/*
 * Fill the register-derived parts of layer i: .enabled (incl. LCD routing), the
 * window rectangle and .key_bits.  The fetch stage fills argb/stride/has_alpha/premult
 * (and may override w/h with the post-scaling size).
 */
static void omap_dss_layer_from_regs(OmapDssState *s, int i, OmapDssLayer *l)
{
    uint32_t attr, size, pos;
    int format;

    memset(l, 0, sizeof(*l));
    if (i == OMAP_DSS_L_GFX) {
        attr = s->regs[DISPC_GFX_ATTRIBUTES / 4];
        size = s->regs[DISPC_GFX_SIZE / 4];
        pos = 0;                    /* GFX_POSITION ignored, see file header */
    } else {
        attr = s->regs[omap_dss_vid[i - 1].attr / 4];
        size = s->regs[omap_dss_vid[i - 1].size / 4];
        pos = s->regs[omap_dss_vid[i - 1].pos / 4];
    }
    format = (attr >> 1) & 0xf;
    l->enabled = omap_dss_pipe_on_lcd(s, i);
    l->w = (size & 0x7ff) + 1;
    l->h = ((size >> 16) & 0x7ff) + 1;
    l->x = pos & 0x7ff;
    l->y = (pos >> 16) & 0x7ff;
    /* TRANS_COLOR encoding per format, Table 12-169 */
    switch (format) {
    case 0x4: case 0x5: l->key_bits = 12; break;            /* RGB12, ARGB16-4444 */
    case 0x6: l->key_bits = 16; break;                      /* RGB16 */
    case 0x8: case 0x9: case 0xc: case 0xd: case 0xe: l->key_bits = 24; break;
    default: l->key_bits = 0; break;     /* CLUT index / YUV: not comparable here */
    }
}

/*
 * Compose the LCD overlay into `surface` (x8r8g8b8, bits 31:24 written as 0).
 *
 * layers[OMAP_DSS_L_GFX] with argb == NULL means GFX is already in the surface (the
 * framebuffer_update_display() path); it is read from there, assumed opaque, and
 * overwritten with the composed row.  The surface must therefore hold fresh GFX
 * pixels each time this is called (force a GFX redraw whenever
 * omap_dss_overlay_active()).  Returns true if the surface was modified (caller must
 * then mark the whole frame dirty); false means nothing to do.
 *
 * Opaque GFX frames (e.g. the host-GLES HMI frames: a8r8g8b8 with alpha forced 0xff,
 * fetched via the GFX path so alpha is never even looked at) pass through
 * unchanged unless a video layer, key or the alpha blender is explicitly enabled.
 */
static bool omap_dss_compose(OmapDssState *s, DisplaySurface *surface,
                             const OmapDssLayer in[OMAP_DSS_NLAYERS])
{
    static bool warned_key, warned_sel;
    OmapDssOverlayCfg c;
    OmapDssLayer l[OMAP_DSS_NLAYERS];
    uint32_t cfg = s->regs[DISPC_CONFIG / 4], ga = s->regs[DISPC_GLOBAL_ALPHA / 4];
    int sw = surface_width(surface), sh = surface_height(surface);
    uint32_t *grow;

    if (s->panel_top && s->panel_top < sh) {
        sh = s->panel_top;              /* rows below belong to the control-panel strip */
    }
    int i, x, y;

    if (!omap_dss_overlay_active(s)) {
        return false;
    }
    memcpy(l, in, sizeof(l));
    c.alpha_mode = cfg & DISPC_CONFIG_LCDALPHABLENDER;
    c.key_en = cfg & DISPC_CONFIG_TCKLCDENABLE;
    c.key_src = cfg & DISPC_CONFIG_TCKLCDSELECTION;
    c.key = s->regs[DISPC_TRANS_COLOR0 / 4] & 0xffffff;
    c.bg = s->regs[DISPC_DEFAULT_COLOR0 / 4] & 0xffffff;
    c.galpha[OMAP_DSS_L_GFX] = ga & 0xff;
    c.galpha[OMAP_DSS_L_VID1] = 255;
    c.galpha[OMAP_DSS_L_VID2] = (ga >> 16) & 0xff;

    if (c.key_en && c.alpha_mode && c.key_src && !warned_sel) {
        warned_sel = true;
        qemu_log_mask(LOG_UNIMP, "omap_dss: TCKLCDSELECTION=1 in alpha mode is not "
                      "defined by the TRM (only GFX source key); key ignored\n");
    }
    if (c.key_en && !warned_key) {
        for (i = 0; i < OMAP_DSS_NLAYERS; i++) {
            if (l[i].enabled && l[i].key_bits == 0 &&
                (i == OMAP_DSS_L_GFX ? !c.key_src : c.key_src)) {
                warned_key = true;
                qemu_log_mask(LOG_UNIMP, "omap_dss: colour key on a CLUT/YUV pipeline "
                              "(layer %d) is not supported; key ignored there\n", i);
            }
        }
    }

    if (!l[OMAP_DSS_L_GFX].argb) {      /* GFX lives in the surface */
        l[OMAP_DSS_L_GFX].x = l[OMAP_DSS_L_GFX].y = 0;
        l[OMAP_DSS_L_GFX].w = sw;
        l[OMAP_DSS_L_GFX].h = sh;
        l[OMAP_DSS_L_GFX].has_alpha = false;
        l[OMAP_DSS_L_GFX].premult = false;
        l[OMAP_DSS_L_GFX].enabled = true;   /* caller only calls with GFX enabled */
    }
    grow = g_new(uint32_t, sw);
    for (y = 0; y < sh; y++) {
        uint32_t *d = (uint32_t *)(surface_data(surface) + y * surface_stride(surface));

        memcpy(grow, d, sw * sizeof(uint32_t));
        for (x = 0; x < sw; x++) {
            uint32_t px[OMAP_DSS_NLAYERS];
            unsigned present = 0;

            for (i = 0; i < OMAP_DSS_NLAYERS; i++) {
                const OmapDssLayer *p = &l[i];

                if (!p->enabled || x < p->x || x >= p->x + p->w ||
                    y < p->y || y >= p->y + p->h) {
                    continue;
                }
                px[i] = p->argb ? p->argb[(y - p->y) * p->stride + (x - p->x)]
                                : grow[x];
                present |= 1u << i;
            }
            d[x] = omap_dss_compose_px(&c, px, present, l);
        }
    }
    g_free(grow);
    return true;
}

/*
 * Did the guest write the GFX framebuffer (s->fbsection) since the last check?  Reads and
 * clears the VGA dirty bits of the section, exactly as framebuffer_update_display() does, so
 * a write is reported once.  No section (not RAM / never mapped) counts as dirty.
 */
static bool omap_dss_gfx_dirty(OmapDssState *s)
{
    MemoryRegionSection *sec = &s->fbsection;
    DirtyBitmapSnapshot *snap;
    hwaddr len;
    bool dirty;

    if (!sec->mr) {
        return true;
    }
    len = int128_get64(sec->size);
    snap = memory_region_snapshot_and_clear_dirty(sec->mr, sec->offset_within_region, len,
                                                  DIRTY_MEMORY_VGA);
    dirty = memory_region_snapshot_get_dirty(sec->mr, snap, sec->offset_within_region, len);
    g_free(snap);
    return dirty;
}

/*
 * Show the guest's VID2 pipe?  io-winmgr puts every visible KD window on VID2 (winmgr.conf
 * plane 3).  A GL client's window buffer there stays empty in the emulator (all GL renders
 * on the host and reaches the screen as the synthetic VID1 layer), so showing it covers the
 * GL picture with black (App Manager and its sub-apps, LOG (58)).  A window the guest CPU-
 * draws (EGL_KHR_lock_surface: MM_AnimationServiceUnified's welcome clip) has real pixels
 * there and must show.  libs/gles reports those buffers (GLH_GUEST_FB), so VID2 shows iff
 * its base address lies in one.  CCR_DSS_HIDE_VID2=1 / CCR_DSS_SHOW_VID2=1 force either way.
 * (Until 2026-12-14 ccrvm forced HIDE for every boot, which blanked the welcome clip.)
 */
static bool omap_dss_show_vid2(OmapDssState *s)
{
    static int force = -1;      /* 0 hide, 1 show, 2 auto */

    if (force < 0) {
        force = getenv("CCR_DSS_HIDE_VID2") ? 0 : getenv("CCR_DSS_SHOW_VID2") ? 1 : 2;
    }
    if (force < 2) {
        return force;
    }
    return gles_host_guest_fb(s->regs[omap_dss_vid[1].ba0 / 4]);
}

static bool omap_dss_gfx_update_screen(void *opaque)
{
    OmapDssState *s = opaque;
    DisplaySurface *surface;
    drawfn draw_line;
    uint32_t attr, size, rowinc, pixinc;
    uint32_t clut[256];
    int width, height, format, bpp_bits;
    int step, linesize, first, last;
    hwaddr base;
    bool gfx_off;

    s->rep_first = s->rep_last = -1;
    if (!(s->regs[DISPC_CONTROL / 4] & 1)) {
        return true;                    /* LCDENABLE clear */
    }

    attr = s->regs[DISPC_GFX_ATTRIBUTES / 4];
    gfx_off = !(attr & 1);              /* GFXENABLE clear */
    if (gfx_off) {
        /* The graphics pipe may be off while the video pipes / the host HMI frame still show:
         * keep compositing (background colour + overlays), just don't fetch GFX memory. */
        if (!omap_dss_overlay_active(s)) {
            return true;
        }
        attr = (attr & ~0x1eu) | (0x6 << 1);    /* any valid format; nothing is read */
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
    /* console = head-unit image + control-panel strip below it (0 rows if disabled) */
    s->panel_top = ccr_panel_height() ? height : 0;
    ccr_panel_set_geometry(width, s->panel_top);
    if (width != surface_width(surface) ||
        height + ccr_panel_height() != surface_height(surface)) {
        qemu_console_resize(s->con, width, height + ccr_panel_height());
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
    {   /*
         * Host-rendered (GLES offload) frame = the HMI window.  On the real unit io-winmgr puts
         * the HMI on WFD plane 2 (DSS VID1) and the animation on plane 3 (VID2), both with source
         * alpha (winmgr.conf); the GFX pipe is not the HMI.  The window manager can't program
         * VID1 for the (emulated) HMI render, so the frame is kept here and composited as a
         * synthetic VID1 layer whenever the guest has not enabled VID1 itself.
         */
        uint32_t fw, fh;
        size_t fn;

        if (!s->gl_buf) {
            s->gl_buf = g_new(uint32_t, 1920 * 1080);
        }
        fn = gles_host_take_frame(&s->gl_seq, (uint8_t *)s->gl_buf, 1920 * 1080 * 4, &fw, &fh);
        if (fn) {
            s->gl_w = fw;
            s->gl_h = fh;
            s->gl_valid = true;
            s->invalidate = 1;
        }
    }
    if (s->invalidate && !gfx_off) {
        framebuffer_update_memory_section(&s->fbsection, s->sysmem, base,
                                          height, step);
    }

    {   /* a video pipeline turning off must restore the graphics layer underneath */
        bool vid_on = omap_dss_overlay_active(s);

        if (vid_on != s->vid_was_on) {
            s->invalidate = 1;
            s->vid_was_on = vid_on;
        }
        /*
         * The overlays are CPU-drawn into the surface on top of the GFX pixels, and
         * omap_dss_compose() reads GFX back out of the surface, so a compose always needs a
         * full GFX redraw first (the reason this used to be forced on every refresh).  But
         * when nothing the frame is made of changed, the surface already holds exactly this
         * frame: skip the redraw + compose (it was ~half of QEMU's idle CPU with the HMI up).
         * Repaint when: s->invalidate (a picture register changed, resize, the UI backend asked,
         * a new host-GL frame, the pointer moved, an overlay switched on/off); a guest VID1/VID2
         * pipe is on (their buffers are not dirty-tracked); the GFX palette is used (the CLUT
         * lives in guest memory, not tracked either); the GFX framebuffer memory was written.
         */
        if (vid_on && !s->invalidate &&
            (omap_dss_pipe_on_lcd(s, OMAP_DSS_L_VID1) ||
             omap_dss_pipe_on_lcd(s, OMAP_DSS_L_VID2) ||
             (!gfx_off && format <= 0x3) ||
             (!gfx_off && omap_dss_gfx_dirty(s)))) {
            s->invalidate = 1;
        }
        if (vid_on && !s->invalidate) {
            return true;            /* unchanged: s->rep_first stays -1, nothing to update */
        }
    }
    first = 0;
    last = height - 1;
    if (!gfx_off) {
        framebuffer_update_display(surface, &s->fbsection, width, height,
                                   step, linesize, 0, s->invalidate,
                                   draw_line, clut, &first, &last);
    }

    if (omap_dss_overlay_active(s)) {
        static uint32_t *vbuf[2];
        OmapDssLayer layers[OMAP_DSS_NLAYERS];
        int i;

        memset(layers, 0, sizeof(layers));
        for (i = 0; i < OMAP_DSS_NLAYERS; i++) {
            omap_dss_layer_from_regs(s, i, &layers[i]);
        }
        if (!gfx_off && ((attr >> 1) & 0xf) == 0xc && width * height <= 1920 * 1080) {
            /* ARGB32 graphics: the compositor needs the per-pixel alpha, which the
             * console-surface draw path drops */
            static uint32_t *gbuf;

            if (!gbuf) {
                gbuf = g_new(uint32_t, 1920 * 1080);
            }
            physical_memory_read(base, gbuf, (size_t)width * height * 4);
            layers[OMAP_DSS_L_GFX].argb = gbuf;
            layers[OMAP_DSS_L_GFX].stride = width;
            layers[OMAP_DSS_L_GFX].x = layers[OMAP_DSS_L_GFX].y = 0;
            layers[OMAP_DSS_L_GFX].w = width;
            layers[OMAP_DSS_L_GFX].h = height;
            layers[OMAP_DSS_L_GFX].has_alpha = true;
            layers[OMAP_DSS_L_GFX].premult = false;
            layers[OMAP_DSS_L_GFX].enabled = true;
        }
        for (i = 1; i < OMAP_DSS_NLAYERS; i++) {
            OmapDssLayer *l = &layers[i];
            int w, h, fmt;

            if (i == OMAP_DSS_L_VID1 && !l->enabled && s->gl_valid) {
                l->enabled = true;          /* synthetic HMI layer, see above */
                l->argb = s->gl_buf;
                l->stride = s->gl_w;
                l->x = l->y = 0;
                l->w = s->gl_w;
                l->h = s->gl_h;
                l->has_alpha = true;
                l->premult = false;
                l->key_bits = 0;
                continue;
            }
            if (!l->enabled) {
                continue;
            }
            if (i == OMAP_DSS_L_VID2 && !omap_dss_show_vid2(s)) {
                l->enabled = false;
                continue;
            }
            if (!vbuf[i - 1]) {
                vbuf[i - 1] = g_new(uint32_t, 1920 * 1080);
            }
            if (!omap_dss_vid_fetch(s, i - 1, vbuf[i - 1], &w, &h)) {
                l->enabled = false;
                continue;
            }
            fmt = (s->regs[omap_dss_vid[i - 1].attr / 4] >> 1) & 0xf;
            l->argb = vbuf[i - 1];
            l->stride = w;
            l->w = w;
            l->h = h;
            l->has_alpha = fmt == 0x5 || fmt == 0xc || fmt == 0xd;
            l->premult = false;
        }
        if (omap_dss_compose(s, surface, layers)) {
            first = 0;
            last = height - 1;
        }
    }
    if (first >= 0) {
        qemu_console_update(s->con, 0, first, width, last - first + 1);
        s->rep_first = first;
        s->rep_last = last;
    }
    s->invalidate = 0;

    return true;
}

/* Head-unit image (above), then the control-panel strip below it when the surface has room. */
static bool omap_dss_gfx_update(void *opaque)
{
    OmapDssState *s = opaque;
    int cx, cy, cr = 4;
    bool cmoved, cshow = ccr_panel_cursor_get(&cx, &cy, &cmoved);
    bool inv, ret;
    DisplaySurface *surface;
    int ph = ccr_panel_height(), top = s->panel_top;

    if (cmoved) {
        s->invalidate = 1;      /* repaint everything: wipes the old dot */
    }
    inv = s->invalidate;
    ret = omap_dss_gfx_update_screen(opaque);
    surface = qemu_console_surface(s->con);
    top = s->panel_top;
    bool panel_drew = false;

    if (ph && top && surface_height(surface) == top + ph && surface_width(surface) >= 1) {
        bool d = ccr_panel_take_dirty();

        if (d || inv || surface != s->panel_surface) {
            ccr_panel_draw(surface_data(surface) + (size_t)top * surface_stride(surface),
                           surface_stride(surface), surface_width(surface));
            s->panel_surface = surface;
            qemu_console_update(s->con, 0, top, surface_width(surface), ph);
            panel_drew = true;
        }
    }
    /*
     * Rows rewritten just now hold no old dot: s->rep_first..rep_last of the head-unit image
     * (none when the frame was unchanged and the compose was skipped), plus the strip when it
     * was redrawn.  Everywhere else the surface still holds the dot drawn last time.
     */
#define REPAINTED(yy) ((s->rep_first >= 0 && (yy) >= s->rep_first && (yy) <= s->rep_last) || \
                       (panel_drew && top && (yy) >= top))
    bool dot_hit = (s->rep_first >= 0 && s->rep_first <= cy + cr + 1 &&
                    s->rep_last >= cy - cr - 1) ||
                   (panel_drew && top && cy + cr + 1 >= top);

    /* an unchanged frame still has the dot: nothing to draw, nothing for the window to redo */
    if (cshow && surface_bits_per_pixel(surface) == 32 && (dot_hit || cmoved)) {
        /* pointer marker: white dot with a dark rim (the cocoa window shows no host cursor) */
        int w = surface_width(surface), h = surface_height(surface), x, y;

        if (dot_hit) {  /* keep what the dot covers, for ccr_screen (reads the frame without
                         * it): only rows just repainted, the others still hold the old save */
            uint32_t *save = ccr_panel_cursor_patch_buf(cx, cy);

            QEMU_BUILD_BUG_ON(CCR_CURSOR_PATCH != 11);  /* 2 * (cr + 1) + 1 */
            for (y = cy - cr - 1; y <= cy + cr + 1; y++) {
                if (!REPAINTED(y)) {
                    continue;
                }
                for (x = cx - cr - 1; x <= cx + cr + 1; x++) {
                    if (x >= 0 && y >= 0 && x < w && y < h) {
                        save[(y - (cy - cr - 1)) * CCR_CURSOR_PATCH + (x - (cx - cr - 1))] =
                            ((uint32_t *)(surface_data(surface) +
                                          (size_t)y * surface_stride(surface)))[x];
                    }
                }
            }
        }
        for (y = cy - cr - 1; y <= cy + cr + 1; y++) {
            for (x = cx - cr - 1; x <= cx + cr + 1; x++) {
                int d2 = (x - cx) * (x - cx) + (y - cy) * (y - cy);

                if (x < 0 || y < 0 || x >= w || y >= h || d2 > (cr + 1) * (cr + 1)) {
                    continue;
                }
                ((uint32_t *)(surface_data(surface) + (size_t)y * surface_stride(surface)))[x] =
                    d2 <= cr * cr ? 0xffffffff : 0xff000000;
            }
        }
        qemu_console_update(s->con, cx - cr - 1, cy - cr - 1, 2 * cr + 3, 2 * cr + 3);
    }
#undef REPAINTED
    return ret;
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
