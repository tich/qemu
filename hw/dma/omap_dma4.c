/*
 * TI OMAP3 System DMA (SDMA/DMA4) controller emulation.
 *
 * Register layout (REVISION, IRQSTATUS_Lx/IRQENABLE_Lx, SYSSTATUS,
 * OCP_SYSCONFIG, CAPS_0/2/3/4, GCR, and the per-channel CCR/CLNK_CTRL/
 * CICR/CSR/CSDP/CEN/CFN/CSSA/CDSA/CSEI/CSFI/CDEI/CDFI/CSAC/CDAC/CCEN/
 * CCFN/COLOR block at 0x80 + channel*0x60) follows the TI OMAP3530 TRM's
 * DMA4 chapter. This was never part of the 2014 qemu-linaro source (that
 * target -- BeagleBoard -- never exercised real DMA transfers), so it's
 * a from-scratch implementation rather than a port.
 *
 * Transfer model: a DRQ (sync event) pulse normally transfers one whole
 * frame (CEN elements) -- matching how hw/sd/omap3_mmc.c signals its DMA
 * request lines once per block becoming available in its FIFO, the only
 * real DMA consumer wired up in this port. But when the channel is
 * configured for real packet synchronization (CCR[5] FS && CCR[18] BS,
 * TRM 9.4.13), CEN is instead the *total* frame size and each DRQ pulse
 * only moves one packet (CSFI or CDFI elements); see the comment on
 * omap3_sdma_run_frame() for why this distinction is load-bearing, not
 * cosmetic. A channel with SYNC==0 (no peripheral sync) instead runs its
 * entire transfer immediately when enabled, matching auto/software-
 * triggered transfers.
 *
 * Addressing modes (SRC_AMODE/DST_AMODE): constant (no increment),
 * post-increment (address advances by the element size each element),
 * and single/double-index (address additionally advances by the
 * configured CSEI/CDEI each element and CSFI/CDFI each frame) are all
 * implemented. 2D element/frame indexing beyond that (double-index
 * mode's distinct per-axis stepping) is approximated by single-index
 * handling, which is exact for the linear 1D transfers every consumer
 * in this tree actually performs.
 *
 * Level-sensitive packet sync (2026-12-14, LOG (121)): request lines
 * registered with omap3_sdma_set_level_sync() (the McBSPs) are serviced
 * the way TRM 9.4.13 describes -- one packet per service, repeated while
 * the peripheral holds the line high, across frame/block/link boundaries,
 * and started at once when a channel is enabled with its line already
 * high (omap3_sdma_run_level()). CCEN is exact for those channels. Other
 * lines keep the pulse model below. Channel linking (CLNK_CTRL
 * ENABLE_LNK) is implemented for every channel: at block end the linked
 * channel is (re)enabled, which makes a self-link a circular ring.
 *
 * CCR's sync number is 7 bits: DMA4_CCRi[4:0] SYNCHRO_CONTROL plus
 * DMA4_CCRi[20:19] SYNCHRO_CONTROL_UPPER as bits 6:5 (TRM SPRUGR0C,
 * sDMA chapter: "SYNCHRO_CONTROL_UPPER ... Two MSBs"), i.e. sync numbers
 * 0-127. Sync numbers are the TRM's S_DMA_n request index + 1: MMC1
 * TX/RX = 61/62, MMC3 TX/RX (S_DMA_76/77) = 77/78 -- the latter is what
 * the CCR's second devb-mmcsd (data flash, dma=77,78) uses. Until
 * 2026-12-11 only bit 19 was decoded (6-bit field), which made 77/78
 * unselectable and MMC3 DMA dead.
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "hw/core/hw-error.h"
#include "hw/core/irq.h"
#include "hw/core/sysbus.h"
#include "hw/arm/omap.h"
#include "qapi/error.h"
#include "system/address-spaces.h"

#define TYPE_OMAP3_SDMA "omap3_sdma"
#define OMAP3_SDMA(obj) OBJECT_CHECK(Omap3SDMAState, (obj), TYPE_OMAP3_SDMA)

#define SDMA_NUM_CHANNELS 32
#define SDMA_CHANNEL_BASE 0x80
#define SDMA_CHANNEL_STRIDE 0x60
#define SDMA_REGION_SIZE 0x1000

/*
 * Bit positions per the real AM35x/OMAP35x TRM (SPRUGR0C) Table 7-37
 * (DMA4_CICRi) and Table 7-39 (DMA4_CSRi) -- these were previously
 * off by 2 bits (FRAME/LAST/BLOCK at 5/6/7 instead of 3/4/5) and
 * included a nonexistent "TD" bit at bit 0 (reserved on real
 * hardware). That meant a real driver's `CICR = 0x8` ("enable end of
 * frame interrupt, disable others" -- TRM's own documented example
 * value) got masked to 0 by the old CICR_MASK, so
 * omap3_sdma_complete() never saw its enable-bit check pass and the
 * real per-channel completion IRQ never fired, even though the data
 * transfer itself completed correctly -- found chasing
 * spi-omap3530.so's DMA-mode transfers timing out forever waiting on
 * exactly this IRQ. See
 * investigations/qnx-panasonic-emulation/LOG.md, 2026-12-03.
 */
#define CICR_DROP_IE    (1 << 1)
#define CICR_HALF_IE    (1 << 2)
#define CICR_FRAME_IE   (1 << 3)
#define CICR_LAST_IE    (1 << 4)
#define CICR_BLOCK_IE   (1 << 5)
#define CICR_MASK       0x0000003e

#define CSR_DROP        (1 << 1)
#define CSR_HALF        (1 << 2)
#define CSR_FRAME       (1 << 3)
#define CSR_LAST        (1 << 4)
#define CSR_BLOCK       (1 << 5)
#define CSR_SYNC        (1 << 6)
#define CSR_MASK        0x0000007e

#define CCR_ENABLE          (1 << 7)
#define CCR_SYNC_LO_MASK    0x1f          /* bits[4:0] */
#define CCR_SYNC_HI         (3 << 19)     /* sync bits 6:5 (SYNCHRO_CONTROL_UPPER); bit 19 = sync bit 5 -- empirically
                                           * confirmed against real MLO
                                           * output: CCR=0x010c40be (bit19
                                           * set, SYNC[4:0]=30) selects
                                           * sync 62 (OMAP3XXX_DMA_MMC1_RX),
                                           * which only works out to
                                           * 30+32. The historical Linux
                                           * omap-dma driver convention of
                                           * bit 23 being the extension was
                                           * wrong for this CCR layout. */
#define CCR_FS              (1 << 5)      /* frame sync; FS=1 && BS=1 ==
                                           * packet synchronization mode
                                           * (TRM 9.4.13): CEN is the total
                                           * frame size, but each DRQ pulse
                                           * only moves one *packet*
                                           * (CSFI or CDFI elements, per
                                           * SEL_SRC_DST_SYNC), not the
                                           * whole frame. */
#define CCR_BS              (1 << 18)
#define CCR_SEL_SRC_DST_SYNC (1 << 24)
#define CCR_SRC_AMODE_SHIFT 12
#define CCR_SRC_AMODE_MASK  0x3
#define CCR_DST_AMODE_SHIFT 14
#define CCR_DST_AMODE_MASK  0x3
#define CCR_MASK            0x03ffffff

#define AMODE_CONSTANT      0
#define AMODE_POST_INC      1
#define AMODE_SINGLE_IDX    2
#define AMODE_DOUBLE_IDX    3

#define CSDP_DATA_TYPE_MASK 0x3
#define CSDP_MASK           0x0000ffff

typedef struct Omap3SDMAChannel {
    uint32_t ccr;
    uint32_t clnk_ctrl;
    uint32_t cicr;
    uint32_t csr;
    uint32_t csdp;
    uint32_t cen;
    uint32_t cfn;
    uint32_t cssa;
    uint32_t cdsa;
    uint32_t csei;
    uint32_t csfi;
    uint32_t cdei;
    uint32_t cdfi;
    uint32_t color;

    /* Live transfer progress; CSAC/CDAC/CCEN/CCFN mirror these back. */
    uint32_t cur_ssa;
    uint32_t cur_dsa;
    uint32_t frames_left;
    uint32_t elements_done;  /* elements moved so far in the current
                              * frame, in packet sync mode; a frame is
                              * split across multiple DRQ pulses there. */
    bool servicing;          /* see omap3_sdma_run_frame()'s header
                              * comment: guards against the synchronous
                              * re-entrant DRQ pulse a packet's last
                              * element can itself trigger. */
    bool pending_retrigger;  /* an element-sync DRQ pulse arrived
                              * nested, while servicing was already
                              * true, and was swallowed rather than
                              * dropped -- consumed as soon as the
                              * current element finishes. See the
                              * elem_sync handling in
                              * omap3_sdma_run_frame(). */
} Omap3SDMAChannel;

typedef struct Omap3SDMAState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq[4];        /* IRQSTATUS_L0..L3 -> real interrupt lines */
    qemu_irq *drq_in;       /* GPIO-in: one per possible sync number */
    int num_drq;

    uint32_t irqstatus[4];
    uint32_t irqenable[4];
    uint32_t sysconfig;
    uint32_t gcr;

    /*
     * A DRQ pulse arrives synchronously from inside the triggering
     * peripheral's own MMIO write handler (e.g. hw/sd/omap3_mmc.c's
     * CMD-register write -> omap3_mmc_command() -> ... ->
     * qemu_irq_raise(dma[1])). Performing the transfer with
     * address_space_read()/write() right there would mean re-entering
     * that same peripheral's MemoryRegion mid-transaction, which
     * QEMU's memory core blocks ("Blocked re-entrant IO"). Worse,
     * deferring it to a bottom-half (the first approach tried here)
     * doesn't actually fix the real problem: the guest CPU keeps
     * running in the meantime, and on real hardware the DMA completes
     * far faster than software can act on it, so guest code that
     * polls for completion immediately after triggering the transfer
     * (as this port's one real consumer, hw/sd/omap3_mmc.c's CMD17/
     * CMD18 handling, does) races ahead of a bottom-half and sees
     * "not done yet". So instead: known peripheral FIFO registers
     * (registered via omap3_sdma_register_fifo()) are read/written
     * through a direct function call that bypasses the MemoryRegion
     * transaction machinery entirely (see hw/sd/omap3_mmc.c's
     * omap3_mmc_fifo_read/write()), which is both safe to call
     * synchronously and has no re-entrancy concern since it never
     * goes through address_space_read/write at all. That makes the
     * whole transfer safe to run synchronously, right when the DRQ
     * fires, matching how fast real DMA hardware actually is relative
     * to guest software.
     */
    struct {
        hwaddr addr;
        DeviceState *target;
    } fifo_map[64];
    int num_fifo;

    /*
     * Level-sensitive packet-sync lines (omap3_sdma_set_level_sync(),
     * used by the McBSPs): the current level of every DRQ input, and
     * which lines are serviced as real levels rather than pulses. See
     * omap3_sdma_run_frame().
     */
    bool drq_level[96];
    bool level_sync[96];

    Omap3SDMAChannel ch[SDMA_NUM_CHANNELS];
} Omap3SDMAState;

static int omap3_sdma_channel_sync(const Omap3SDMAChannel *c)
{
    return (c->ccr & CCR_SYNC_LO_MASK) | (((c->ccr >> 19) & 3) << 5);
}

static unsigned omap3_sdma_elem_size(const Omap3SDMAChannel *c)
{
    switch (c->csdp & CSDP_DATA_TYPE_MASK) {
    case 0: return 1;
    case 1: return 2;
    default: return 4;
    }
}

static void omap3_sdma_update_irq(Omap3SDMAState *s, int group)
{
    qemu_set_irq(s->irq[group],
                 (s->irqstatus[group] & s->irqenable[group]) != 0);
}

static void omap3_sdma_channel_start(Omap3SDMAState *s, int num,
                                     bool link_restart);

static void omap3_sdma_complete(Omap3SDMAState *s, int num)
{
    Omap3SDMAChannel *c = &s->ch[num];
    int group;

    c->csr |= CSR_BLOCK | CSR_FRAME | CSR_LAST;
    c->ccr &= ~CCR_ENABLE;
    /*
     * Channel linking (TRM sDMA "Chaining/linking", DMA4_CLNK_CTRLi:
     * ENABLE_LNK bit 15, NEXTLCH_ID bits 4:0): at the end of the block
     * the linked channel is enabled. A channel linked to itself is the
     * standard circular ring -- what io-audio's deva-ctrl-omap35xx.so
     * sets up for its McBSP PCM buffer (CLNK_CTRL = ch | 0x8000, LOG
     * (121)); without this the audio DMA stopped after one pass over the
     * buffer. The status bits just set stay visible to the IRQ handler.
     */
    if (c->clnk_ctrl & (1u << 15)) {
        int next = c->clnk_ctrl & 0x1f;

        s->ch[next].ccr |= CCR_ENABLE;
        omap3_sdma_channel_start(s, next, true);
    }
    if (c->cicr & (CICR_BLOCK_IE | CICR_FRAME_IE | CICR_LAST_IE)) {
        /*
         * Real TRM (7.3.3.1): DMA4_IRQSTATUS_Lj is updated for all four
         * lines unconditionally on a channel event -- only the actual
         * line assertion is gated per-line by that line's own
         * DMA4_IRQENABLE_Lj. The old code only ever touched line 0, so
         * a channel whose owning driver attaches to a different line
         * (e.g. spi-omap3530.so attaches channel N's completion to
         * line N) never saw its IRQSTATUS bit set at all. See
         * investigations/qnx-panasonic-emulation/LOG.md, 2026-12-03.
         */
        for (group = 0; group < 4; group++) {
            s->irqstatus[group] |= (1 << num);
            omap3_sdma_update_irq(s, group);
        }
    }
}

/* Advance one address by one element according to its addressing mode. */
static uint32_t omap3_sdma_step_addr(uint32_t addr, int amode,
                                     unsigned elem_size, int32_t ei,
                                     bool frame_boundary, int32_t fi)
{
    switch (amode) {
    case AMODE_CONSTANT:
        return addr;
    case AMODE_POST_INC:
        return addr + elem_size + (frame_boundary ? 0 : 0);
    case AMODE_SINGLE_IDX:
    case AMODE_DOUBLE_IDX:
        addr += elem_size + ei;
        if (frame_boundary) {
            addr += fi;
        }
        return addr;
    default:
        return addr;
    }
}

/* Transfer one whole frame (CEN elements) for channel num. */
static DeviceState *omap3_sdma_fifo_lookup(Omap3SDMAState *s, hwaddr addr)
{
    int i;

    for (i = 0; i < s->num_fifo; i++) {
        if (s->fifo_map[i].addr == addr) {
            return s->fifo_map[i].target;
        }
    }
    return NULL;
}

static uint32_t omap3_sdma_fifo_read(DeviceState *fifo, hwaddr addr)
{
    if (object_dynamic_cast(OBJECT(fifo), TYPE_OMAP_MCSPI)) {
        return omap_mcspi_fifo_read(fifo, addr);
    }
    if (object_dynamic_cast(OBJECT(fifo), TYPE_OMAP3_MCBSP)) {
        return omap3_mcbsp_fifo_read(fifo, addr);
    }
    return omap3_mmc_fifo_read(fifo);
}

static void omap3_sdma_fifo_write(DeviceState *fifo, hwaddr addr,
                                  uint32_t value)
{
    if (object_dynamic_cast(OBJECT(fifo), TYPE_OMAP_MCSPI)) {
        omap_mcspi_fifo_write(fifo, addr, value);
    } else if (object_dynamic_cast(OBJECT(fifo), TYPE_OMAP3_MCBSP)) {
        omap3_mcbsp_fifo_write(fifo, addr, value);
    } else {
        omap3_mmc_fifo_write(fifo, value);
    }
}

static void omap3_sdma_elem_read(Omap3SDMAState *s, hwaddr addr,
                                 uint8_t *buf, unsigned elem_size)
{
    DeviceState *fifo = omap3_sdma_fifo_lookup(s, addr);

    if (fifo) {
        uint32_t v = omap3_sdma_fifo_read(fifo, addr);
        memcpy(buf, &v, elem_size);
    } else {
        address_space_read(&address_space_memory, addr,
                           MEMTXATTRS_UNSPECIFIED, buf, elem_size);
    }
}

static void omap3_sdma_elem_write(Omap3SDMAState *s, hwaddr addr,
                                  const uint8_t *buf, unsigned elem_size)
{
    DeviceState *fifo = omap3_sdma_fifo_lookup(s, addr);

    if (fifo) {
        uint32_t v = 0;
        memcpy(&v, buf, elem_size);
        omap3_sdma_fifo_write(fifo, addr, v);
    } else {
        address_space_write(&address_space_memory, addr,
                            MEMTXATTRS_UNSPECIFIED, buf, elem_size);
    }
}

/*
 * Transfer the elements due for one DRQ pulse on channel num.
 *
 * Normally that's the whole frame (CEN elements): see the file header's
 * "block/packet sync" note. But when CCR[5] FS and CCR[18] BS are both
 * set, the channel is in real packet synchronization mode (TRM 9.4.13):
 * CEN is the *total* frame size, and each DRQ pulse only moves one
 * packet of CSFI or CDFI elements (picked by SEL_SRC_DST_SYNC), with
 * the frame completing only once enough pulses have delivered CEN
 * elements in total. Treating every pulse as "whole frame" was a real
 * bug: MLO configures the big QNX001 copy as one CEN=818176-element
 * frame (the entire file) in packet sync mode with a 128-element
 * packet size, so running the whole frame per pulse processed 6392x
 * too much per call.
 *
 * Honoring the real packet size alone isn't enough, though:
 * hw/sd/omap3_mmc.c's omap3_mmc_fifolevel_update() raises its DMA
 * request line synchronously, from inside omap3_mmc_fifo_read(), which
 * is called from inside this function's own per-element loop below. So
 * draining the last element of one packet refills the FIFO for the
 * next block and re-raises the DRQ line *before this call returns* --
 * re-entering the DRQ handler, and this function, from inside itself.
 * Structured as "process one packet, then return", that reentry
 * recurses one call-stack level deeper per packet (confirmed via
 * sampling the live process: 6392 identical recursive frames for the
 * full file) instead of ever unwinding normally. The `servicing` guard
 * turns the nested, reentrant call into a no-op, and the do/while loop
 * below picks up the next packet itself, in this same stack frame,
 * instead of relying on the (still fully real, not bypassed) DRQ raise
 * to drive each successive packet.
 */
static void omap3_sdma_run_frame(Omap3SDMAState *s, int num)
{
    Omap3SDMAChannel *c = &s->ch[num];
    unsigned elem_size = omap3_sdma_elem_size(c);
    int src_amode = (c->ccr >> CCR_SRC_AMODE_SHIFT) & CCR_SRC_AMODE_MASK;
    int dst_amode = (c->ccr >> CCR_DST_AMODE_SHIFT) & CCR_DST_AMODE_MASK;
    uint32_t total_elements = c->cen ? c->cen : 1;
    bool packet_mode = (c->ccr & CCR_FS) && (c->ccr & CCR_BS);
    uint32_t packet_size = total_elements;
    /*
     * CCR.FS=0 is "element synchronization": real peripherals in this
     * mode (e.g. McSPI, whose DRQ reflects its 1-word-deep TX/RX FIFO)
     * pulse their DRQ once per *element*, not once per frame. Running
     * the whole CEN-sized frame synchronously on the first pulse (as
     * the FS=1/no-packet branch below correctly does for block-sync
     * peripherals like MMC) starves any sibling channel -- e.g. the
     * paired RX-direction channel draining the same SPI word -- which
     * only gets to run nested inside *this* call and can't interleave
     * one real element at a time the way actual SPI clocking would.
     * Confirmed 2026-12-06 against the AM35x TRM (SPRUGR0C) DMA4
     * chapter's FS bit description -- see
     * investigations/qnx-panasonic-emulation/LOG.md.
     */
    bool elem_sync = omap3_sdma_channel_sync(c) != 0 &&
                      !(c->ccr & CCR_FS);

    if (c->servicing) {
        c->pending_retrigger = true;
        return;
    }
    c->servicing = true;
    c->pending_retrigger = false;

    if (packet_mode) {
        packet_size = (c->ccr & CCR_SEL_SRC_DST_SYNC)
                      ? (c->csfi & 0xffff) : (c->cdfi & 0xffff);
        if (packet_size == 0) {
            packet_size = total_elements;
        }
    }

    do {
        uint32_t elements;
        uint32_t i;

        if (packet_mode) {
            elements = MIN(packet_size, total_elements - c->elements_done);
        } else if (elem_sync) {
            elements = MIN(1, total_elements - c->elements_done);
        } else {
            elements = total_elements;
        }

        for (i = 0; i < elements; i++) {
            uint8_t buf[4] = {0};

            omap3_sdma_elem_read(s, c->cur_ssa, buf, elem_size);
            omap3_sdma_elem_write(s, c->cur_dsa, buf, elem_size);

            c->cur_ssa = omap3_sdma_step_addr(c->cur_ssa, src_amode, elem_size,
                                              (int16_t)c->csei, false, 0);
            c->cur_dsa = omap3_sdma_step_addr(c->cur_dsa, dst_amode, elem_size,
                                              (int16_t)c->cdei, false, 0);
        }

        if (packet_mode) {
            c->elements_done += elements;
            if (c->elements_done < total_elements) {
                continue;
            }
            c->elements_done = 0;
        } else if (elem_sync) {
            c->elements_done += elements;
            if (c->elements_done < total_elements) {
                /*
                 * Wait for the next real DRQ pulse rather than looping
                 * internally -- see the elem_sync comment above. This
                 * lets a sibling channel (raised synchronously via
                 * this element's own dmarequest_update(), e.g. the
                 * paired RX-direction channel) interleave one element
                 * at a time instead of racing through its own entire
                 * frame while this channel is still stuck on its
                 * first element.
                 *
                 * The *next* pulse for this same channel is also
                 * typically raised synchronously, nested inside the
                 * element processing above (the real peripheral's
                 * dmarequest_update() fires again the instant its
                 * status register shows ready for more). That nested
                 * call arrives while c->servicing is still true here
                 * and gets deferred (pending_retrigger) rather than
                 * dropped -- consume it now so the channel actually
                 * advances, instead of stalling until some unrelated
                 * later event happens to toggle the DRQ line again.
                 */
                if (c->pending_retrigger) {
                    c->pending_retrigger = false;
                    continue;
                }
                c->servicing = false;
                return;
            }
            c->elements_done = 0;
            /* Full frame complete -- apply the same frame-index step
             * as the plain (non-sync) case below. */
            c->cur_ssa = omap3_sdma_step_addr(c->cur_ssa, src_amode, 0, 0,
                                              true, (int16_t)c->csfi);
            c->cur_dsa = omap3_sdma_step_addr(c->cur_dsa, dst_amode, 0, 0,
                                              true, (int16_t)c->cdfi);
        } else {
            /* CSFI/CDFI mean "frame index step" only outside packet
             * mode; in packet mode they're the packet size above. */
            c->cur_ssa = omap3_sdma_step_addr(c->cur_ssa, src_amode, 0, 0,
                                              true, (int16_t)c->csfi);
            c->cur_dsa = omap3_sdma_step_addr(c->cur_dsa, dst_amode, 0, 0,
                                              true, (int16_t)c->cdfi);
        }
        break;
    } while (true);

    if (c->frames_left > 0) {
        c->frames_left--;
    }
    if (c->frames_left == 0) {
        omap3_sdma_complete(s, num);
    } else {
        c->csr |= CSR_FRAME;
        if (c->cicr & CICR_FRAME_IE) {
            s->irqstatus[0] |= (1 << num);
            omap3_sdma_update_irq(s, 0);
        }
    }

    c->servicing = false;
}

static bool omap3_sdma_packet_mode(const Omap3SDMAChannel *c)
{
    return (c->ccr & CCR_FS) && (c->ccr & CCR_BS);
}

static bool omap3_sdma_is_level(Omap3SDMAState *s, const Omap3SDMAChannel *c)
{
    int sync = omap3_sdma_channel_sync(c);

    return sync > 0 && sync < ARRAY_SIZE(s->level_sync) &&
           s->level_sync[sync] && omap3_sdma_packet_mode(c);
}

/*
 * Packet synchronization on a level-sensitive request line
 * (omap3_sdma_set_level_sync()): exactly what TRM 9.4.13 describes --
 * each serviced request moves ONE packet (CDFI elements when destination
 * synchronized, CSFI when source synchronized), and the channel keeps
 * servicing for as long as the peripheral holds its request high. The
 * peripheral lowers the line itself (synchronously, from inside the
 * element writes below -- e.g. omap3_mcbsp_fifo_write() once its TX
 * buffer's free space drops under XTHRESHOLD+1), which ends the loop.
 * Unlike omap3_sdma_run_frame()'s packet branch (which moves a whole
 * frame per pulse, a workaround the MMC path depends on), this never
 * moves more than the peripheral asked for, so a peripheral buffer
 * model (McBSP's 128/1280-word TX buffer) stays honest. Frame and
 * block completion, frame IRQs and linking (circular rings) all happen
 * inside the loop, so a held request runs straight across them.
 */
static void omap3_sdma_run_level(Omap3SDMAState *s, int num)
{
    Omap3SDMAChannel *c = &s->ch[num];
    int sync = omap3_sdma_channel_sync(c);
    unsigned guard = 0;

    if (c->servicing) {
        /* nested request (from our own element writes): the loop below
         * re-reads the level after every packet */
        return;
    }
    c->servicing = true;
    while ((c->ccr & CCR_ENABLE) && s->drq_level[sync] &&
           omap3_sdma_is_level(s, c)) {
        unsigned elem_size = omap3_sdma_elem_size(c);
        int src_amode = (c->ccr >> CCR_SRC_AMODE_SHIFT) & CCR_SRC_AMODE_MASK;
        int dst_amode = (c->ccr >> CCR_DST_AMODE_SHIFT) & CCR_DST_AMODE_MASK;
        uint32_t total = c->cen ? c->cen : 1;
        uint32_t packet = (c->ccr & CCR_SEL_SRC_DST_SYNC)
                          ? (c->csfi & 0xffff) : (c->cdfi & 0xffff);
        uint32_t n, i;

        if (++guard > 65536) {
            /* the peripheral never lowered its request: a mis-programmed
             * channel (e.g. a destination that isn't the peripheral) */
            qemu_log_mask(LOG_GUEST_ERROR, "omap3_sdma: channel %d: sync %d "
                          "request still high after 65536 packets, giving up "
                          "for now\n", num, sync);
            break;
        }
        if (!packet) {
            packet = total;
        }
        n = MIN(packet, total - c->elements_done);
        for (i = 0; i < n; i++) {
            uint8_t buf[4] = {0};

            omap3_sdma_elem_read(s, c->cur_ssa, buf, elem_size);
            omap3_sdma_elem_write(s, c->cur_dsa, buf, elem_size);
            c->cur_ssa = omap3_sdma_step_addr(c->cur_ssa, src_amode, elem_size,
                                              (int16_t)c->csei, false, 0);
            c->cur_dsa = omap3_sdma_step_addr(c->cur_dsa, dst_amode, elem_size,
                                              (int16_t)c->cdei, false, 0);
        }
        c->elements_done += n;
        if (c->elements_done < total) {
            continue;
        }
        c->elements_done = 0;
        if (c->frames_left > 0) {
            c->frames_left--;
        }
        if (c->frames_left == 0) {
            omap3_sdma_complete(s, num);    /* may re-arm it (self-link) */
        } else {
            c->csr |= CSR_FRAME;
            if (c->cicr & CICR_FRAME_IE) {
                int group;

                /* all four IRQSTATUS_Lj, gated by each line's own enable
                 * (TRM 7.3.3.1), same as omap3_sdma_complete() */
                for (group = 0; group < 4; group++) {
                    s->irqstatus[group] |= (1 << num);
                    omap3_sdma_update_irq(s, group);
                }
            }
        }
    }
    c->servicing = false;
}

static void omap3_sdma_channel_start(Omap3SDMAState *s, int num,
                                     bool link_restart)
{
    Omap3SDMAChannel *c = &s->ch[num];

    c->cur_ssa = c->cssa;
    c->cur_dsa = c->cdsa;
    c->frames_left = c->cfn ? c->cfn : 1;
    c->elements_done = 0;
    if (!link_restart) {
        /* a link restart keeps the finished block's status bits for the
         * IRQ handler (see omap3_sdma_complete()) */
        c->csr = 0;
    }

    if (omap3_sdma_channel_sync(c) == 0) {
        /* No peripheral sync: run the whole transfer immediately. */
        while (c->frames_left > 0 && (c->ccr & CCR_ENABLE)) {
            omap3_sdma_run_frame(s, num);
        }
    } else if (omap3_sdma_is_level(s, c) &&
               s->drq_level[omap3_sdma_channel_sync(c)]) {
        /* the peripheral is already requesting: a level is serviced as
         * soon as the channel is enabled, not only on the next edge */
        omap3_sdma_run_level(s, num);
    }
    /* Otherwise wait for DRQ pulses, handled by omap3_sdma_drq_handler(). */
}

static void omap3_sdma_drq_handler(void *opaque, int line, int level)
{
    Omap3SDMAState *s = opaque;
    int ch;

    if (line >= 0 && line < ARRAY_SIZE(s->drq_level)) {
        s->drq_level[line] = level;
    }
    if (!level) {
        return;
    }

    /*
     * Run synchronously: see the Omap3SDMAState::fifo_map comment for
     * why this is both safe (no re-entrant MemoryRegion access, since
     * known peripheral FIFOs are reached via a direct function call)
     * and necessary (guest code polls for completion immediately
     * after triggering the transfer, faster than a deferred bottom-half
     * would run).
     *
     * A DRQ pulse with no matching enabled channel is expected and
     * harmless, not just at startup: qemu_set_irq() isn't edge-
     * detecting, so a peripheral that re-evaluates its DRQ line on
     * every register touch (e.g. hw/ssi/omap_spi.c's
     * omap_mcspi_dmarequest_update(), called once per byte) re-fires
     * this handler on every touch, including ones after this line's
     * own channel has already completed and disabled itself but the
     * peripheral's own status bit hasn't been cleared yet (e.g. a
     * same-direction channel still draining on the other side of a
     * full-duplex transfer). See
     * investigations/qnx-panasonic-emulation/LOG.md, 2026-12-03.
     */
    for (ch = 0; ch < SDMA_NUM_CHANNELS; ch++) {
        Omap3SDMAChannel *c = &s->ch[ch];

        if ((c->ccr & CCR_ENABLE) && omap3_sdma_channel_sync(c) == line) {
            if (omap3_sdma_is_level(s, c)) {
                omap3_sdma_run_level(s, ch);
            } else {
                omap3_sdma_run_frame(s, ch);
            }
        }
    }
}

static uint64_t omap3_sdma_chan_read(Omap3SDMAState *s, int ch, hwaddr off)
{
    Omap3SDMAChannel *c = &s->ch[ch];

    switch (off) {
    case 0x00: return c->ccr;
    case 0x04: return c->clnk_ctrl;
    case 0x08: return c->cicr;
    case 0x0c: return c->csr;
    case 0x10: return c->csdp;
    case 0x14: return c->cen;
    case 0x18: return c->cfn;
    case 0x1c: return c->cssa;
    case 0x20: return c->cdsa;
    case 0x24: return c->csei;
    case 0x28: return c->csfi;
    case 0x2c: return c->cdei;
    case 0x30: return c->cdfi;
    case 0x34: return c->cur_ssa;   /* CSAC */
    case 0x38: return c->cur_dsa;   /* CDAC */
    case 0x3c:                      /* CCEN */
        if (omap3_sdma_is_level(s, c)) {
            /* elements moved so far in the current frame: exact for the
             * level-serviced packet channels (io-audio's
             * omap35xx_position() reads it for the PCM position inside the
             * fragment). Not for the pulse-driven ones: MLO's QNX001 copy
             * hung with it (LOG (121)), it keeps the old approximation. */
            return c->elements_done;
        }
        return c->cen - (c->frames_left ? 1 : 0); /* approx */
    case 0x40: return c->cfn - c->frames_left;           /* CCFN, approx */
    case 0x44: return c->color;
    default:
        qemu_log_mask(LOG_UNIMP, "%s: bad channel register 0x%02x\n",
                      __func__, (int)off);
        return 0;
    }
}

static void omap3_sdma_chan_write(Omap3SDMAState *s, int ch, hwaddr off,
                                  uint64_t value)
{
    Omap3SDMAChannel *c = &s->ch[ch];

    switch (off) {
    case 0x00: {
        bool was_enabled = c->ccr & CCR_ENABLE;
        c->ccr = value & CCR_MASK;
        if (!was_enabled && (c->ccr & CCR_ENABLE)) {
            omap3_sdma_channel_start(s, ch, false);
        }
        break;
    }
    case 0x04: c->clnk_ctrl = value & 0x8000ffff; break;
    case 0x08: c->cicr = value & CICR_MASK; break;
    case 0x0c: c->csr &= ~(value & CSR_MASK); break; /* write-1-to-clear */
    case 0x10: c->csdp = value & CSDP_MASK; break;
    case 0x14: c->cen = value & 0xffffff; break;
    case 0x18: c->cfn = value & 0xffff; break;
    case 0x1c: c->cssa = value; break;
    case 0x20: c->cdsa = value; break;
    case 0x24: c->csei = value & 0xffff; break;
    case 0x28: c->csfi = value & 0xffff; break;
    case 0x2c: c->cdei = value & 0xffff; break;
    case 0x30: c->cdfi = value & 0xffff; break;
    case 0x34: /* CSAC: read-only */
    case 0x38: /* CDAC: read-only */
    case 0x3c: /* CCEN: read-only */
    case 0x40: /* CCFN: read-only */
        break;
    case 0x44: c->color = value; break;
    default:
        qemu_log_mask(LOG_UNIMP, "%s: bad channel register 0x%02x\n",
                      __func__, (int)off);
        break;
    }
}

static uint64_t omap3_sdma_read(void *opaque, hwaddr addr, unsigned size)
{
    Omap3SDMAState *s = opaque;

    if (addr >= SDMA_CHANNEL_BASE) {
        hwaddr rel = addr - SDMA_CHANNEL_BASE;
        int ch = rel / SDMA_CHANNEL_STRIDE;
        hwaddr off = rel % SDMA_CHANNEL_STRIDE;

        if (ch < SDMA_NUM_CHANNELS) {
            return omap3_sdma_chan_read(s, ch, off);
        }
        qemu_log_mask(LOG_UNIMP, "%s: bad channel %d\n", __func__, ch);
        return 0;
    }

    switch (addr) {
    case 0x00: return 0x40;              /* REVISION */
    case 0x08: return s->irqstatus[0];
    case 0x0c: return s->irqstatus[1];
    case 0x10: return s->irqstatus[2];
    case 0x14: return s->irqstatus[3];
    case 0x18: return s->irqenable[0];
    case 0x1c: return s->irqenable[1];
    case 0x20: return s->irqenable[2];
    case 0x24: return s->irqenable[3];
    case 0x28: return 1;                 /* SYSSTATUS: RESETDONE */
    case 0x2c: return s->sysconfig;
    case 0x64: return 0x00000117;        /* CAPS_0: best-effort */
    case 0x6c: return 0;                 /* CAPS_2 */
    case 0x70: return 0;                 /* CAPS_3 */
    case 0x74: return 0;                 /* CAPS_4 */
    case 0x78: return s->gcr;
    default:
        qemu_log_mask(LOG_UNIMP, "%s: bad register " OMAP_FMT_plx "\n",
                      __func__, addr);
        return 0;
    }
}

static void omap3_sdma_write(void *opaque, hwaddr addr,
                             uint64_t value, unsigned size)
{
    Omap3SDMAState *s = opaque;

    if (addr >= SDMA_CHANNEL_BASE) {
        hwaddr rel = addr - SDMA_CHANNEL_BASE;
        int ch = rel / SDMA_CHANNEL_STRIDE;
        hwaddr off = rel % SDMA_CHANNEL_STRIDE;

        if (ch < SDMA_NUM_CHANNELS) {
            omap3_sdma_chan_write(s, ch, off, value);
            return;
        }
        qemu_log_mask(LOG_UNIMP, "%s: bad channel %d\n", __func__, ch);
        return;
    }

    switch (addr) {
    case 0x08: s->irqstatus[0] &= ~value; omap3_sdma_update_irq(s, 0); break;
    case 0x0c: s->irqstatus[1] &= ~value; omap3_sdma_update_irq(s, 1); break;
    case 0x10: s->irqstatus[2] &= ~value; omap3_sdma_update_irq(s, 2); break;
    case 0x14: s->irqstatus[3] &= ~value; omap3_sdma_update_irq(s, 3); break;
    case 0x18: s->irqenable[0] = value; omap3_sdma_update_irq(s, 0); break;
    case 0x1c: s->irqenable[1] = value; omap3_sdma_update_irq(s, 1); break;
    case 0x20: s->irqenable[2] = value; omap3_sdma_update_irq(s, 2); break;
    case 0x24: s->irqenable[3] = value; omap3_sdma_update_irq(s, 3); break;
    case 0x28: /* SYSSTATUS: read-only */ break;
    case 0x2c:
        s->sysconfig = value & 0x3;
        if (value & 2) { /* SOFTRESET */
            device_cold_reset(DEVICE(s));
        }
        break;
    case 0x64: case 0x6c: case 0x70: case 0x74: /* CAPS: read-only */ break;
    case 0x78: s->gcr = value; break;
    default:
        qemu_log_mask(LOG_UNIMP, "%s: bad register " OMAP_FMT_plx "\n",
                      __func__, addr);
        break;
    }
}

static const MemoryRegionOps omap3_sdma_ops = {
    .read = omap3_sdma_read,
    .write = omap3_sdma_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void omap3_sdma_reset(DeviceState *dev)
{
    Omap3SDMAState *s = OMAP3_SDMA(dev);
    int i;

    memset(s->ch, 0, sizeof(s->ch));
    memset(s->irqstatus, 0, sizeof(s->irqstatus));
    memset(s->irqenable, 0, sizeof(s->irqenable));
    /* drq_level is the peripherals' line state, not ours: kept */
    s->sysconfig = 0;
    s->gcr = 0x00010001;
    for (i = 0; i < 4; i++) {
        qemu_set_irq(s->irq[i], 0);
    }
}

static void omap3_sdma_realize(DeviceState *dev, Error **errp)
{
    Omap3SDMAState *s = OMAP3_SDMA(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);
    int i;

    for (i = 0; i < 4; i++) {
        sysbus_init_irq(sbd, &s->irq[i]);
    }
    memory_region_init_io(&s->iomem, OBJECT(s), &omap3_sdma_ops, s,
                          "omap3_sdma", SDMA_REGION_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);

    s->num_drq = 96;
    s->drq_in = g_new0(qemu_irq, s->num_drq);
    qdev_init_gpio_in(dev, omap3_sdma_drq_handler, s->num_drq);
    for (i = 0; i < s->num_drq; i++) {
        s->drq_in[i] = qdev_get_gpio_in(dev, i);
    }
}

static void omap3_sdma_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = omap3_sdma_realize;
    device_class_set_legacy_reset(dc, omap3_sdma_reset);
}

static const TypeInfo omap3_sdma_info = {
    .name = TYPE_OMAP3_SDMA,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(Omap3SDMAState),
    .class_init = omap3_sdma_class_init,
};

static void omap3_sdma_register_types(void)
{
    type_register_static(&omap3_sdma_info);
}

type_init(omap3_sdma_register_types)

qemu_irq omap3_sdma_drq(DeviceState *dma, int sync)
{
    Omap3SDMAState *s = OMAP3_SDMA(dma);

    if (sync < 0 || sync >= s->num_drq) {
        hw_error("%s: sync number %d out of range", __func__, sync);
    }
    return s->drq_in[sync];
}

void omap3_sdma_register_fifo(DeviceState *dma, hwaddr addr,
                              DeviceState *target)
{
    Omap3SDMAState *s = OMAP3_SDMA(dma);

    if (s->num_fifo >= ARRAY_SIZE(s->fifo_map)) {
        hw_error("%s: too many registered FIFOs", __func__);
    }
    s->fifo_map[s->num_fifo].addr = addr;
    s->fifo_map[s->num_fifo].target = target;
    s->num_fifo++;
}

void omap3_sdma_set_level_sync(DeviceState *dma, int sync)
{
    Omap3SDMAState *s = OMAP3_SDMA(dma);

    if (sync <= 0 || sync >= ARRAY_SIZE(s->level_sync)) {
        hw_error("%s: sync number %d out of range", __func__, sync);
    }
    s->level_sync[sync] = true;
}
