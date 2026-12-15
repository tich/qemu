/*
 * TI AM3517/OMAP3530 McBSP ("Multichannel Buffered Serial Port" --
 * the I2S-class audio-codec serial interface), with real playback:
 * the PCM words the guest's driver DMAs into DXR come out of a QEMU
 * audio voice at the rate and word format the guest programmed.
 *
 * Documented by the real TRM (SPRUGR0C chapter 18, table 18-37): all 5
 * instances share one 0xC4-byte register layout at 0x48074000 (McBSP1),
 * 0x49022000 (McBSP2), 0x49024000 (McBSP3), 0x49026000 (McBSP4),
 * 0x48096000 (McBSP5). The guest's driver is QNX io-audio's
 * `deva-ctrl-omap35xx.so`, decompiled from this unit's own filesystem
 * (investigations/qnx-panasonic-emulation/LOG.md, 2026-12-03 "io-audio /
 * McBSP" and LOG (121) for the data path):
 *
 * - `mcbsp_init`: SPCR1/2, RCR1/2, XCR1/2, SRGR1/2, MCR1/2, XCERx/RCERx,
 *   PCR, THRSH1/2 = 15, IRQENABLE = 0, XCCR/RCCR bit 0 (XDISABLE/RDISABLE)
 *   set; `set_mcbsp_clock_rate` programs the sample-rate generator from a
 *   12.288 MHz input (its constant 0xbb8000) and releases XRST/RRST (plus
 *   GRST/FRST when it is the frame master).
 * - `omap35xx_dma_attach`/`_playback_aquire`: one SDMA channel per
 *   direction in packet synchronization (CCR FS+BS) on this instance's
 *   fixed request line, packet = 16 elements (CDFI/CSFI = 0x10), element
 *   = 16 bit if sample_size == 2 else 32 bit, CEN = fragment, CFN =
 *   fragment count, linked to itself (circular ring), end-of-frame IRQ.
 * - `omap35xx_playback_trigger` start: enable the SDMA channel, W1C
 *   IRQSTATUS.XFSX and spin (UNBOUNDED) until a new frame sync sets it,
 *   then clear XCCR.XDISABLE. Stop: disable the SDMA channel, spin (at most
 *   100000 reads) on XBUFFSTAT bit 7, set XDISABLE, pulse XRST 0 -> 1.
 *   Capture is the same with RFSR / RCCR / RRST.
 *
 * What is modelled, per the TRM:
 *
 * - The transmit buffer: 1280 words on McBSP2, 128 on the others
 *   ("buffer-words", set by omap3.c). DXR writes (DMA or CPU) append;
 *   XBUFFSTAT is the genuine number of FREE locations (TRM table 18-126;
 *   reset 0x500 / 0x80 -- so the driver's "bit 7" stop poll means "empty"
 *   only on the 128-word instances; on McBSP2 it can time out after its
 *   100000 reads, exactly as it would on silicon). Overflowing writes are
 *   dropped and set XOVFLSTAT. XRST 1 -> 0 empties the buffer.
 * - The transmit DMA request is a LEVEL: XRST && XDMAEN && free >=
 *   XTHRESHOLD+1 (THRSH2). The SDMA side services it as a level
 *   (omap3_sdma_set_level_sync(), one 16-element packet per service, for
 *   as long as the line is high), so the buffer fills to within one
 *   threshold of full and is topped up each time the serializer drains it.
 * - The serializer: while transmitting (XRST && !XDISABLE) a 1 ms
 *   QEMU_CLOCK_REALTIME tick pops whole frames from the TX buffer at the
 *   programmed frame rate -- a few dozen per tick, as silicon shifts them
 *   out continuously -- into a host-side FIFO (~60 ms); the host audio
 *   voice's callback plays from that FIFO. A frame the TX buffer cannot
 *   supply (DMA stopped/late) is serialized as silence and counted as an
 *   underflow, as on silicon.
 *   Why not pop straight from the voice callback (LOG (121) did): the
 *   backend asks in bursts (coreaudio at 48 kHz: 1115-2048 frames per
 *   callback, ~70 callbacks/s), and each popped frame re-raises the DMA
 *   request, so the SDMA raced through more than a whole io-audio
 *   fragment (1024 frames) in zero guest time. io-audio's software mixer
 *   only writes one fragment ahead of the DMA, so it read unmixed zeros,
 *   and a burst crossing two fragment ends merged their two end-of-frame
 *   IRQs into one (IRQSTATUS is a level): io-audio counts fragments by
 *   IRQ, so its mixer stayed a fragment behind the DMA for the rest of the
 *   stream = silence until the end (McBSP1's `wave -a0:1` dying after
 *   0.8-2.7 s, LOG (123)). With the tick, ~1 ms of frames moves
 *   at once (at most 8 ms when the main loop runs a tick late and it
 *   catches up), so the guest sees one fragment IRQ per 21 ms as on the
 *   unit.
 *   Long-term pacing still comes from the backend: the tick stops filling
 *   while the FIFO is at its target level (so the wav/none backends,
 *   which consume by QEMU's virtual clock, slow the serializer down), and
 *   adds 1/8 while the FIFO is under half of it (backend clock slightly
 *   faster than the host's, or a main-loop stall). The callback plays
 *   silence until the FIFO first reaches the target (prebuffer); a later
 *   request bigger than the FIFO holds (QEMU's audio timer runs on the
 *   guest's virtual clock, which can lag real time) is padded with just
 *   the missing frames and counted as a host underrun. It always supplies
 *   exactly what it is asked for, so this voice never holds the other
 *   voices back (LOG (120)). While the VM is stopped the tick moves nothing. After TX stops
 *   the voice plays out what the FIFO still holds, then goes inactive.
 * - Format: words per frame = XFRLEN1+1 (+ XFRLEN2+1 when XPHASE), each
 *   XWDLEN1/2 bits (8/12/16/20/24/32), restricted to the XCER-enabled
 *   slots when MCR2.XMCM selects multichannel; XCOMPAND mu-law/A-law
 *   8-bit words are expanded. Host voice: S16 for words <= 16 bit, else
 *   S32 (right-justified word shifted to the top); mono or stereo (QEMU's
 *   mixer has no >2-channel conversion: extra slots are dropped, logged).
 * - Rate: frame master (PCR.FSXM with SRGR2.FSGM): SRG input /
 *   ((CLKGDV+1) * (FPER+1)), input = the mcbsp_clks pin when SCLKME=0 and
 *   CLKSM=0 (the board's 12.288 MHz, omap3_mcbsp_set_board()); other SRG
 *   inputs are not modelled. Frame slave (FSXM=0): the rate is set by the
 *   external master and appears in NO McBSP register -- it comes from the
 *   board (McBSP2/3 run at 44.1 kHz off the audio DSP on this unit). For a
 *   slave the SRG registers are still programmed but meaningless: McBSP2's
 *   decode to 48 kHz (12288000 / (4 * 64)), which would play cues 8.8% sharp.
 * - IRQSTATUS is write-1-to-clear; XFSX/XEOF re-assert while transmit
 *   frame syncs run (slave: always, the external master clocks them;
 *   master: GRST && FRST), RFSR/REOF likewise for receive, XRDY while the
 *   free space is at/above threshold, XEMPTYEOF while transmitting empty.
 *   Frame syncs occur every ~20 us, faster than a CPU poll loop can see a
 *   cleared bit, so they read back set. The IRQ line is not driven: the
 *   driver keeps IRQENABLE at 0.
 * - Capture is deliberately NOT real: the receive side delivers silence.
 *   While receiving, a virtual-clock timer "receives" THRSH1+1 words of
 *   zeros per packet period at the decoded RX rate and raises the RX DMA
 *   request (level) until the DMA has read them from DRR; RBUFFSTAT is
 *   the genuine number of such words not yet read (0 whenever the DMA
 *   keeps up). DRR always reads 0.
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "qemu/audio.h"
#include "qapi/error.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/arm/omap.h"
#include "qemu/timer.h"
#include "system/runstate.h"

OBJECT_DECLARE_SIMPLE_TYPE(Omap3McbspState, OMAP3_MCBSP)

#define OMAP3_MCBSP_REGION_SIZE 0x0100  /* TRM: registers run 0x00-0xC3 (0xC4 bytes); rounded up */

/*
 * Tracing, same convention as SGX_DEBUG/DSS_DEBUG elsewhere in this port;
 * every line is tagged with the instance id ("mcbsp1".."mcbsp5"):
 *   bit 0 (1): every register access except the DRR/DXR data words
 *   bit 1 (2): data plane -- the decoded rate/format whenever a format
 *              register write changes it, TX buffer transitions (empty,
 *              full/overflow, underflow start/end), DRQ enable edges, a
 *              once-per-second words-in/frames-out line while transmitting
 * The TX start/stop lines (decoded format; words, frames, underflows,
 * peak, ch0 frequency) are always logged, like ccr-audio's OPEN/CLOSE.
 */
#define MCBSP_DEBUG 0

#define MCBSP_DRR        0x00
#define MCBSP_DXR        0x08
#define MCBSP_SPCR2      0x10
#define MCBSP_SPCR1      0x14
#define MCBSP_RCR2       0x18
#define MCBSP_RCR1       0x1c
#define MCBSP_XCR2       0x20
#define MCBSP_XCR1       0x24
#define MCBSP_SRGR2      0x28
#define MCBSP_SRGR1      0x2c
#define MCBSP_MCR2       0x30
#define MCBSP_PCR        0x48
#define MCBSP_REV        0x7c  /* R  -- IP revision */
#define MCBSP_THRSH2     0x90  /* TX threshold: DMA request while free >= value+1 */
#define MCBSP_THRSH1     0x94  /* RX threshold: DMA request while occupied >= value+1 */
#define MCBSP_IRQSTATUS  0xa0
#define MCBSP_XCCR       0xac
#define MCBSP_RCCR       0xb0
#define MCBSP_XBUFFSTAT  0xb4  /* R  -- TX buffer FREE locations */
#define MCBSP_RBUFFSTAT  0xb8  /* R  -- RX buffer OCCUPIED locations */
#define MCBSP_STATUS     0xc0

#define SPCR_RST         (1u << 0)   /* SPCR2.XRST / SPCR1.RRST (1 = running) */
#define SPCR2_XRDY       (1u << 1)
#define SPCR2_XEMPTY     (1u << 2)   /* active low: 0 = empty */
#define SPCR2_GRST       (1u << 6)
#define SPCR2_FRST       (1u << 7)
#define SPCR1_RRDY       (1u << 1)
#define CCR_DISABLE      (1u << 0)   /* XCCR.XDISABLE / RCCR.RDISABLE */
#define CCR_DMAEN        (1u << 3)   /* XCCR.XDMAEN / RCCR.RDMAEN (reset 1) */
#define PCR_SCLKME       (1u << 7)
#define PCR_FSRM         (1u << 10)
#define PCR_FSXM         (1u << 11)
#define SRGR2_FSGM       (1u << 12)
#define SRGR2_CLKSM      (1u << 13)

#define IRQ_RFSR         (1u << 1)
#define IRQ_REOF         (1u << 2)
#define IRQ_XFSX         (1u << 8)
#define IRQ_XEOF         (1u << 9)
#define IRQ_XRDY         (1u << 10)
#define IRQ_XOVFL        (1u << 12)
#define IRQ_XEMPTYEOF    (1u << 14)
#define IRQ_W1C_MASK     0x00005fbf

/* XCERA..XCERH (16 channels each) */
static const hwaddr mcbsp_xcer[8] = {
    0x40, 0x44, 0x54, 0x58, 0x64, 0x68, 0x74, 0x78,
};

#define MCBSP_MAX_SLOTS  256        /* 2 phases x 128 words */
#define MCBSP_RX_FALLBACK_NS 100000 /* RX packet period when the rate is unknown */

/* serializer clock and host FIFO (file comment) */
#define MCBSP_TICK_NS        (1 * SCALE_MS)   /* serializer tick, real time */
#define MCBSP_TICK_MAX_NS    (8 * SCALE_MS)   /* at most this much audio per tick (late ticks catch up; << a 21 ms fragment) */
#define MCBSP_CREDIT_MAX_NS  (50 * SCALE_MS)  /* catch-up after a stall, at most */
#define MCBSP_FIFO_MS        60               /* host FIFO target level */

typedef struct McbspFmt {
    uint32_t rate;          /* frames per second; 0 = unknown */
    const char *rate_src;
    uint32_t words;         /* words the guest writes per frame */
    uint8_t wl[MCBSP_MAX_SLOTS]; /* bits of each of those words */
    uint32_t compand;       /* XCOMPAND: 2 = mu-law, 3 = A-law (8-bit words) */
    uint32_t container;     /* host sample bits: 16 or 32 */
    uint32_t out_ch;        /* host channels: 1 or 2 */
} McbspFmt;

struct Omap3McbspState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    qemu_irq tx_drq;
    qemu_irq rx_drq;
    uint32_t regs[OMAP3_MCBSP_REGION_SIZE / 4];

    /* SoC ("buffer-words") and board (omap3_mcbsp_set_board()) facts */
    uint32_t buf_words;
    char *audiodev;
    uint32_t clks_hz;
    uint32_t ext_fs_hz;

    /* transmit buffer and serializer */
    uint32_t *txbuf;
    uint32_t tx_head, tx_count;
    bool tx_level;              /* TX DMA request line */
    bool tx_running;            /* XRST && !XDISABLE */
    McbspFmt fmt;               /* format of the current/last TX run */

    /* host side */
    AudioBackend *be;
    SWVoiceOut *voice;
    uint32_t voice_rate, voice_ch, voice_bits;
    bool voice_on;
    bool be_failed;

    /* serializer clock + host FIFO of played frames (host format) */
    QEMUTimer *tx_timer;
    int64_t tx_last_ns;
    uint64_t tx_credit;         /* frames due, in units of 1/1e9 frame */
    uint8_t *hfifo;
    uint32_t hfifo_frame;       /* bytes per host frame in hfifo */
    uint32_t hfifo_cap, hfifo_head, hfifo_count, hfifo_target;  /* frames */
    bool hfifo_prebuf;
    bool host_in_underrun;

    /* per-run statistics */
    uint64_t words_in, frames_out, underflow_frames, underflows;
    uint64_t overflow_words, flushed_words;
    uint64_t host_underruns, host_underrun_frames;
    uint32_t hfifo_min;         /* lowest FIFO level seen while playing */
    uint32_t host_max_req;      /* largest single backend request, frames */
    uint32_t peak;
    uint64_t zc;
    int last_sign;
    bool in_underflow;
    int64_t dbg_last_ns;
    uint64_t dbg_words_in, dbg_frames_out;

    /* receive side (silence) */
    QEMUTimer *rx_timer;
    bool rx_running;
    bool rx_level;
    uint32_t rx_pending;        /* silent words "received", not yet read */
};

#if MCBSP_DEBUG
#define MCBSP_TRACE(s, fmt, ...) \
    fprintf(stderr, "MCBSP_DEBUG: %s: " fmt "\n", \
            DEVICE(s)->id ? DEVICE(s)->id : "?", ##__VA_ARGS__)
#else
#define MCBSP_TRACE(s, fmt, ...) do { } while (0)
#endif
#define MCBSP_TRACE_REG(s, fmt, ...) \
    do { if (MCBSP_DEBUG & 1) { MCBSP_TRACE(s, fmt, ##__VA_ARGS__); } } while (0)
#define MCBSP_TRACE_DATA(s, fmt, ...) \
    do { if (MCBSP_DEBUG & 2) { MCBSP_TRACE(s, fmt, ##__VA_ARGS__); } } while (0)

static const char *mcbsp_id(Omap3McbspState *s)
{
    return DEVICE(s)->id ? DEVICE(s)->id : "mcbsp?";
}

#if MCBSP_DEBUG & 1
/* Table 18-37 names, indexed by offset/4 -- NULL for reserved gaps. */
static const char *omap3_mcbsp_regname(hwaddr aligned)
{
    switch (aligned) {
    case 0x00: return "DRR";
    case 0x08: return "DXR";
    case 0x10: return "SPCR2";
    case 0x14: return "SPCR1";
    case 0x18: return "RCR2";
    case 0x1c: return "RCR1";
    case 0x20: return "XCR2";
    case 0x24: return "XCR1";
    case 0x28: return "SRGR2";
    case 0x2c: return "SRGR1";
    case 0x30: return "MCR2";
    case 0x34: return "MCR1";
    case 0x38: return "RCERA";
    case 0x3c: return "RCERB";
    case 0x40: return "XCERA";
    case 0x44: return "XCERB";
    case 0x48: return "PCR";
    case 0x4c: return "RCERC";
    case 0x50: return "RCERD";
    case 0x54: return "XCERC";
    case 0x58: return "XCERD";
    case 0x5c: return "RCERE";
    case 0x60: return "RCERF";
    case 0x64: return "XCERE";
    case 0x68: return "XCERF";
    case 0x6c: return "RCERG";
    case 0x70: return "RCERH";
    case 0x74: return "XCERG";
    case 0x78: return "XCERH";
    case MCBSP_REV: return "REV";
    case 0x80: return "RINTCLR";
    case 0x84: return "XINTCLR";
    case 0x88: return "ROVFLCLR";
    case 0x8c: return "SYSCONFIG";
    case 0x90: return "THRSH2";
    case 0x94: return "THRSH1";
    case 0xa0: return "IRQSTATUS";
    case 0xa4: return "IRQENABLE";
    case 0xa8: return "WAKEUPEN";
    case MCBSP_XCCR: return "XCCR";
    case MCBSP_RCCR: return "RCCR";
    case MCBSP_XBUFFSTAT: return "XBUFFSTAT";
    case MCBSP_RBUFFSTAT: return "RBUFFSTAT";
    case 0xbc: return "SSELCR";
    case 0xc0: return "STATUS";
    default: return NULL;
    }
}
#endif

/* ---------------------------------------------------------------------
 * Format / rate decode
 * ------------------------------------------------------------------- */

static unsigned mcbsp_wordlen(unsigned code)
{
    static const unsigned bits[8] = { 8, 12, 16, 20, 24, 32, 0, 0 };

    return bits[code & 7];
}

/*
 * Frame rate of one direction. `fs_master` = PCR.FSXM (TX) or PCR.FSRM
 * (RX). See the file comment for why a slave's rate is a board fact.
 */
static uint32_t mcbsp_decode_rate(Omap3McbspState *s, bool fs_master,
                                  const char **src)
{
    uint32_t pcr = s->regs[MCBSP_PCR / 4];
    uint32_t srgr1 = s->regs[MCBSP_SRGR1 / 4];
    uint32_t srgr2 = s->regs[MCBSP_SRGR2 / 4];
    uint64_t in, div;

    if (!fs_master) {
        *src = s->ext_fs_hz ? "frame slave: external frame sync (board)"
                            : "frame slave: external frame sync, rate UNKNOWN";
        return s->ext_fs_hz;
    }
    if (!(srgr2 & SRGR2_FSGM)) {
        *src = "frame master without FSGM (sync per DXR copy): rate UNKNOWN";
        return 0;
    }
    if (!(pcr & PCR_SCLKME) && !(srgr2 & SRGR2_CLKSM)) {
        in = s->clks_hz;
        *src = "frame master: SRG from mcbsp_clks";
    } else {
        *src = "frame master: SRG input not modelled (ICLK/CLKR/CLKX)";
        return 0;
    }
    div = (uint64_t)((srgr1 & 0xff) + 1) * ((srgr2 & 0xfff) + 1);
    return div ? (uint32_t)(in / div) : 0;
}

/* XCR1/XCR2 (or RCR1/RCR2 with mcr2 = 0) -> the word list of one frame. */
static void mcbsp_decode_words(uint32_t cr1, uint32_t cr2, uint32_t mcm,
                               const uint32_t *cer, McbspFmt *f)
{
    unsigned len1 = ((cr1 >> 8) & 0x7f) + 1, wl1 = mcbsp_wordlen(cr1 >> 5);
    unsigned len2 = ((cr2 >> 8) & 0x7f) + 1, wl2 = mcbsp_wordlen(cr2 >> 5);
    unsigned slots = len1 + ((cr2 & (1u << 15)) ? len2 : 0);
    unsigned i;

    f->words = 0;
    for (i = 0; i < slots && i < MCBSP_MAX_SLOTS; i++) {
        if (mcm && cer) {
            /* multichannel: only the enabled channels are transmitted;
             * channel n = bit (n % 16) of XCER[n / 16] (exact for the
             * enhanced 128-channel mode; an approximation of the 2-
             * partition mode's block rotation, which nothing here uses) */
            if (i >= 128 || !(cer[i / 16] & (1u << (i % 16)))) {
                continue;
            }
        }
        f->wl[f->words++] = i < len1 ? wl1 : wl2;
    }
    f->compand = (cr2 >> 3) & 3;
}

static void mcbsp_decode_tx(Omap3McbspState *s, McbspFmt *f)
{
    uint32_t cer[8];
    unsigned i, maxwl = 0;

    for (i = 0; i < 8; i++) {
        cer[i] = s->regs[mcbsp_xcer[i] / 4] & 0xffff;
    }
    memset(f, 0, sizeof(*f));
    mcbsp_decode_words(s->regs[MCBSP_XCR1 / 4], s->regs[MCBSP_XCR2 / 4],
                       s->regs[MCBSP_MCR2 / 4] & 3, cer, f);
    f->rate = mcbsp_decode_rate(s, s->regs[MCBSP_PCR / 4] & PCR_FSXM,
                                &f->rate_src);
    for (i = 0; i < f->words; i++) {
        maxwl = MAX(maxwl, f->wl[i]);
    }
    if (f->compand >= 2 && maxwl == 8) {
        f->container = 16;  /* G.711 expands to 14/13-bit linear */
    } else {
        f->compand = 0;
        f->container = maxwl <= 16 ? 16 : 32;
    }
    f->out_ch = MIN(f->words, 2);
}

static bool mcbsp_fmt_playable(const McbspFmt *f)
{
    unsigned i;

    if (!f->words || f->rate < 1000 || f->rate > 192000) {
        return false;
    }
    for (i = 0; i < f->words; i++) {
        if (!f->wl[i]) {
            return false;
        }
    }
    return true;
}

static void mcbsp_fmt_describe(const McbspFmt *f, char *buf, size_t n)
{
    snprintf(buf, n, "%u Hz (%s), %u word%s/frame of %u%s bit%s -> host %s %s",
             f->rate, f->rate_src, f->words, f->words == 1 ? "" : "s",
             f->words ? f->wl[0] : 0,
             (f->words > 1 && f->wl[f->words - 1] != f->wl[0]) ? "+" : "",
             f->compand == 2 ? " mu-law" : f->compand == 3 ? " A-law" : "",
             f->container == 16 ? "S16" : "S32",
             f->out_ch == 1 ? "mono" : "stereo");
}

/* ---------------------------------------------------------------------
 * Sample conversion
 * ------------------------------------------------------------------- */

static int32_t mcbsp_ulaw(uint8_t u)
{
    int t;

    u = ~u;
    t = (((u & 0x0f) << 3) + 0x84) << ((u & 0x70) >> 4);
    return (u & 0x80) ? (0x84 - t) : (t - 0x84);
}

static int32_t mcbsp_alaw(uint8_t a)
{
    int t, seg;

    a ^= 0x55;
    t = (a & 0x0f) << 4;
    seg = (a & 0x70) >> 4;
    if (seg == 0) {
        t += 8;
    } else if (seg == 1) {
        t += 0x108;
    } else {
        t = (t + 0x108) << (seg - 1);
    }
    return (a & 0x80) ? t : -t;
}

/* One right-justified McBSP word -> a host sample in f->container bits. */
static int32_t mcbsp_sample(const McbspFmt *f, unsigned wl, uint32_t w)
{
    if (f->compand == 2) {
        return mcbsp_ulaw(w);
    }
    if (f->compand == 3) {
        return mcbsp_alaw(w);
    }
    return (int32_t)((uint32_t)sextract32(w, 0, wl) << (f->container - wl));
}

/* ---------------------------------------------------------------------
 * Transmit buffer + DMA request
 * ------------------------------------------------------------------- */

static uint32_t mcbsp_tx_free(Omap3McbspState *s)
{
    return s->buf_words - s->tx_count;
}

static uint32_t mcbsp_tx_threshold(Omap3McbspState *s)
{
    return MIN(s->regs[MCBSP_THRSH2 / 4] & 0x7ff, s->buf_words - 1) + 1;
}

/*
 * The TX DMA request level (TRM 18.5.1.3 / THRSH2): asserted while the
 * transmitter is out of reset, XDMAEN is set and at least XTHRESHOLD+1
 * locations are free. Setting it high makes the SDMA service packets
 * synchronously until our own fifo_write lowers it again.
 */
static void mcbsp_tx_update_drq(Omap3McbspState *s)
{
    bool level = (s->regs[MCBSP_SPCR2 / 4] & SPCR_RST) &&
                 (s->regs[MCBSP_XCCR / 4] & CCR_DMAEN) &&
                 mcbsp_tx_free(s) >= mcbsp_tx_threshold(s);

    if (level != s->tx_level) {
        s->tx_level = level;
        qemu_set_irq(s->tx_drq, level);
    }
}

static void mcbsp_tx_push(Omap3McbspState *s, uint32_t w)
{
    if (s->tx_count >= s->buf_words) {
        s->overflow_words++;
        s->regs[MCBSP_IRQSTATUS / 4] |= IRQ_XOVFL;
        if (s->overflow_words == 1) {
            MCBSP_TRACE_DATA(s, "TX buffer overflow (write dropped)");
        }
        return;
    }
    if (!s->tx_count) {
        MCBSP_TRACE_DATA(s, "TX buffer no longer empty");
    }
    s->txbuf[(s->tx_head + s->tx_count) % s->buf_words] = w;
    s->tx_count++;
    s->words_in++;
    mcbsp_tx_update_drq(s);
}

static void mcbsp_tx_flush(Omap3McbspState *s, const char *why)
{
    if (s->tx_count) {
        MCBSP_TRACE_DATA(s, "TX buffer flushed (%s): %u words dropped",
                         why, s->tx_count);
        s->flushed_words += s->tx_count;
    }
    s->tx_head = s->tx_count = 0;
}

/* ---------------------------------------------------------------------
 * Host voice: the serializer
 * ------------------------------------------------------------------- */

static void mcbsp_voice_active(Omap3McbspState *s, bool on)
{
    if (s->voice && s->voice_on != on) {
        audio_be_set_active_out(s->be, s->voice, on);
        s->voice_on = on;
    }
}

static void mcbsp_note(Omap3McbspState *s, int32_t v)
{
    int16_t x = s->fmt.container == 32 ? (int16_t)(v >> 16) : (int16_t)v;
    uint32_t a = x < 0 ? -(int32_t)x : x;
    int sign = x > 0 ? 1 : (x < 0 ? -1 : 0);

    if (a > s->peak) {
        s->peak = a;
    }
    if (sign && s->last_sign && sign != s->last_sign) {
        s->zc++;
    }
    if (sign) {
        s->last_sign = sign;
    }
}

/*
 * The serializer: pop one McBSP frame from the TX buffer (popping re-raises
 * the DMA request, so the guest's ring refills synchronously) or, if the
 * buffer cannot supply one, a frame of silence (underflow), and append it
 * to the host FIFO in the voice's format.
 */
static void mcbsp_serialize_frame(Omap3McbspState *s)
{
    const McbspFmt *f = &s->fmt;
    unsigned bps = f->container / 8, k;
    uint8_t *p = s->hfifo +
        ((s->hfifo_head + s->hfifo_count) % s->hfifo_cap) * s->hfifo_frame;

    s->hfifo_count++;
    if (s->tx_count < f->words) {
        memset(p, 0, s->hfifo_frame);
        s->underflow_frames++;
        if (!s->in_underflow) {
            s->in_underflow = true;
            s->underflows++;
            MCBSP_TRACE_DATA(s, "TX underflow begins (buffer %u words)",
                             s->tx_count);
        }
        return;
    }
    if (s->in_underflow) {
        s->in_underflow = false;
        MCBSP_TRACE_DATA(s, "TX underflow ends");
    }
    for (k = 0; k < f->words; k++) {
        uint32_t w = s->txbuf[s->tx_head];

        s->tx_head = (s->tx_head + 1) % s->buf_words;
        s->tx_count--;
        if (k < f->out_ch) {
            int32_t v = mcbsp_sample(f, f->wl[k], w);

            if (bps == 2) {
                stw_le_p(p + k * 2, v);
            } else {
                stl_le_p(p + k * 4, v);
            }
            if (k == 0) {
                mcbsp_note(s, v);
            }
        }
    }
    s->frames_out++;
    if (!s->tx_count) {
        MCBSP_TRACE_DATA(s, "TX buffer empty");
    }
    mcbsp_tx_update_drq(s);     /* may refill synchronously */
}

/*
 * The serializer clock (file comment): every MCBSP_TICK_NS of real time,
 * shift out the frames due at the programmed rate -- at most
 * MCBSP_TICK_MAX_NS worth, never past the FIFO's target level.
 */
static void mcbsp_tx_tick(void *opaque)
{
    Omap3McbspState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
    int64_t elapsed = now - s->tx_last_ns;
    uint64_t n, cap, room;

    if (!s->tx_running || !s->hfifo) {
        return;
    }
    timer_mod(s->tx_timer, now + MCBSP_TICK_NS);
    s->tx_last_ns = now;
    if (!runstate_is_running() || elapsed <= 0) {
        return;
    }
    if (s->hfifo_count < s->hfifo_target / 2) {
        elapsed += elapsed / 8;
    }
    s->tx_credit = MIN(s->tx_credit + (uint64_t)elapsed * s->fmt.rate,
                       (uint64_t)MCBSP_CREDIT_MAX_NS * s->fmt.rate);
    n = s->tx_credit / NANOSECONDS_PER_SECOND;
    cap = MAX((uint64_t)MCBSP_TICK_MAX_NS * s->fmt.rate /
              NANOSECONDS_PER_SECOND, 1);
    room = s->hfifo_count < s->hfifo_target
           ? s->hfifo_target - s->hfifo_count : 0;
    if (n > room) {
        n = room;
        s->tx_credit = 0;       /* backend slower than real time: follow it */
    }
    n = MIN(n, cap);
    s->tx_credit -= MIN(s->tx_credit, n * NANOSECONDS_PER_SECOND);
    while (n-- && s->tx_running) {   /* a DMA write can't stop TX, but be safe */
        mcbsp_serialize_frame(s);
    }
#if MCBSP_DEBUG & 2
    if (now - s->dbg_last_ns >= NANOSECONDS_PER_SECOND) {
        MCBSP_TRACE(s, "TX last %.2f s: %" PRIu64 " words in, %" PRIu64
                    " frames out, buffer %u/%u, underflow frames %" PRIu64
                    ", host FIFO %u/%u (min %u), host underruns %" PRIu64,
                    (now - s->dbg_last_ns) / 1e9,
                    s->words_in - s->dbg_words_in,
                    s->frames_out - s->dbg_frames_out,
                    s->tx_count, s->buf_words, s->underflow_frames,
                    s->hfifo_count, s->hfifo_target, s->hfifo_min,
                    s->host_underruns);
        s->dbg_last_ns = now;
        s->dbg_words_in = s->words_in;
        s->dbg_frames_out = s->frames_out;
    }
#endif
}

/*
 * QEMU's audio timer asks for `avail` bytes: play them from the host FIFO.
 * Exactly `avail` is always supplied while active (silence while
 * prebuffering or short), so this voice never holds the mixer back (LOG
 * (120)); it goes inactive once TX has stopped and the FIFO is played out.
 */
static void mcbsp_out_cb(void *opaque, int avail)
{
    Omap3McbspState *s = opaque;
    unsigned hframe = s->hfifo_frame;
    uint8_t buf[4096];

    if (!hframe || (!s->tx_running && !s->hfifo_count)) {
        mcbsp_voice_active(s, false);
        return;
    }
    s->host_max_req = MAX(s->host_max_req, (uint32_t)avail / hframe);
    if (s->hfifo_prebuf &&
        (s->hfifo_count >= s->hfifo_target || !s->tx_running)) {
        s->hfifo_prebuf = false;
        s->hfifo_min = s->hfifo_count;
    }
    while (avail >= (int)hframe) {
        unsigned n = MIN((unsigned)avail, sizeof(buf)) / hframe, k = 0, i;
        size_t done, taken;

        if (!s->hfifo_prebuf) {
            k = MIN(n, s->hfifo_count);
            for (i = 0; i < k; i++) {
                memcpy(buf + i * hframe, s->hfifo +
                       ((s->hfifo_head + i) % s->hfifo_cap) * hframe, hframe);
            }
            if (k < n && s->tx_running) {
                /* host-side underrun: the backend asked for more than the
                 * FIFO holds. Pad just the missing frames (no new prebuffer:
                 * that would turn a short gap into a 60 ms one); the tick's
                 * catch-up refills the FIFO. */
                s->host_underrun_frames += n - k;
                if (!s->host_in_underrun) {
                    s->host_in_underrun = true;
                    s->host_underruns++;
                }
            }
        }
        memset(buf + k * hframe, 0, (n - k) * hframe);
        done = audio_be_write(s->be, s->voice, buf, n * hframe);
        taken = MIN(done / hframe, k);      /* FIFO frames really played */
        s->hfifo_head = (s->hfifo_head + taken) % s->hfifo_cap;
        s->hfifo_count -= taken;
        if (!s->hfifo_prebuf) {
            if (k == n) {
                s->host_in_underrun = false;
            }
            s->hfifo_min = MIN(s->hfifo_min, s->hfifo_count);
        }
        if (done < n * hframe) {
            break;      /* the backend is full; the rest stays queued */
        }
        avail -= n * hframe;
    }
}

static bool mcbsp_open_voice(Omap3McbspState *s)
{
    const McbspFmt *f = &s->fmt;
    struct audsettings as = { 0 };
    Error *err = NULL;

    if (s->be_failed) {
        return false;
    }
    if (!s->be) {
        if (s->audiodev) {
            s->be = audio_be_by_name(s->audiodev, &err);
        } else {
            audio_be_check(&s->be, &err);
        }
        if (!s->be) {
            error_report_err(err);
            s->be_failed = true;
            return false;
        }
    }
    if (s->voice && s->voice_rate == f->rate && s->voice_ch == f->out_ch &&
        s->voice_bits == f->container) {
        return true;
    }
    as.freq = f->rate;
    as.nchannels = f->out_ch;
    as.fmt = f->container == 16 ? AUDIO_FORMAT_S16 : AUDIO_FORMAT_S32;
    as.big_endian = false;
    s->voice = audio_be_open_out(s->be, s->voice, mcbsp_id(s), s,
                                 mcbsp_out_cb, &as);
    s->voice_on = false;
    if (!s->voice) {
        qemu_log("%s: audio_be_open_out(%u Hz, %u ch, S%u) failed\n",
                 mcbsp_id(s), f->rate, f->out_ch, f->container);
        return false;
    }
    audio_be_set_volume_out_lr(s->be, s->voice, false, 255, 255);
    s->voice_rate = f->rate;
    s->voice_ch = f->out_ch;
    s->voice_bits = f->container;
    /* a new host format: what the FIFO still holds is of the old one */
    s->hfifo_frame = f->container / 8 * f->out_ch;
    s->hfifo_target = MAX((uint64_t)f->rate * MCBSP_FIFO_MS / 1000, 64);
    s->hfifo_cap = s->hfifo_target + (uint32_t)((uint64_t)f->rate *
                   MCBSP_TICK_MAX_NS / NANOSECONDS_PER_SECOND) + 1;
    s->hfifo = g_realloc(s->hfifo, (size_t)s->hfifo_cap * s->hfifo_frame);
    s->hfifo_head = s->hfifo_count = 0;
    return true;
}

static void mcbsp_tx_start(Omap3McbspState *s)
{
    char desc[192];

    s->tx_running = true;
    mcbsp_decode_tx(s, &s->fmt);
    mcbsp_fmt_describe(&s->fmt, desc, sizeof(desc));
    s->words_in = s->frames_out = s->underflow_frames = s->underflows = 0;
    s->overflow_words = s->flushed_words = 0;
    s->peak = 0;
    s->zc = 0;
    s->last_sign = 0;
    s->in_underflow = false;
    s->host_underruns = s->host_underrun_frames = 0;
    s->host_in_underrun = false;
    s->hfifo_min = 0;
    s->host_max_req = 0;
    s->dbg_last_ns = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
    s->dbg_words_in = s->dbg_frames_out = 0;
    if (!mcbsp_fmt_playable(&s->fmt)) {
        qemu_log("%s: TX start: %s -- NOT playable, nothing will drain the "
                 "TX buffer\n", mcbsp_id(s), desc);
        return;
    }
    if (s->fmt.words > 2) {
        qemu_log("%s: TX: %u words per frame, only the first 2 are played\n",
                 mcbsp_id(s), s->fmt.words);
    }
    if (!mcbsp_open_voice(s)) {
        return;
    }
    qemu_log("%s: TX start: %s, buffer %u words (%u queued), host FIFO "
             "%u frames\n", mcbsp_id(s), desc, s->buf_words, s->tx_count,
             s->hfifo_target);
    s->hfifo_prebuf = true;
    s->tx_credit = 0;
    s->tx_last_ns = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
    timer_mod(s->tx_timer, s->tx_last_ns + MCBSP_TICK_NS);
    mcbsp_voice_active(s, true);
}

static void mcbsp_tx_stop(Omap3McbspState *s)
{
    double secs = s->fmt.rate ? (double)s->frames_out / s->fmt.rate : 0;

    s->tx_running = false;
    timer_del(s->tx_timer);
    /* the voice plays out what the FIFO holds, then goes inactive */
    if (!s->hfifo_count) {
        mcbsp_voice_active(s, false);
    }
    qemu_log("%s: TX stop: guest wrote %" PRIu64 " words, played %" PRIu64
             " frames (%.2f s at %u Hz), underflow %" PRIu64 " frames in %"
             PRIu64 " gap(s), overflow %" PRIu64 " words, buffer left %u words, "
             "peak %u, ch0 ~%.1f Hz; host FIFO: underruns %" PRIu64 " (%" PRIu64
             " frames), lowest level %u/%u frames, largest request %u frames\n",
             mcbsp_id(s), s->words_in,
             s->frames_out, secs, s->fmt.rate, s->underflow_frames,
             s->underflows, s->overflow_words, s->tx_count, s->peak,
             secs > 0 ? s->zc / 2.0 / secs : 0.0, s->host_underruns,
             s->host_underrun_frames, s->hfifo_min, s->hfifo_target,
             s->host_max_req);
}

/* XRST/XDISABLE/XDMAEN/threshold changed: start/stop + DMA request. */
static void mcbsp_tx_update(Omap3McbspState *s)
{
    bool running = (s->regs[MCBSP_SPCR2 / 4] & SPCR_RST) &&
                   !(s->regs[MCBSP_XCCR / 4] & CCR_DISABLE);

    if (running && !s->tx_running) {
        mcbsp_tx_start(s);
    } else if (!running && s->tx_running) {
        mcbsp_tx_stop(s);
    }
    mcbsp_tx_update_drq(s);
}

/* ---------------------------------------------------------------------
 * Receive side: silence (see file comment)
 * ------------------------------------------------------------------- */

static void mcbsp_rx_update_drq(Omap3McbspState *s)
{
    bool level = (s->regs[MCBSP_RCCR / 4] & CCR_DMAEN) && s->rx_pending;

    if (level != s->rx_level) {
        s->rx_level = level;
        qemu_set_irq(s->rx_drq, level);
    }
}

static int64_t mcbsp_rx_period_ns(Omap3McbspState *s)
{
    McbspFmt f;
    const char *src;
    uint64_t wps;

    mcbsp_decode_words(s->regs[MCBSP_RCR1 / 4], s->regs[MCBSP_RCR2 / 4],
                       0, NULL, &f);
    f.rate = mcbsp_decode_rate(s, s->regs[MCBSP_PCR / 4] & PCR_FSRM, &src);
    wps = (uint64_t)f.rate * f.words;
    if (!wps) {
        return MCBSP_RX_FALLBACK_NS;
    }
    return (int64_t)((MIN(s->regs[MCBSP_THRSH1 / 4] & 0x7ff,
                          s->buf_words - 1) + 1) * NANOSECONDS_PER_SECOND / wps);
}

static void mcbsp_rx_timer_cb(void *opaque)
{
    Omap3McbspState *s = opaque;
    uint32_t burst = MIN(s->regs[MCBSP_THRSH1 / 4] & 0x7ff, s->buf_words - 1) + 1;

    if (!s->rx_running) {
        return;
    }
    /* one threshold's worth of silent words arrived; a buffer the DMA
     * doesn't drain just stays full (overflow, as on silicon) */
    s->rx_pending = MIN(s->rx_pending + burst, s->buf_words);
    mcbsp_rx_update_drq(s);
    timer_mod(s->rx_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              mcbsp_rx_period_ns(s));
}

static void mcbsp_rx_update(Omap3McbspState *s)
{
    bool running = (s->regs[MCBSP_SPCR1 / 4] & SPCR_RST) &&
                   !(s->regs[MCBSP_RCCR / 4] & CCR_DISABLE);

    if (running && !s->rx_running) {
        s->rx_running = true;
        MCBSP_TRACE_DATA(s, "RX start (silence), packet period %" PRId64 " ns",
                         mcbsp_rx_period_ns(s));
        timer_mod(s->rx_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    } else if (!running && s->rx_running) {
        s->rx_running = false;
        MCBSP_TRACE_DATA(s, "RX stop");
        timer_del(s->rx_timer);
    }
    if (!(s->regs[MCBSP_SPCR1 / 4] & SPCR_RST)) {
        s->rx_pending = 0;
    }
    mcbsp_rx_update_drq(s);
}

static uint32_t mcbsp_drr_read(Omap3McbspState *s)
{
    if (s->rx_pending) {
        s->rx_pending--;
        mcbsp_rx_update_drq(s);
    }
    return 0;   /* capture is silence */
}

/* ---------------------------------------------------------------------
 * SDMA direct accessors (registered with omap3_sdma_register_fifo())
 * ------------------------------------------------------------------- */

uint32_t omap3_mcbsp_fifo_read(DeviceState *dev, hwaddr addr)
{
    return mcbsp_drr_read(OMAP3_MCBSP(dev));
}

void omap3_mcbsp_fifo_write(DeviceState *dev, hwaddr addr, uint32_t value)
{
    mcbsp_tx_push(OMAP3_MCBSP(dev), value);
}

void omap3_mcbsp_set_board(DeviceState *dev, const char *audiodev,
                           uint32_t clks_hz, uint32_t ext_fs_hz)
{
    Omap3McbspState *s = OMAP3_MCBSP(dev);

    g_free(s->audiodev);
    s->audiodev = g_strdup(audiodev);
    s->clks_hz = clks_hz;
    s->ext_fs_hz = ext_fs_hz;
}

/* ---------------------------------------------------------------------
 * MMIO
 * ------------------------------------------------------------------- */

static bool mcbsp_tx_fs_running(Omap3McbspState *s)
{
    uint32_t spcr2 = s->regs[MCBSP_SPCR2 / 4];

    if (!(s->regs[MCBSP_PCR / 4] & PCR_FSXM)) {
        return true;    /* slave: the external master clocks frame syncs */
    }
    return (spcr2 & SPCR2_GRST) && (spcr2 & SPCR2_FRST);
}

static bool mcbsp_rx_fs_running(Omap3McbspState *s)
{
    uint32_t spcr2 = s->regs[MCBSP_SPCR2 / 4];

    if (!(s->regs[MCBSP_PCR / 4] & PCR_FSRM)) {
        return true;
    }
    return (spcr2 & SPCR2_GRST) && (spcr2 & SPCR2_FRST);
}

static uint64_t omap3_mcbsp_read(void *opaque, hwaddr addr, unsigned size)
{
    Omap3McbspState *s = opaque;
    hwaddr aligned = addr & ~3;
    uint32_t v;

    switch (aligned) {
    case MCBSP_DRR:
        v = mcbsp_drr_read(s);
        break;
    case MCBSP_SPCR2:
        v = s->regs[aligned / 4] & ~(SPCR2_XRDY | SPCR2_XEMPTY);
        if ((v & SPCR_RST) && mcbsp_tx_free(s)) {
            v |= SPCR2_XRDY;
        }
        if (s->tx_count) {
            v |= SPCR2_XEMPTY;          /* active low */
        }
        break;
    case MCBSP_SPCR1:
        v = s->regs[aligned / 4] & ~SPCR1_RRDY;
        if (s->rx_pending) {
            v |= SPCR1_RRDY;
        }
        break;
    case MCBSP_IRQSTATUS:
        v = s->regs[aligned / 4];
        if (mcbsp_tx_fs_running(s) && (s->regs[MCBSP_SPCR2 / 4] & SPCR_RST)) {
            v |= IRQ_XFSX | IRQ_XEOF;
        }
        if (mcbsp_rx_fs_running(s) && (s->regs[MCBSP_SPCR1 / 4] & SPCR_RST)) {
            v |= IRQ_RFSR | IRQ_REOF;
        }
        if ((s->regs[MCBSP_SPCR2 / 4] & SPCR_RST) &&
            mcbsp_tx_free(s) >= mcbsp_tx_threshold(s)) {
            v |= IRQ_XRDY;
        }
        if (s->tx_running && !s->tx_count) {
            v |= IRQ_XEMPTYEOF;
        }
        break;
    case MCBSP_XBUFFSTAT:
        v = mcbsp_tx_free(s) & 0x7ff;
        break;
    case MCBSP_RBUFFSTAT:
        v = s->rx_pending & 0x7ff;
        break;
    default:
        v = s->regs[aligned / 4];
        break;
    }

#if MCBSP_DEBUG & 1
    if (aligned != MCBSP_DRR) {
        const char *name = omap3_mcbsp_regname(aligned);

        MCBSP_TRACE(s, "READ  off=0x%02x (%s) size=%u -> val=0x%08x",
                    (unsigned) aligned, name ? name : "?", size, (unsigned) v);
    }
#endif

    if (size != 4) {
        v >>= (addr & 3) << 3;
    }
    return v;
}

static bool mcbsp_is_fmt_reg(hwaddr a)
{
    unsigned i;

    if (a == MCBSP_XCR1 || a == MCBSP_XCR2 || a == MCBSP_SRGR1 ||
        a == MCBSP_SRGR2 || a == MCBSP_PCR || a == MCBSP_MCR2) {
        return true;
    }
    for (i = 0; i < 8; i++) {
        if (a == mcbsp_xcer[i]) {
            return true;
        }
    }
    return false;
}

static void omap3_mcbsp_write(void *opaque, hwaddr addr, uint64_t value,
                              unsigned size)
{
    Omap3McbspState *s = opaque;
    hwaddr aligned = addr & ~3;
    uint32_t v = value;
    uint32_t old = s->regs[aligned / 4];

    if (aligned == MCBSP_DXR) {
        /* one DXR access = one word, whatever its width (TRM 18.6.1) */
        mcbsp_tx_push(s, size == 4 ? v : v & ((1u << (size * 8)) - 1));
        return;
    }
    if (size != 4) {
        int shift = (addr & 3) << 3;
        uint32_t mask = (size == 1 ? 0xff : 0xffff) << shift;

        v = (old & ~mask) | ((v << shift) & mask);
    }

#if MCBSP_DEBUG & 1
    {
        const char *name = omap3_mcbsp_regname(aligned);

        MCBSP_TRACE(s, "WRITE off=0x%02x (%s) size=%u <- val=0x%08x",
                    (unsigned) aligned, name ? name : "?", size, (unsigned) v);
    }
#endif

    switch (aligned) {
    case MCBSP_DRR:
    case MCBSP_REV:
    case MCBSP_XBUFFSTAT:
    case MCBSP_RBUFFSTAT:
    case MCBSP_STATUS:
        return;                         /* read-only */
    case MCBSP_IRQSTATUS:
        s->regs[aligned / 4] = old & ~(v & IRQ_W1C_MASK);
        return;
    case MCBSP_SPCR2:
        s->regs[aligned / 4] = v & ~(SPCR2_XRDY | SPCR2_XEMPTY);
        if ((old & SPCR_RST) && !(v & SPCR_RST)) {
            mcbsp_tx_flush(s, "XRST");
        }
        mcbsp_tx_update(s);
        mcbsp_rx_update(s);
        return;
    case MCBSP_SPCR1:
        s->regs[aligned / 4] = v & ~SPCR1_RRDY;
        mcbsp_rx_update(s);
        return;
    default:
        break;
    }

    s->regs[aligned / 4] = v;

    switch (aligned) {
    case MCBSP_XCCR:
        if ((old ^ v) & CCR_DISABLE) {
            MCBSP_TRACE_DATA(s, "TX %s", (v & CCR_DISABLE) ? "disabled"
                             : "enabled (XDISABLE cleared)");
        }
        /* fall through */
    case MCBSP_THRSH2:
        mcbsp_tx_update(s);
        break;
    case MCBSP_RCCR:
    case MCBSP_THRSH1:
        mcbsp_rx_update(s);
        break;
    default:
        break;
    }
#if MCBSP_DEBUG & 2
    if (mcbsp_is_fmt_reg(aligned) && old != v) {
        McbspFmt f;
        char desc[192];

        mcbsp_decode_tx(s, &f);
        mcbsp_fmt_describe(&f, desc, sizeof(desc));
        MCBSP_TRACE(s, "TX format now: %s", desc);
    }
#else
    (void)mcbsp_is_fmt_reg;
#endif
}

static const MemoryRegionOps omap3_mcbsp_ops = {
    .read = omap3_mcbsp_read,
    .write = omap3_mcbsp_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
    .valid = {
        /* TRM 18.6.1 caution: DRR/DXR allow 8/16/32-bit; every other
         * register is 32-bit-only. Not distinguished here -- nothing
         * decompiled so far does a sub-word access to a non-DRR/DXR
         * register, so this stays permissive rather than guessing
         * which narrower accesses should be rejected. */
        .min_access_size = 1,
        .max_access_size = 4,
    },
};

static void omap3_mcbsp_reset(DeviceState *dev)
{
    Omap3McbspState *s = OMAP3_MCBSP(dev);

    if (s->tx_running) {
        mcbsp_tx_stop(s);
    }
    memset(s->regs, 0, sizeof(s->regs));
    /* REV_REG: real silicon reports a fixed IP revision; not read by
     * mcbsp_init (confirmed via decompile). */
    s->regs[MCBSP_REV / 4] = 0x00000040;
    /* TRM reset values the driver's read-modify-writes keep: XCCR
     * DXENDLY=1 + XDMAEN=1, RCCR RFULL_CYCLE=1 + RDMAEN=1, SRGR2 CLKSM=1 */
    s->regs[MCBSP_XCCR / 4] = 0x00001008;
    s->regs[MCBSP_RCCR / 4] = 0x00000808;
    s->regs[MCBSP_SRGR2 / 4] = SRGR2_CLKSM;

    s->tx_head = s->tx_count = 0;
    s->tx_running = false;
    timer_del(s->tx_timer);
    s->hfifo_head = s->hfifo_count = 0;
    mcbsp_voice_active(s, false);
    s->tx_level = false;
    qemu_set_irq(s->tx_drq, 0);
    s->rx_running = false;
    s->rx_pending = 0;
    s->rx_level = false;
    qemu_set_irq(s->rx_drq, 0);
    timer_del(s->rx_timer);
}

static void omap3_mcbsp_realize(DeviceState *dev, Error **errp)
{
    Omap3McbspState *s = OMAP3_MCBSP(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    if (s->buf_words < 2 || s->buf_words > 2048) {
        error_setg(errp, "omap3-mcbsp: buffer-words %u out of range",
                   s->buf_words);
        return;
    }
    s->txbuf = g_new0(uint32_t, s->buf_words);
    sysbus_init_irq(sbd, &s->irq);
    sysbus_init_irq(sbd, &s->tx_drq);
    sysbus_init_irq(sbd, &s->rx_drq);
    s->rx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, mcbsp_rx_timer_cb, s);
    s->tx_timer = timer_new_ns(QEMU_CLOCK_REALTIME, mcbsp_tx_tick, s);
    memory_region_init_io(&s->iomem, OBJECT(dev), &omap3_mcbsp_ops, s,
                          "omap3-mcbsp", OMAP3_MCBSP_REGION_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);
}

static const Property omap3_mcbsp_properties[] = {
    /* TRM: McBSP2 has a 1280-word (5 KB) buffer per direction, the others
     * 128 words (XBUFFSTAT reset 0x500 / 0x080) */
    DEFINE_PROP_UINT32("buffer-words", Omap3McbspState, buf_words, 128),
};

static void omap3_mcbsp_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = omap3_mcbsp_realize;
    device_class_set_legacy_reset(dc, omap3_mcbsp_reset);
    device_class_set_props(dc, omap3_mcbsp_properties);
    dc->user_creatable = false;
}

static const TypeInfo omap3_mcbsp_info = {
    .name          = TYPE_OMAP3_MCBSP,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(Omap3McbspState),
    .class_init    = omap3_mcbsp_class_init,
};

static void omap3_mcbsp_register_types(void)
{
    type_register_static(&omap3_mcbsp_info);
}

type_init(omap3_mcbsp_register_types)
