/*
 * Behavioral stand-in for the real V850 "CNR" microcontroller, on the
 * other end of SS_SCM_IPC's SPI link.
 *
 * Transport/GPIO confirmed by decompiling the real SS_SCM_IPC binary
 * (QNX/GM_Volt_22222221, elf_0x20777000) -- see
 * investigations/qnx-panasonic-emulation/LOG.md's entries on this
 * (2026-12-06):
 *
 *   - Transport is **SPI, not DMA** despite the real binary's own
 *     function/string names (`ScmHd_DMARcvCheck_BootConf`,
 *     `ScmHd_DmaWaitTO`) -- `ScmHd_Comm_Port_init` opens `/dev/spi2`,
 *     confirmed via `startup_ccr.sh` as `spi-master -u2 -domap3530
 *     base=0x4809A000,...,channel=2,...` i.e. physical **McSPI2**
 *     (`sdma=1` there just means the io-spi driver uses SDMA
 *     internally to move bytes through the FIFO -- that's the actual
 *     source of the "DMA" naming, not a separate channel this device
 *     manages itself). Each boot-config exchange is one 140-byte
 *     full-duplex SPI transfer. `num_cs=1` on that instance, so this
 *     is McSPI2 **channel 0**.
 *   - Separately, a GPIO-based ready/request handshake rides
 *     alongside the SPI bytes: GPIO6 (0x49058000 -- the same bank as
 *     chardev-p17fake's GPIO183 "CAN wakeup" line) **bit 22 = SRDY**
 *     and **bit 21 = SREQ** (flat lines 182 and 181), both AM3517-side
 *     *inputs* -- i.e. driven by the V850 side, not the AM3517.
 *
 * Frame format and link-layer state machine below are from the user's
 * own reverse-engineering of the real V850 firmware's receive code
 * (2026-12-06), independently reviewed and corrected against the same
 * decompile on 2026-12-06 -- see LOG.md for the full writeup this is
 * transcribed from. Summary (all fields little-endian except the
 * header checksum, which is stored big-endian -- the payload checksum
 * is *summed* as big-endian words but stored/compared as a native
 * little-endian value, confirmed by the review):
 *
 *   offset  size  field
 *   0-1     2     sequence number (15 bits -- bit 15 is a separate
 *                 "force accept" flag, not part of the rolling count)
 *   2-3     2     ack: last sequence number received from the peer.
 *                 Bit 15 set here invalidates the whole frame (checked
 *                 before the header checksum, not a separate
 *                 "rejecting your last frame" signal to act on).
 *   4-5     2     payload length, 1-128 -- checked (and invalidates
 *                 the frame if out of range) for types 1, 2, 0xcc;
 *                 type 0 is the empty/idle frame and ignores this
 *   6-7     2     payload checksum, LE: plain sum of big-endian 16-bit
 *                 words over all 128 payload bytes (regardless of the
 *                 length field), but stored/compared as a native
 *                 little-endian ushort -- unlike every other checksum
 *                 here, this one is *not* big-endian itself
 *   8       1     message type: 0 (idle/ack-only), 1 (data), 2
 *                 (control command), 0xcc (also passes validation,
 *                 handler unknown) -- any other value invalidates the
 *                 frame before the checksum is even checked
 *   9       1     always 0
 *   10-11   2     header checksum, BE: one's complement of the sum of
 *                 big-endian 16-bit words over bytes 0-9. A receiver
 *                 re-sums bytes 0-11 (checksum word included) and
 *                 requires the total to be exactly 0xffff.
 *   12-139  128   payload
 *
 * Link state machine (mirrors the real V850 exactly -- this device
 * replaces it, so it has to run the peer's half of the same
 * protocol). Sequence/ack fields are compared as raw 16-bit words in
 * states 0 and 1 (not masked to 15 bits -- confirmed by the review;
 * masking only matters for state 2's duplicate/forced-accept logic
 * below):
 *   0 (down): send seq=1/ack=0/type=0 (empty) on repeat. On receiving
 *             seq==1 from the peer, move to state 1 and start acking 1.
 *   1 (handshake): keep sending seq=1, now with ack=1. Once a received
 *             frame's ack==1 (the peer has seen our seq=1), move to
 *             state 2. Our own outgoing sequence number *stays* at 1
 *             through this transition -- it only ever advances when a
 *             real message is built (never, currently: no message
 *             layer exists), not on every idle re-arm.
 *   2 (up): normal operation. A repeat of the last-accepted sequence
 *             number is dropped as a duplicate. A new frame is
 *             accepted when its (15-bit) sequence is exactly the next
 *             one, or when its bit 15 is set; its payload checksum is
 *             then checked before anything is done with it. A frame
 *             with seq==1 and ack==0 means the peer restarted -- drop
 *             back to state 0 (and our own next ack is 0 again, since
 *             that's driven directly by last_rx_seq).
 *
 * After *every* completed exchange, in *every* state, the next frame
 * is re-armed and prepared, even when nothing about it changed from
 * the last one (confirmed by the review: the real V850's
 * FUN_00072870 unconditionally falls through to FUN_00072818() --
 * re-arm plus pin toggle -- whenever it isn't building a fresh
 * message). In states 0 and 1 specifically this re-arm toggles *both*
 * handshake pins every single time, not just on a state change --
 * a peer that's waiting for a fresh edge after each of its own
 * exchanges would never see one from a model that only toggled on
 * state transitions.
 *
 * Handshake pins (the user's own firmware RE, naming them by the
 * V850's own port/pin names "P9.13"/"P9.14" -- nothing to do with any
 * AM3517/BeagleBoard expansion header): P9.14 toggles every time a
 * frame is armed (prepared to send) -- mapped here to **SRDY**, since
 * that matches "armed every exchange" much better than a one-off
 * signal. P9.13 only toggles at start-up and after a run of timeouts
 * -- mapped here to **SREQ**, asserted once at reset, *and* re-armed
 * alongside SRDY on every exchange while link_state is DOWN or
 * HANDSHAKE (the review's point 1) -- in state UP, P9.14/SREQ's real
 * gating ("fires at most once per P9.13/SRDY toggle") is still an open
 * question and isn't modeled; it doesn't affect boot. Both mappings
 * are the user's own best guess, not confirmed.
 *
 * Wire type 2 ("control") carries its own bulk-transfer sub-protocol,
 * moving arbitrary blobs in 120-byte chunks over multiple 140-byte
 * exchanges -- from the user's own static analysis of the real V850
 * firmware's receive dispatcher (2026-12-06), *not* observed on a
 * real peer or real traffic. All offsets below are within the
 * 128-byte payload (frame[12..]); fields are little-endian unless
 * noted. Payload byte 0 is the sub-command:
 *
 *   01 request        [1] transfer id; [2-3] chunk count; [4-7] a
 *                      4-byte handle (opaque to us); [8-11] total
 *                      length, *big-endian*
 *   81 request reply  [1] status (0 = accept); [2] transfer id
 *                      echoed; [3] = 0
 *   02 data chunk      [1] last-chunk flag (0xff on the final chunk);
 *                      [2-3] total chunk count (redundant with 01's);
 *                      [4-5] chunk number, from 1; [6-7] data length
 *                      (<=120); [8-127] data
 *   83 chunk ack/nak   [1] status; [2-3] chunk number
 *   0f abort/end       [1] transfer id
 *
 * The transfer id is the previous id plus one, starting at 0. Either
 * side can originate a transfer with 01; this device only ever plays
 * the *receiving* half (a peer-initiated send into us) -- there's no
 * real "app" above us that could supply a source address/length to
 * originate a send of its own, matching this file's existing
 * behavior of never originating non-idle frames except now for these
 * replies. Receiving: 01 is accepted unconditionally (81, status 0);
 * each 02 is accepted silently (no ack) if its chunk number is
 * exactly the last-accepted one plus one, or NAK'd (83, status 0xff,
 * expected chunk number) otherwise; the final chunk (last-chunk flag
 * set) completes the transfer (83, status 1). A payload is never
 * actually stored anywhere -- nothing here would consume it -- only
 * the chunk-sequencing bookkeeping needed to answer correctly. 0f
 * with a matching transfer id acks with 83 status 3; a mismatched one
 * is ignored, per the analysis. Replies this device never originates
 * a bulk send to need (81/83 arriving unprompted) are logged and
 * otherwise ignored, since we never send our own 01.
 *
 * Wire type 1 ("data") is a *different*, simpler framing than type
 * 2's bulk sub-protocol above -- a single-frame routed message, not a
 * multi-chunk transfer. From the user's own decompile of the real
 * V850's receive dispatcher plus its routing table dumped from the
 * firmware image (2026-12-06), again *not* checked against a real
 * peer. Payload (offsets within frame[12..]):
 *
 *   [0] src key   [1] dst key   [2] message id   [3] data length
 *   [4..] data
 *
 * The V850 looks the *dst* key up in a fixed table to get a module id
 * and a "kind":
 *   kind 0 (ignore)        message dropped, nothing happens.
 *   kind 1 (typed)         src key must *also* be in the table (any
 *                          entry, regardless of its own kind); the
 *                          message id is then looked up in that
 *                          destination module's own id table to get
 *                          an internal message code, and the first
 *                          P[3] data bytes would be posted with that
 *                          code. An unmapped src key or message id
 *                          silently drops the message (no reply --
 *                          see below).
 *   kind 2 (pass-through)  the *whole* frame payload would be posted
 *                          unchanged as internal message 0x2410, with
 *                          length taken from the *frame header*
 *                          (bytes 4-5), not from P[3] -- the source
 *                          key isn't checked at all for this kind.
 * This device only logs what *would* happen (dst key/module/kind,
 * and for kind 1 the resolved internal message code) -- it never
 * actually posts anything anywhere, since the modules themselves
 * (what consumes message 0x2410 or an 0x07xx/0x08xx/0x24xx code) are
 * completely unmodeled and their behavior is unknown. This matches
 * the real V850 exactly in one respect that matters here: *no
 * link-level reply is ever sent for a type-1 message* -- whatever
 * response exists lives entirely inside the destination module, not
 * at the link layer, so this device, like the real one, never answers
 * one on the wire.
 *
 * Still genuinely unknown and NOT modeled: everything inside the
 * destination modules (what 0x2410/0x07xx/0x08xx/0x24xx actually
 * cause module 0x02/0x05/.../0x25/etc. to do), status codes other
 * than type 2's 0/1/3/0xff, what data type 2 transfers actually
 * carry, and timeout lengths (the real firmware's three timeout
 * handlers aren't modeled for either wire type -- a stalled exchange
 * here just sits forever rather than timing out).
 *
 * Modeled modules (where this device actually *replies* to a type-1
 * message, rather than only logging what the real V850 would do) are
 * one self-contained file each, registered in v850fake_modules[]
 * below and described by a V850FakeModule (v850fake_priv.h):
 *   - v850fake_mod_cal.c  module 0x11 / key 0xa0 -- CAL file download
 *                         (SS_V850_Proxy)
 *   - v850fake_mod_pm.c   module 0x25 / key 0x05 -- PowerManager wakeup
 *   - v850fake_mod_hmi.c  module 0x09 / key 0x51 -- display/HMI status pushes
 *                         handshake (SS_PowerManager)
 * Adding a module = one new file + one line in meson.build + one entry
 * in v850fake_modules[]; nothing in the link layer or the dispatcher
 * changes.
 */

#include "qemu/osdep.h"
#include "v850fake.h"
#include "v850fake_priv.h"
#include "v850fake_vocab.h"
#include "hw/core/qdev.h"
#include "hw/core/irq.h"
#include "hw/core/sysbus.h"
#include "qemu/module.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qapi/error.h"

OBJECT_DECLARE_SIMPLE_TYPE(V850FakeState, V850FAKE)

#define V850FAKE_FRAME_LEN 140

/* Queued outgoing messages -- must be >= the largest number of CAL
 * chunk replies a single GROUP request can trigger in one burst
 * (currently 14, tuner's chunk count; see v850fake_mod_cal.c's
 * "pushes the whole outstanding window" GROUP handler, added
 * 2026-12-07 once a real boot test showed the real SS_V850_Proxy
 * expects exactly that -- multiple chunk replies per request, not
 * one request per chunk -- and silently dropped the rest when this
 * was still 8). Matches V850FAKE_CAL_ACK_WINDOW_SIZE. */
#define V850FAKE_TXQ_LEN 16

/* One queued outgoing frame: wire type (1 or 2) plus its payload. */
struct V850FakeTxEntry {
    uint8_t type;
    uint8_t len;          /* payload length, 1..128 */
    uint8_t payload[128];
};

/*
 * How often to re-toggle SRDY *and* SREQ while nothing has serviced
 * them yet. Device reset runs at QEMU machine-init time -- long
 * before the guest has even started booting, let alone configured
 * GPIO6 bit21/22's edge detection -- so a single toggle there is a
 * dead signal transition nothing was ever watching for (the guest's
 * own RISINGDETECT/FALLINGDETECT config only starts catching
 * *future* edges once SS_SCM_IPC's init code runs, minutes into
 * boot). Re-toggling on a timer guarantees an edge eventually lands
 * after that happens, without needing to know exactly when. This also
 * roughly matches the real link's own documented behavior of
 * re-signalling when nothing has picked up its armed frame yet (see
 * the "Timeouts"/resending note in this file's header comment) --
 * just on a fixed period instead of the real, unknown tick length.
 *
 * Both lines get pulsed together, not just SRDY: the P9.13/P9.14 ->
 * SREQ/SRDY mapping in this file's header comment is the user's own
 * best guess from the real firmware, explicitly not confirmed, and
 * could be backwards. Toggling both removes the guess from the
 * critical path -- whichever one the real interrupt handler is
 * actually keyed off gets a fresh edge regardless of which name we
 * gave it.
 */
#define V850FAKE_SRDY_RETRY_NS (50 * 1000 * 1000) /* 50ms of virtual time */

enum {
    V850FAKE_LINK_DOWN = 0,
    V850FAKE_LINK_HANDSHAKE = 1,
    V850FAKE_LINK_UP = 2,
};

struct V850FakeState {
    SysBusDevice parent_obj;

    /*
     * Outputs only -- see this file's header comment: both SRDY and
     * SREQ are driven by the real V850 side (the AM3517 only ever
     * configures them as inputs), so this device never has a GPIO
     * *input* of its own to receive.
     */
    qemu_irq srdy;
    qemu_irq sreq;
    bool srdy_level;
    bool sreq_level;
    QEMUTimer *srdy_retry_timer;
    QEMUTimer *srdy_defer_timer;   /* deferred SRDY edge, link state UP */
    bool sreq_on_defer;            /* also pulse SREQ when that edge fires */

    /* Position within the current full-duplex 140-byte exchange. */
    int pos;
    bool arming;           /* inside v850fake_arm_next_frame() */
    uint8_t rxbuf[V850FAKE_FRAME_LEN];
    uint8_t txbuf[V850FAKE_FRAME_LEN]; /* always holds the next frame to send */

    int link_state;
    uint16_t last_rx_seq;  /* last sequence number we've accepted (0 = none yet) */
    uint16_t tx_seq;       /* seq of the last frame we actually built (idle
                            * frames repeat it; building a real message
                            * advances it first -- see
                            * v850fake_arm_next_frame()) */

    /*
     * Wire type 2 bulk-transfer receive state -- see this file's
     * header comment. We only ever play the receiving half; the
     * transferred bytes themselves are never stored, just the
     * chunk-sequencing bookkeeping needed to answer correctly.
     */
    bool bulk_rx_active;
    uint8_t bulk_rx_transfer_id;
    uint16_t bulk_rx_chunk_count;
    uint16_t bulk_rx_last_chunk; /* 0 = none accepted yet */

    /*
     * Outgoing message FIFO. Anything that wants to send a real
     * message (a type-2 bulk-transfer reply from the link layer, or a
     * type-1 message from a module via v850fake_send()) pushes an
     * entry here; v850fake_arm_next_frame() pops exactly one per
     * exchange, each with a freshly advanced seq. Idle frames go out
     * whenever the FIFO is empty.
     */
    struct V850FakeTxEntry txq[V850FAKE_TXQ_LEN];
    unsigned txq_head;
    unsigned txq_count;

    /*
     * CAL module (0x11) per-category state -- see v850fake_mod_cal.c.
     * The real SS_V850_Proxy re-sends its GROUP request for a
     * category (same window_start, new seq) while it's still waiting
     * to see that category's transfer complete -- it is *not* asking
     * for a specific next chunk each time (found by boot test,
     * 2026-12-07: its request's window_start byte never advances past
     * 0 for any of our categories, since window_size covers all of
     * them in one window). The device is expected to push the whole
     * remaining window as a burst once, not re-push it on every
     * retry -- re-pushing on each retry overflows the tx queue and
     * corrupts delivery for every category after it (also found by
     * boot test, the first attempt at this fix). So: queue a
     * category's whole burst the first time its request is seen, and
     * ignore identical repeat requests while that burst is still
     * draining.
     */
    uint8_t cal_next_chunk[9];    /* next not-yet-queued chunk index */
    uint8_t cal_last_category;   /* 0xff = none serviced yet */
};

/* Renders exactly V850FAKE_FRAME_LEN (140) bytes as a single hex-pair
 * string, space-separated, in a static buffer -- diagnostic use only. */
/*
 * Per-frame "RX"/"TX(next)" hex dumps are off by default (they swamp the
 * console); set V850FAKE_TRACE=1 in QEMU's environment to get them back.
 * The decoded per-message "wire1 ..." lines are always on.
 */
static bool v850fake_trace_frames(void)
{
    static int cached = -1;

    if (cached < 0) {
        cached = getenv("V850FAKE_TRACE") != NULL;
    }
    return cached;
}

static const char *v850fake_hex140(const uint8_t *buf)
{
    static char out[V850FAKE_FRAME_LEN * 3 + 1];
    int i;

    for (i = 0; i < V850FAKE_FRAME_LEN; i++) {
        snprintf(out + i * 3, 4, "%02x ", buf[i]);
    }
    out[V850FAKE_FRAME_LEN * 3 - 1] = '\0';
    return out;
}

/* Sum of big-endian 16-bit words over [buf, buf+len), 16-bit wraparound. */
static uint16_t v850fake_word_sum(const uint8_t *buf, int len)
{
    uint16_t sum = 0;
    int i;

    for (i = 0; i < len; i += 2) {
        sum += rd_be16(buf + i);
    }
    return sum;
}

/*
 * Full header validity, per the review's point 3: type, length (for
 * non-idle types), and the ack-bit-15 check all invalidate the frame
 * *before* the checksum is even considered -- none of these fall back
 * to "process anyway with the bit masked off".
 */
static bool v850fake_header_valid(const uint8_t *frame)
{
    uint8_t type = frame[8];
    uint16_t raw_ack = rd_le16(frame + 2);
    uint16_t len;

    if (raw_ack & 0x8000) {
        return false;
    }
    if (type != 0 && type != 1 && type != 2 && type != 0xcc) {
        return false;
    }
    if (type != 0) {
        len = rd_le16(frame + 4);
        if (len < 1 || len > 128) {
            return false;
        }
    }

    /* Re-sum bytes 0-11 (checksum word included); valid iff == 0xffff. */
    return v850fake_word_sum(frame, 12) == 0xffff;
}

static bool v850fake_payload_valid(const uint8_t *frame)
{
    /*
     * Summed as big-endian words, but stored/compared as a native
     * little-endian ushort -- confirmed by the review; only the
     * header checksum (bytes 10-11) is actually big-endian on the
     * wire.
     */
    return v850fake_word_sum(frame + 12, 128) == rd_le16(frame + 6);
}

/*
 * Fills in `frame`'s checksum fields (6-7, 10-11) from everything else
 * already written into it -- call this last when building a frame.
 */
static void v850fake_finish_frame(uint8_t *frame)
{
    /* Payload checksum: summed big-endian, stored little-endian -- see
     * v850fake_payload_valid()'s comment. */
    wr_le16(frame + 6, v850fake_word_sum(frame + 12, 128));
    wr_be16(frame + 10, ~v850fake_word_sum(frame, 10));
}

/*
 * Arms the next frame in s->txbuf, per the current link_state --
 * called after *every* completed exchange regardless of whether
 * anything changed (confirmed by the review: the real V850's
 * FUN_00072870 unconditionally falls through to a re-arm when it
 * isn't building a fresh message). Most of the time we have no real
 * data to send, so the frame is type 0, empty, and *repeats* the seq
 * of whatever frame was last actually built (tx_seq now means "seq of
 * the last built frame", not "next seq to use") -- unless
 * v850fake_process_frame() queued a type-2 or wire-1 reply (see this
 * file's header comment), in which case *that* goes out instead, with
 * a freshly advanced seq, since it's a real message.
 *
 * Getting this backwards caused real, observed failures (found by the
 * user's own review of a live log, 2026-12-06): advancing tx_seq
 * *after* using it for the current frame meant the first real message
 * reused seq 1 (the handshake's own seq, never meant to be reused),
 * and idle frames written with the not-yet-consumed "next" seq let a
 * following real message collide with it -- the peer saw both as the
 * same seq and dropped the real message as a duplicate. Advancing
 * *before* building (for real messages only) and leaving idle frames
 * to simply repeat the current value fixes both at once.
 */
/* Virtual-time delay before the SRDY edge for a newly armed frame. */
#define V850FAKE_SRDY_DEFER_DEFAULT_NS (2 * 1000 * 1000)
static int64_t v850fake_srdy_defer_ns(void)
{
    return V850FAKE_SRDY_DEFER_DEFAULT_NS;
}

static void v850fake_srdy_defer_tick(void *opaque)
{
    V850FakeState *s = opaque;

    if (s->sreq_on_defer) {
        s->sreq_level = !s->sreq_level;
        qemu_set_irq(s->sreq, s->sreq_level);
        s->sreq_on_defer = false;
    }
    s->srdy_level = !s->srdy_level;
    qemu_set_irq(s->srdy, s->srdy_level);
}

static void v850fake_notify_idle(V850FakeState *s);

static void v850fake_arm_next_frame(V850FakeState *s)
{
    uint16_t ack = s->last_rx_seq;
    uint16_t seq;
    bool real_msg;

    if (!s->txq_count) {
        /* Modules may queue messages from their idle hook: pick them up now. */
        s->arming = true;
        v850fake_notify_idle(s);
        s->arming = false;
    }
    real_msg = s->txq_count != 0;

    memset(s->txbuf, 0, sizeof(s->txbuf));
    if (s->txq_count) {
        const struct V850FakeTxEntry *e = &s->txq[s->txq_head];

        seq = (s->tx_seq == 0x7ffe) ? 2 : (uint16_t)(s->tx_seq + 1);
        s->tx_seq = seq;
        wr_le16(s->txbuf + 4, e->len);
        s->txbuf[8] = e->type; /* 1: routed message, 2: bulk-transfer cmd */
        s->txbuf[9] = 0;
        memcpy(s->txbuf + 12, e->payload, e->len);
        s->txq_head = (s->txq_head + 1) % V850FAKE_TXQ_LEN;
        s->txq_count--;
    } else {
        seq = s->tx_seq; /* idle/ack-only: repeat, don't consume a new one */
        wr_le16(s->txbuf + 4, 0);    /* len -- type 0 carries no payload */
        s->txbuf[8] = 0;             /* type 0: idle/ack-only */
        s->txbuf[9] = 0;
    }
    wr_le16(s->txbuf + 0, seq);
    wr_le16(s->txbuf + 2, ack);
    v850fake_finish_frame(s->txbuf);

    /*
     * P9.14 "toggles when a frame is armed" -- see file header comment.
     *
     * In link state UP the edge is deferred by V850FAKE_SRDY_DEFER_NS
     * of virtual time instead of firing from inside the last byte of
     * the exchange that just completed. Found 2026-12-08 (CAL chunked
     * transfer): armed here, the edge reaches the guest while its SPI
     * code is still finishing the transfer that raised it, and the
     * guest mostly discards it -- the next exchange then only happens
     * on the guest's own ~330-400ms retransmit/poll timers, so at most
     * ~2 queued frames drain per proxy retry period and any CAL
     * category needing more than a handful of chunks never completes.
     * A real V850 can only raise SRDY after its transfer is over.
     */
    if (s->link_state == V850FAKE_LINK_UP && s->srdy_defer_timer) {
        if (real_msg) {
            /*
             * Slave has a queued message: also pulse SREQ. Without it the
             * guest only polls on its own ~400ms timer, delivering ~2 CAL
             * chunks per proxy retry period, so multi-chunk categories
             * (tuner 14, equalization 9, system 7) never completed.
             */
            s->sreq_on_defer = true;
        }
        if (!timer_pending(s->srdy_defer_timer)) {
            timer_mod(s->srdy_defer_timer,
                      qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      v850fake_srdy_defer_ns());
        }
    } else {
        s->srdy_level = !s->srdy_level;
        qemu_set_irq(s->srdy, s->srdy_level);
    }

    /*
     * In states DOWN/HANDSHAKE, P9.13/SREQ toggles alongside P9.14/
     * SRDY on *every* re-arm, not just at reset -- the review's point
     * 1. State UP's own SREQ gating is a separate, unconfirmed
     * question that doesn't affect boot and isn't modeled here.
     */
    if (s->link_state != V850FAKE_LINK_UP) {
        s->sreq_level = !s->sreq_level;
        qemu_set_irq(s->sreq, s->sreq_level);
    }
}

/*
 * Re-toggles SRDY *and* SREQ together (without rebuilding/re-arming
 * s->txbuf -- the frame already armed is still exactly what we want
 * to send) and reschedules itself forever. See V850FAKE_SRDY_RETRY_NS's
 * comment for why this exists and why both lines move together.
 * v850fake_txrx() cancels this timer the instant real SPI traffic
 * starts -- letting it keep firing is *not* harmless at that point
 * (an edge landing mid-transfer can make the real ISR abandon/restart
 * it, see v850fake_txrx()'s comment), so it must never fire again once
 * the bootstrap problem it exists for is solved.
 */
static void v850fake_srdy_retry_tick(void *opaque)
{
    V850FakeState *s = opaque;

    s->srdy_level = !s->srdy_level;
    qemu_set_irq(s->srdy, s->srdy_level);
    s->sreq_level = !s->sreq_level;
    qemu_set_irq(s->sreq, s->sreq_level);
    timer_mod(s->srdy_retry_timer,
              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + V850FAKE_SRDY_RETRY_NS);
}

enum {
    V850FAKE_ROUTE_IGNORE = 0,
    V850FAKE_ROUTE_TYPED = 1,
    V850FAKE_ROUTE_PASSTHROUGH = 2,
};

/*
 * Real QNX client addresses on SS_SCM_IPC's own local IPC fabric,
 * recovered from the real SS_SCM_IPC binary's static data (2026-12-06
 * dig: QNX/GM_Volt_22222221/fs0_extracted/elf_0x20777000's mod_table
 * at 0x117568 and IPCTask_LADR_MID_Map_Tbl at 0x1175e4 -- 20 real
 * client queues, named "<this>_MID" in startup_ccr.sh, e.g.
 * `waitfor /dev/mqueue/IPC_MID`). Each byte here is one client's
 * one-byte local address; a few clients have more than one.
 * V850FAKE_QNX_V850_PROXY (0xab) is *directly confirmed*, not just
 * matched by inference: it's the literal src key on every real
 * "ab a0 62 01 00"-style frame this device has ever seen, and
 * SS_V850_Proxy starts in startup_ccr.sh right after SS_SCM_IPC's
 * queue comes up -- exactly the module this device's peer would be.
 * The rest were matched by cross-referencing against the *dst* keys
 * below that the real V850 firmware's own routing table marks kind 0
 * ("ignore"): 10 of its 11 ignore-list keys hit a real client address
 * here (only 0x42 is still unmatched) -- far more than coincidence
 * over a 1-in-256 byte space, so the V850's table evidently enumerates
 * every QNX client's address even for the ones it never acts on.
 * None of the *active* (TYPED/PASSTHROUGH) dst keys below matched any
 * entry here -- those apparently aren't ordinary "_MID" clients at
 * all, which is exactly why they're still raw hex, not a name, in the
 * route table below. See v850fake_qnx_client_name() for lookup by any
 * byte (used for logging, not just these table entries).
 */
/* QNX client address constants live in v850fake_vocab.h (V850FakeQnxAddr). */

const struct V850FakeInboundEntry v850fake_inbound_table[] = {
#define V850FAKE_X_ROW(i, src, op, name, h, desc) { src, op, h, #name, desc },
    V850FAKE_INBOUND_LIST(V850FAKE_X_ROW)
#undef V850FAKE_X_ROW
};
const size_t v850fake_inbound_count = ARRAY_SIZE(v850fake_inbound_table);

struct V850FakeQnxClient {
    uint8_t addr;
    const char *name;
};

static const struct V850FakeQnxClient v850fake_qnx_clients[] = {
    { V850FAKE_QNX_POWER_MANAGER, "PowerManager" },
    { V850FAKE_QNX_SYSMGR,        "SYSMGR_MID" },
    { V850FAKE_QNX_USBUPDT,       "USBUPDT_MID" },
    { V850FAKE_QNX_TSI,           "TSI_MID" },
    { V850FAKE_QNX_BROWSER_QUE_A, "BROWSER_QUE" },
    { V850FAKE_QNX_BROWSER_QUE_B, "BROWSER_QUE" },
    { V850FAKE_QNX_AQA,           "AQA_MID" },
    { V850FAKE_QNX_HMI_A,         "HMI_MID" },
    { V850FAKE_QNX_CAMERA,        "CAMERA_MID" },
    { V850FAKE_QNX_NAVI_QUEUE,    "NAVI_QUEUE" },
    { V850FAKE_QNX_NAVI_SPEED,    "NAVI_SPEED" },
    { V850FAKE_QNX_MMP_DIAG_A,    "MMP_DIAG_MID" },
    { V850FAKE_QNX_BT,            "BT_MID" },
    { V850FAKE_QNX_HMI_B,         "HMI_MID" },
    { V850FAKE_QNX_AAP,           "AAP_MID" },
    { V850FAKE_QNX_WIFI,          "WIFI_MID" },
    { V850FAKE_QNX_MMP_DIAG_B,    "MMP_DIAG_MID" },
    { V850FAKE_QNX_V850_PROXY,    "V850_PROXY_MID" },
    { V850FAKE_QNX_XM_DATA,       "XM_DATA_MID" },
    { V850FAKE_QNX_MEDIA_SERVICE, "MediaService" },
    { V850FAKE_QNX_HMI_C,         "HMI_MID" },
};

/* Name of the real QNX client at this address, for logging -- any
 * byte, not just the ones named in v850fake_routes[] below. Returns
 * "unknown" for a byte that didn't match a real client (e.g. 0x42,
 * or any of the active TYPED/PASSTHROUGH keys -- see this enum's
 * comment above). */
static const char *v850fake_qnx_client_name(uint8_t addr)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(v850fake_qnx_clients); i++) {
        if (v850fake_qnx_clients[i].addr == addr) {
            return v850fake_qnx_clients[i].name;
        }
    }
    return "unknown";
}

struct V850FakeRoute {
    uint8_t key;
    uint8_t module_id; /* unused for IGNORE */
    uint8_t kind;
};

/*
 * Wire type 1's dst-key routing table -- see this file's header
 * comment. Keyed by the *destination* key only; src is a separate
 * lookup into this same table for the TYPED kind. The active
 * (TYPED/PASSTHROUGH) keys are still raw hex, not a
 * V850FAKE_QNX_*-named constant: per the comment on that enum above,
 * none of them matched a real QNX client address, so they don't yet
 * have a confirmed name. Module 0x11 (key 0xa0) and module 0x25 (key
 * 0x05) are the two exceptions with confirmed *behavior* (not QNX
 * client names -- they're purely V850-internal): see the header
 * comment's OPCID 0x62 and OPCID 0xa1 sections, dug out of
 * SS_V850_Proxy and SS_PowerManager respectively. The rest are
 * pending the same kind of dig into whichever module actually owns
 * them.
 */
static const struct V850FakeRoute v850fake_routes[] = {
    { 0x11, 0x07, V850FAKE_ROUTE_TYPED },
    { 0x12, 0x08, V850FAKE_ROUTE_TYPED },
    { 0xa7, 0x16, V850FAKE_ROUTE_TYPED },
    { 0x06, 0x02, V850FAKE_ROUTE_PASSTHROUGH },
    { 0x05, 0x25, V850FAKE_ROUTE_PASSTHROUGH }, /* OPCID 0xa1 -- see header */
    { 0x51, 0x09, V850FAKE_ROUTE_PASSTHROUGH },
    { 0xa0, 0x11, V850FAKE_ROUTE_PASSTHROUGH }, /* OPCID 0x62 -- see header */
    { 0x61, 0x05, V850FAKE_ROUTE_PASSTHROUGH },
    { 0x07, 0x03, V850FAKE_ROUTE_PASSTHROUGH },
    { 0x60, 0x06, V850FAKE_ROUTE_PASSTHROUGH },
    { 0x41, 0x35, V850FAKE_ROUTE_PASSTHROUGH },
    { 0x54, 0x36, V850FAKE_ROUTE_PASSTHROUGH },
    { 0xcf, 0x0e, V850FAKE_ROUTE_PASSTHROUGH },
    { 0x0d, 0x2f, V850FAKE_ROUTE_PASSTHROUGH },
    { 0x4f, 0x15, V850FAKE_ROUTE_PASSTHROUGH },
    { V850FAKE_QNX_MEDIA_SERVICE, 0, V850FAKE_ROUTE_IGNORE },
    { 0x42, 0, V850FAKE_ROUTE_IGNORE }, /* no matching QNX client found */
    { V850FAKE_QNX_AQA, 0, V850FAKE_ROUTE_IGNORE },
    { V850FAKE_QNX_HMI_A, 0, V850FAKE_ROUTE_IGNORE },
    { V850FAKE_QNX_BT, 0, V850FAKE_ROUTE_IGNORE },
    { V850FAKE_QNX_HMI_B, 0, V850FAKE_ROUTE_IGNORE },
    { V850FAKE_QNX_MMP_DIAG_B, 0, V850FAKE_ROUTE_IGNORE },
    { V850FAKE_QNX_BROWSER_QUE_A, 0, V850FAKE_ROUTE_IGNORE },
    { V850FAKE_QNX_BROWSER_QUE_B, 0, V850FAKE_ROUTE_IGNORE },
    { V850FAKE_QNX_POWER_MANAGER, 0, V850FAKE_ROUTE_IGNORE },
    { V850FAKE_QNX_NAVI_QUEUE, 0, V850FAKE_ROUTE_IGNORE },
};

struct V850FakeMsgId {
    uint8_t module_id;
    uint8_t msg_id;
    uint16_t code;
};

/* Per-module message-id -> internal message code, for TYPED routes
 * only -- see this file's header comment. */
static const struct V850FakeMsgId v850fake_msg_ids[] = {
    /* module 0x08 (key 0x12) */
    { 0x08, 0x42, 0x0822 }, { 0x08, 0x20, 0x0824 }, { 0x08, 0x22, 0x0825 },
    { 0x08, 0x44, 0x0826 }, { 0x08, 0x28, 0x0827 }, { 0x08, 0x2a, 0x0828 },
    { 0x08, 0x40, 0x0829 }, { 0x08, 0x23, 0x082a },
    { 0x08, 0x21, 0x0880 }, { 0x08, 0x29, 0x0881 }, { 0x08, 0x24, 0x0882 },
    { 0x08, 0x2b, 0x0883 },
    /* module 0x07 (key 0x11) */
    { 0x07, 0x00, 0x0700 }, { 0x07, 0x01, 0x0701 },
    { 0x07, 0x02, 0x0703 }, { 0x07, 0x03, 0x0704 },
    /* module 0x16 (key 0xa7) */
    { 0x16, 0xf1, 0x241f }, { 0x16, 0xf2, 0x2420 },
    { 0x16, 0xf3, 0x2421 }, { 0x16, 0xf4, 0x2422 },
};

static const struct V850FakeRoute *v850fake_route_lookup(uint8_t key)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(v850fake_routes); i++) {
        if (v850fake_routes[i].key == key) {
            return &v850fake_routes[i];
        }
    }
    return NULL;
}

static bool v850fake_msgid_lookup(uint8_t module_id, uint8_t msg_id,
                                   uint16_t *code)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(v850fake_msg_ids); i++) {
        if (v850fake_msg_ids[i].module_id == module_id &&
            v850fake_msg_ids[i].msg_id == msg_id) {
            *code = v850fake_msg_ids[i].code;
            return true;
        }
    }
    return false;
}

/*
 * Queues `payload` (length `len`, <=128) as a type-2 reply to go out
 * on the very next exchange -- see v850fake_arm_next_frame(). Zero-
 * pads the rest of the payload, matching how every other frame here
 * is built.
 */
static void v850fake_txq_push(V850FakeState *s, uint8_t type,
                               const uint8_t *payload, uint8_t len)
{
    struct V850FakeTxEntry *e;

    if (s->txq_count == V850FAKE_TXQ_LEN) {
        qemu_log_mask(LOG_UNIMP,
                      "v850fake: outgoing queue full, dropping type-%u "
                      "message\n", type);
        return;
    }
    e = &s->txq[(s->txq_head + s->txq_count) % V850FAKE_TXQ_LEN];
    memset(e, 0, sizeof(*e));
    e->type = type;
    e->len = len;
    memcpy(e->payload, payload, len);
    s->txq_count++;
}

static void v850fake_queue_type2_reply(V850FakeState *s,
                                        const uint8_t *payload, uint16_t len)
{
    v850fake_txq_push(s, 2, payload, (uint8_t)len);
}

/*
 * Module-facing API (v850fake_priv.h). Queues one type-1 message
 * `src`->`dst`/`id` with `len` data bytes. P[3] follows `mod`'s
 * convention (data length, or total length for p3_is_total modules).
 */
void v850fake_send(struct V850FakeState *s, const V850FakeModule *mod,
                   uint8_t src, uint8_t dst, uint8_t id,
                   const uint8_t *data, uint8_t len)
{
    uint8_t payload[4 + V850FAKE_MSG_MAX_DATA];

    if (len > V850FAKE_MSG_MAX_DATA) {
        qemu_log_mask(LOG_UNIMP,
                      "v850fake: %s: message too long (%u > %u), dropped\n",
                      mod->name, len, V850FAKE_MSG_MAX_DATA);
        return;
    }
    payload[0] = src;
    payload[1] = dst;
    payload[2] = id;
    payload[3] = mod->p3_is_total ? len + 4 : len;
    if (len) {
        memcpy(payload + 4, data, len);
    }
    v850fake_txq_push(s, 1, payload, 4 + len);

    /*
     * Kick: a real V850 raises SRDY/SREQ as soon as it has data. If the link is up,
     * no exchange is in progress and the armed frame is only an idle one, re-arm
     * now so the queued message is on the wire for the next exchange and SRDY+SREQ
     * are pulsed (deferred edge), instead of waiting for the guest's own poll timer.
     * (From inside a frame handler pos != 0, so the end-of-exchange re-arm does it.)
     */
    if (!s->arming && s->link_state == V850FAKE_LINK_UP && s->pos == 0 &&
        s->txbuf[8] == 0) {
        v850fake_arm_next_frame(s);
    }
}

/* Reply to `m`: same module, src/dst swapped. */
void v850fake_reply(struct V850FakeState *s, const V850FakeModule *mod,
                    const V850Msg *m, uint8_t id,
                    const uint8_t *data, uint8_t len)
{
    v850fake_send(s, mod, m->dst, m->src, id, data, len);
}

/* See v850fake_priv.h and v850fake_mod_cal.c's GROUP handler. */
uint8_t v850fake_cal_next_chunk(struct V850FakeState *s, uint8_t category_idx)
{
    return s->cal_next_chunk[category_idx];
}

void v850fake_cal_set_next_chunk(struct V850FakeState *s,
                                  uint8_t category_idx, uint8_t next_chunk)
{
    s->cal_next_chunk[category_idx] = next_chunk;
}

/*
 * See v850fake_priv.h and v850fake_mod_cal.c's GROUP handler: drop
 * any still-queued CAL GROUP chunk replies tagged for `stale_echo_
 * tag` (a category the real SS_V850_Proxy has already moved past).
 * Found by boot test (2026-12-07): a multi-chunk category's burst
 * drains at one chunk per link tick, so a later category's request
 * can arrive while the earlier one's chunks are still sitting in the
 * FIFO; blindly draining them first delayed every category behind it
 * by the time it took to push data the proxy had already given up
 * waiting for -- compounding across the whole category list. Leaves
 * every other queued entry (the wakeup ack, other categories' not-
 * yet-abandoned chunks, other modules' traffic) untouched and in
 * order.
 */
void v850fake_cal_flush_stale(struct V850FakeState *s, uint8_t stale_echo_tag)
{
    struct V850FakeTxEntry kept[V850FAKE_TXQ_LEN];
    unsigned kept_count = 0;
    unsigned i;

    for (i = 0; i < s->txq_count; i++) {
        struct V850FakeTxEntry *e = &s->txq[(s->txq_head + i) % V850FAKE_TXQ_LEN];
        bool is_stale_cal_chunk = e->type == 1 && e->len >= 7 &&
                                   e->payload[2] == 0x63 &&
                                   e->payload[4] == 0x01 &&
                                   e->payload[5] == stale_echo_tag;

        if (!is_stale_cal_chunk) {
            kept[kept_count++] = *e;
        }
    }

    memcpy(s->txq, kept, kept_count * sizeof(kept[0]));
    s->txq_head = 0;
    s->txq_count = kept_count;
}

uint8_t v850fake_cal_last_category(struct V850FakeState *s)
{
    return s->cal_last_category;
}

void v850fake_cal_set_last_category(struct V850FakeState *s, uint8_t category_idx)
{
    s->cal_last_category = category_idx;
}

/* "v850fake: wire1 src=.. dst=.. msg=.. [module] -- <text>" */
void v850fake_log(const V850FakeModule *mod, const V850Msg *m,
                  const char *fmt, ...)
{
    char text[256];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    qemu_log_mask(LOG_UNIMP,
                  "v850fake: [t=%" PRId64 "ms] wire1 src=0x%02x(%s) dst=0x%02x(%s) "
                  "msg=0x%02x [%s] -- %s\n",
                  qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL),
                  m->src, v850fake_qnx_client_name(m->src),
                  m->dst, v850fake_qnx_client_name(m->dst), m->id,
                  mod->name, text);
}

/*
 * Modeled modules -- see this file's header comment. A module sees
 * every non-ignored message addressed to its dst key; returning false
 * from on_msg() means "not mine/not modeled", and the generic
 * log-only handling below runs instead.
 */
static const V850FakeModule v850fake_generic = {
    .name = "generic",
};

static const V850FakeModule *const v850fake_modules[] = {
    &v850fake_mod_cal,
    &v850fake_mod_pm,
    &v850fake_mod_hmi,
    &v850fake_mod_aqa,
    &v850fake_mod_aqa_play,
};

static bool v850fake_try_module(V850FakeState *s, const V850Msg *m)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(v850fake_modules); i++) {
        const V850FakeModule *mod = v850fake_modules[i];

        if (mod->dst_key == m->dst && mod->on_msg) {
            return mod->on_msg(s, mod, m);
        }
    }
    return false;
}

static void v850fake_notify_idle(V850FakeState *s)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(v850fake_modules); i++) {
        if (v850fake_modules[i]->on_idle) {
            v850fake_modules[i]->on_idle(s, v850fake_modules[i]);
        }
    }
}

static void v850fake_notify_link_up(V850FakeState *s)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(v850fake_modules); i++) {
        if (v850fake_modules[i]->on_link_up) {
            v850fake_modules[i]->on_link_up(s, v850fake_modules[i]);
        }
    }
}

/*
 * Handles a received wire type 1 (routed message) -- see this file's
 * header comment. Classifies by the dst key's route kind; modeled
 * modules get first refusal (after the kind's own validity checks),
 * everything else is only logged as what the real V850 would do
 * (never posted anywhere, and, like the real one, never answered at
 * the link level).
 */
static void v850fake_handle_wire1(V850FakeState *s)
{
    V850Msg m;
    const struct V850FakeRoute *route;
    uint16_t code;

    m.src = s->rxbuf[12];
    m.dst = s->rxbuf[13];
    m.id = s->rxbuf[14];
    m.p3 = s->rxbuf[15];
    m.data = s->rxbuf + 16;
    m.frame_len = rd_le16(s->rxbuf + 4);
    m.data_len = m.frame_len >= 4 ? m.frame_len - 4 : 0;
    route = v850fake_route_lookup(m.dst);

    if (!route) {
        v850fake_log(&v850fake_generic, &m,
                     "dst key not in routing table, dropped");
        return;
    }

    switch (route->kind) {
    case V850FAKE_ROUTE_IGNORE:
        v850fake_log(&v850fake_generic, &m, "kind 0 (ignored)");
        break;

    case V850FAKE_ROUTE_TYPED:
        if (!v850fake_route_lookup(m.src)) {
            v850fake_log(&v850fake_generic, &m,
                         "typed route to module 0x%02x but src key not in "
                         "table, dropped", route->module_id);
            break;
        }
        if (!v850fake_msgid_lookup(route->module_id, m.id, &code)) {
            v850fake_log(&v850fake_generic, &m,
                         "typed route to module 0x%02x but msg id unknown, "
                         "dropped", route->module_id);
            break;
        }
        if (v850fake_try_module(s, &m)) {
            break;
        }
        v850fake_log(&v850fake_generic, &m,
                     "typed, module 0x%02x, internal message 0x%04x, "
                     "len=%u -- module not modeled, no reply sent",
                     route->module_id, code, m.p3);
        break;

    case V850FAKE_ROUTE_PASSTHROUGH:
        if (v850fake_try_module(s, &m)) {
            break;
        }
        v850fake_log(&v850fake_generic, &m,
                     "pass-through, module 0x%02x, internal message 0x2410, "
                     "len=%u (frame length, not P[3]=%u) -- module not "
                     "modeled, no reply sent",
                     route->module_id, m.frame_len, m.p3);
        break;
    }
}

/*
 * Handles a received wire type 2 (control/bulk-transfer) payload --
 * see this file's header comment for the command set and the
 * receiving-side protocol we implement. s->rxbuf[12] is the
 * sub-command (payload byte 0).
 */
static void v850fake_handle_wire2(V850FakeState *s)
{
    uint8_t cmd = s->rxbuf[12];

    switch (cmd) {
    case 0x01: { /* request: peer wants to send us a bulk transfer */
        uint8_t transfer_id = s->rxbuf[13];
        uint16_t chunk_count = rd_le16(s->rxbuf + 14);
        uint32_t total_len = rd_be32(s->rxbuf + 20);
        uint8_t reply[4];

        s->bulk_rx_active = true;
        s->bulk_rx_transfer_id = transfer_id;
        s->bulk_rx_chunk_count = chunk_count;
        s->bulk_rx_last_chunk = 0;

        qemu_log_mask(LOG_UNIMP,
                      "v850fake: wire2 REQUEST id=%u chunks=%u "
                      "total_len=%u -- accepting (bulk-transfer payload "
                      "not modeled)\n",
                      transfer_id, chunk_count, total_len);

        reply[0] = 0x81;
        reply[1] = 0; /* status 0 = accept */
        reply[2] = transfer_id;
        reply[3] = 0;
        v850fake_queue_type2_reply(s, reply, sizeof(reply));
        break;
    }

    case 0x02: { /* data chunk */
        uint8_t last_flag = s->rxbuf[13];
        uint16_t chunk_num = rd_le16(s->rxbuf + 16);
        uint16_t data_len = rd_le16(s->rxbuf + 18);
        uint16_t expected;

        if (!s->bulk_rx_active) {
            qemu_log_mask(LOG_UNIMP,
                          "v850fake: wire2 DATA chunk=%u with no active "
                          "transfer -- ignoring\n", chunk_num);
            break;
        }

        expected = s->bulk_rx_last_chunk + 1;
        if (chunk_num != expected) {
            uint8_t reply[4];

            qemu_log_mask(LOG_UNIMP,
                          "v850fake: wire2 DATA chunk=%u out of order "
                          "(expected %u) -- requesting resend\n",
                          chunk_num, expected);
            reply[0] = 0x83;
            reply[1] = 0xff;
            wr_le16(reply + 2, expected);
            v850fake_queue_type2_reply(s, reply, sizeof(reply));
            break;
        }

        s->bulk_rx_last_chunk = chunk_num;
        qemu_log_mask(LOG_UNIMP,
                      "v850fake: wire2 DATA chunk=%u/%u len=%u last=%d "
                      "-- accepted (payload not stored)\n",
                      chunk_num, s->bulk_rx_chunk_count, data_len,
                      !!last_flag);

        if (last_flag) {
            uint8_t reply[4];

            qemu_log_mask(LOG_UNIMP,
                          "v850fake: wire2 transfer id=%u complete\n",
                          s->bulk_rx_transfer_id);
            reply[0] = 0x83;
            reply[1] = 1; /* success */
            wr_le16(reply + 2, chunk_num);
            v850fake_queue_type2_reply(s, reply, sizeof(reply));
            s->bulk_rx_active = false;
        }
        break;
    }

    case 0x0f: { /* abort/end */
        uint8_t transfer_id = s->rxbuf[13];

        if (s->bulk_rx_active && transfer_id == s->bulk_rx_transfer_id) {
            uint8_t reply[4];

            qemu_log_mask(LOG_UNIMP, "v850fake: wire2 ABORT id=%u\n",
                          transfer_id);
            reply[0] = 0x83;
            reply[1] = 3; /* abort/error */
            wr_le16(reply + 2, s->bulk_rx_last_chunk);
            v850fake_queue_type2_reply(s, reply, sizeof(reply));
            s->bulk_rx_active = false;
        } else {
            qemu_log_mask(LOG_UNIMP,
                          "v850fake: wire2 ABORT id=%u doesn't match "
                          "active transfer -- ignoring\n", transfer_id);
        }
        break;
    }

    case 0x81:
    case 0x83:
        /* Replies to a bulk send *we* originated -- never happens,
         * since we never issue our own 01 (no real app above us). */
        qemu_log_mask(LOG_UNIMP,
                      "v850fake: received wire2 reply 0x%02x -- we never "
                      "originate a bulk send of our own, ignoring\n", cmd);
        break;

    default:
        qemu_log_mask(LOG_UNIMP,
                      "v850fake: received unhandled wire2 command 0x%02x\n",
                      cmd);
        break;
    }
}

static void v850fake_process_frame(V850FakeState *s)
{
    uint16_t seq, ack;
    uint16_t raw_seq, raw_ack;

    if (!v850fake_header_valid(s->rxbuf)) {
        qemu_log_mask(LOG_UNIMP,
                      "v850fake: dropping frame with bad header checksum "
                      "(sum=0x%04x) -- first 16 bytes: "
                      "%02x %02x %02x %02x %02x %02x %02x %02x "
                      "%02x %02x %02x %02x %02x %02x %02x %02x\n",
                      v850fake_word_sum(s->rxbuf, 12),
                      s->rxbuf[0], s->rxbuf[1], s->rxbuf[2], s->rxbuf[3],
                      s->rxbuf[4], s->rxbuf[5], s->rxbuf[6], s->rxbuf[7],
                      s->rxbuf[8], s->rxbuf[9], s->rxbuf[10], s->rxbuf[11],
                      s->rxbuf[12], s->rxbuf[13], s->rxbuf[14], s->rxbuf[15]);
        return;
    }

    /*
     * raw_ack's bit 15 would have already invalidated this frame in
     * v850fake_header_valid() above -- it's not a separate
     * "resend-on-reject" signal to react to here (the review's point
     * 3; this file's earlier handling of that bit was wrong).
     */
    raw_seq = rd_le16(s->rxbuf + 0);
    raw_ack = rd_le16(s->rxbuf + 2);
    seq = raw_seq & 0x7fff;
    ack = raw_ack & 0x7fff;

    switch (s->link_state) {
    case V850FAKE_LINK_DOWN:
        /* Raw, unmasked comparison -- states 0/1 don't mask bit 15. */
        if (raw_seq == 1) {
            s->last_rx_seq = 1;
            s->link_state = V850FAKE_LINK_HANDSHAKE;
            qemu_log_mask(LOG_UNIMP,
                          "v850fake: saw peer seq=1, link handshake started\n");
        }
        break;

    case V850FAKE_LINK_HANDSHAKE:
        /* Raw, unmasked comparison -- states 0/1 don't mask bit 15. */
        if (raw_ack == 1) {
            s->link_state = V850FAKE_LINK_UP;
            /*
             * tx_seq stays at 1 (the handshake's own seq) until a real
             * message is built, which advances it *before* using it --
             * see v850fake_arm_next_frame()'s comment. Idle frames
             * keep repeating 1 until then.
             */
            qemu_log_mask(LOG_UNIMP,
                          "v850fake: peer acked our seq=1 -- link up "
                          "(internal message 0x0231)\n");
            v850fake_notify_link_up(s);
        }
        break;

    case V850FAKE_LINK_UP:
        if (seq == 1 && ack == 0) {
            qemu_log_mask(LOG_UNIMP,
                          "v850fake: peer restarted (seq=1/ack=0) -- link "
                          "down (internal message 0x2403)\n");
            s->link_state = V850FAKE_LINK_DOWN;
            s->last_rx_seq = 0;
            break;
        }

        if (seq == s->last_rx_seq) {
            if (v850fake_trace_frames()) {
                qemu_log_mask(LOG_UNIMP,
                              "v850fake: dropping duplicate seq=%u\n", seq);
            }
            break;
        }

        {
            uint16_t expected = (s->last_rx_seq == 0x7ffe)
                                 ? 2 : (uint16_t)(s->last_rx_seq + 1);
            bool forced = (raw_seq & 0x8000) != 0;

            if (seq != expected && !forced) {
                qemu_log_mask(LOG_UNIMP,
                              "v850fake: dropping out-of-order seq=%u "
                              "(expected %u)\n", seq, expected);
                break;
            }
        }

        if (!v850fake_payload_valid(s->rxbuf)) {
            qemu_log_mask(LOG_UNIMP,
                          "v850fake: dropping seq=%u with bad payload "
                          "checksum\n", seq);
            break;
        }

        s->last_rx_seq = seq;

        switch (s->rxbuf[8]) {
        case 0:
            break; /* idle/ack-only -- nothing to do */
        case 1:
            v850fake_handle_wire1(s);
            break;
        case 2:
            v850fake_handle_wire2(s);
            break;
        default:
            qemu_log_mask(LOG_UNIMP,
                          "v850fake: received unhandled wire type 0x%02x\n",
                          s->rxbuf[8]);
            break;
        }
        break;
    }
}

uint32_t v850fake_txrx(void *opaque, uint32_t val, int bits)
{
    V850FakeState *s = V850FAKE(opaque);
    int nbytes = (bits + 7) / 8;
    uint32_t rx = 0;
    int i;

    /*
     * Stop the periodic SRDY/SREQ retry timer the moment real SPI
     * traffic starts -- it exists only to guarantee some edge lands
     * after the guest's interrupt config is in place (see
     * V850FAKE_SRDY_RETRY_NS's comment), a problem real traffic
     * reaching here proves is already solved. Letting it keep firing
     * is not the harmless redundant edge this file previously assumed:
     * if the real driver's own transfer takes longer than the retry
     * period to write all 140 bytes (plausible -- see LOG.md,
     * 2026-12-06, the per-byte RX-poll timing this device's McSPI
     * model doesn't make the guest wait on), an edge landing
     * *mid-transfer* can make the real ISR abandon/restart it --
     * which is exactly what produced the "01 00" x70 symptom this
     * fix addresses, not a non-conforming probe from the peer as
     * first assumed.
     */
    if (s->srdy_retry_timer) {
        timer_del(s->srdy_retry_timer);
    }

    for (i = 0; i < nbytes; i++) {
        uint8_t tx_byte = (val >> (8 * (nbytes - 1 - i))) & 0xff;
        uint8_t rx_byte = 0;

        if (s->pos < V850FAKE_FRAME_LEN) {
            s->rxbuf[s->pos] = tx_byte;
            rx_byte = s->txbuf[s->pos];
        } else {
            /*
             * Word length doesn't evenly divide V850FAKE_FRAME_LEN --
             * shouldn't happen for the 8/16/32-bit word lengths McSPI
             * actually supports (140 divides evenly by all three), but
             * don't walk off either buffer if it somehow does.
             */
            qemu_log_mask(LOG_UNIMP,
                          "v850fake: SPI word straddles frame boundary "
                          "(pos=%d, bits=%d) -- dropping byte\n",
                          s->pos, bits);
        }
        rx = (rx << 8) | rx_byte;
        s->pos++;
    }

    if (s->pos >= V850FAKE_FRAME_LEN) {
        /*
         * Re-arm after *every* completed exchange, whether or not
         * anything changed -- confirmed by the independent review of
         * the real V850 decompile: FUN_00072870 unconditionally falls
         * through to a re-arm (which also toggles the handshake pins)
         * whenever it isn't building a fresh message, which is always
         * true here since no message layer exists yet. See this
         * file's header comment and v850fake_arm_next_frame()'s.
         */
        if (v850fake_trace_frames()) {
            qemu_log_mask(LOG_UNIMP, "v850fake: [t=%" PRId64 "ms] RX %s\n",
                          qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL),
                          v850fake_hex140(s->rxbuf));
        }

        v850fake_process_frame(s);
        v850fake_arm_next_frame(s);

        if (v850fake_trace_frames()) {
            qemu_log_mask(LOG_UNIMP, "v850fake: TX(next) %s\n",
                          v850fake_hex140(s->txbuf));
        }

        s->pos = 0;
    }

    return rx;
}

static void v850fake_reset(DeviceState *dev)
{
    V850FakeState *s = V850FAKE(dev);

    s->pos = 0;
    s->link_state = V850FAKE_LINK_DOWN;
    s->last_rx_seq = 0;
    s->tx_seq = 1;
    memset(s->rxbuf, 0, sizeof(s->rxbuf));
    s->bulk_rx_active = false;
    s->bulk_rx_transfer_id = 0;
    s->bulk_rx_chunk_count = 0;
    s->bulk_rx_last_chunk = 0;
    s->txq_head = 0;
    s->txq_count = 0;
    memset(s->cal_next_chunk, 0, sizeof(s->cal_next_chunk));
    s->cal_last_category = 0xff;

    /* Arms the initial seq=1/ack=0/type=0 handshake-opener frame. */
    v850fake_arm_next_frame(s);

    /* P9.13 "toggles at start-up" -- see file header comment. */
    s->sreq_level = true;
    qemu_set_irq(s->sreq, s->sreq_level);

    /* See V850FAKE_SRDY_RETRY_NS's comment -- keeps re-signalling both
     * SRDY and SREQ until the guest's edge-detect is actually armed
     * to see one of them. */
    timer_mod(s->srdy_retry_timer,
              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + V850FAKE_SRDY_RETRY_NS);
}

static void v850fake_init(Object *obj)
{
    V850FakeState *s = V850FAKE(obj);

    qdev_init_gpio_out_named(DEVICE(s), &s->srdy, "srdy", 1);
    qdev_init_gpio_out_named(DEVICE(s), &s->sreq, "sreq", 1);
    s->srdy_retry_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL,
                                        v850fake_srdy_retry_tick, s);
    s->srdy_defer_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL,
                                        v850fake_srdy_defer_tick, s);
}

static void v850fake_instance_finalize(Object *obj)
{
    V850FakeState *s = V850FAKE(obj);

    if (s->srdy_retry_timer) {
        timer_free(s->srdy_retry_timer);
    }
    if (s->srdy_defer_timer) {
        timer_free(s->srdy_defer_timer);
    }
}

static void v850fake_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    device_class_set_legacy_reset(dc, v850fake_reset);
}

static const TypeInfo v850fake_type_info = {
    .name = TYPE_V850FAKE,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(V850FakeState),
    .instance_init = v850fake_init,
    .instance_finalize = v850fake_instance_finalize,
    .class_init = v850fake_class_init,
};

static void v850fake_register_types(void)
{
    type_register_static(&v850fake_type_info);
}

type_init(v850fake_register_types)

DeviceState *v850fake_create(void)
{
    DeviceState *dev = qdev_new(TYPE_V850FAKE);

    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    v850fake_input_attach(dev);
    return dev;
}
