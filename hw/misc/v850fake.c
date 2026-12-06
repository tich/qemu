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
 * What's still genuinely unknown and NOT modeled below: the message
 * layer riding on top of this (wire type 1's chunked data transfers,
 * type 2's 0x01/0x02/0x0f/0x81/0x83 control commands) -- both are
 * logged via LOG_UNIMP with what little is known about their framing,
 * never guessed at further. Every frame this device sends is type 0
 * (idle/ack-only); it never originates data of its own.
 */

#include "qemu/osdep.h"
#include "hw/misc/v850fake.h"
#include "hw/core/qdev.h"
#include "hw/core/irq.h"
#include "hw/core/sysbus.h"
#include "qemu/module.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qapi/error.h"

OBJECT_DECLARE_SIMPLE_TYPE(V850FakeState, V850FAKE)

#define V850FAKE_FRAME_LEN 140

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

    /* Position within the current full-duplex 140-byte exchange. */
    int pos;
    uint8_t rxbuf[V850FAKE_FRAME_LEN];
    uint8_t txbuf[V850FAKE_FRAME_LEN]; /* always holds the next frame to send */

    int link_state;
    uint16_t last_rx_seq;  /* last sequence number we've accepted (0 = none yet) */
    uint16_t tx_seq;       /* sequence number to use in our *next* outgoing frame */
};

static uint16_t rd_be16(const uint8_t *p)
{
    return (p[0] << 8) | p[1];
}

static void wr_be16(uint8_t *p, uint16_t v)
{
    p[0] = v >> 8;
    p[1] = v & 0xff;
}

static uint16_t rd_le16(const uint8_t *p)
{
    return p[0] | (p[1] << 8);
}

static void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = v & 0xff;
    p[1] = v >> 8;
}

/* Renders exactly V850FAKE_FRAME_LEN (140) bytes as a single hex-pair
 * string, space-separated, in a static buffer -- diagnostic use only. */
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
 * isn't building a fresh message). We never have real data to send
 * (no message layer modeled), so every frame is type 0, empty, and
 * tx_seq never advances here -- it only would when a real message is
 * built, which never happens yet.
 */
static void v850fake_arm_next_frame(V850FakeState *s)
{
    uint16_t seq = s->tx_seq;
    uint16_t ack = s->last_rx_seq;

    memset(s->txbuf, 0, sizeof(s->txbuf));
    wr_le16(s->txbuf + 0, seq);
    wr_le16(s->txbuf + 2, ack);
    wr_le16(s->txbuf + 4, 0);    /* len -- type 0 carries no payload */
    s->txbuf[8] = 0;             /* type 0: idle/ack-only */
    s->txbuf[9] = 0;
    v850fake_finish_frame(s->txbuf);

    /* P9.14 "toggles when a frame is armed" -- see file header comment. */
    s->srdy_level = !s->srdy_level;
    qemu_set_irq(s->srdy, s->srdy_level);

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
             * tx_seq stays at 1 -- it only advances when a real
             * message is built (never, currently). See
             * v850fake_arm_next_frame()'s comment.
             */
            qemu_log_mask(LOG_UNIMP,
                          "v850fake: peer acked our seq=1 -- link up "
                          "(internal message 0x0231)\n");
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
            qemu_log_mask(LOG_UNIMP,
                          "v850fake: dropping duplicate seq=%u\n", seq);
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
            qemu_log_mask(LOG_UNIMP,
                          "v850fake: received wire type 1 (data chunk, "
                          "len=%u) -- message layer not implemented\n",
                          rd_le16(s->rxbuf + 4));
            break;
        case 2:
            qemu_log_mask(LOG_UNIMP,
                          "v850fake: received wire type 2 control command "
                          "0x%02x -- message layer not implemented\n",
                          s->rxbuf[12]);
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
        qemu_log_mask(LOG_UNIMP, "v850fake: RX %s\n",
                      v850fake_hex140(s->rxbuf));

        v850fake_process_frame(s);
        v850fake_arm_next_frame(s);

        qemu_log_mask(LOG_UNIMP, "v850fake: TX(next) %s\n",
                      v850fake_hex140(s->txbuf));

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
}

static void v850fake_instance_finalize(Object *obj)
{
    V850FakeState *s = V850FAKE(obj);

    if (s->srdy_retry_timer) {
        timer_free(s->srdy_retry_timer);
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
    return dev;
}
