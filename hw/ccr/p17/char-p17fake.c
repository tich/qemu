/*
 * Minimal behavioral model of whatever is really on the other end of
 * SS_TSI's UART4 (physical "/dev/ser3") serial protocol.
 *
 * This was first built as "v850fake," on the assumption that SS_TSI's
 * UART4 peer was the real unit's V850 "CNR" microcontroller. It isn't:
 * the user's own independent analysis, then a 2012 Volt service-manual
 * cross-check (2026-12-05, see
 * investigations/qnx-panasonic-emulation/LOG.md's "Correction: not the
 * V850 at all" and "Who is on the other end of UART4" entries), found
 * the real peer is the **P17 Info Display Module** -- a dedicated
 * display/touch controller, not the V850 at all. Renamed to "p17fake"
 * to match once that was confirmed.
 *
 * Confirmed protocol (SS_TSI always initiates):
 *   0x10 request (10 bytes): opcode, 2-byte dimming value (hi,lo), 5
 *     zero bytes, 2-byte big-endian checksum (plain running byte-sum
 *     over the preceding bytes). Reply is 11 bytes -- but SS_TSI's
 *     receive code actually waits for 21 bytes total: it expects to see
 *     its own 10-byte request echoed back too (either order), not just
 *     the reply alone. A real device apparently either has its TX/RX
 *     electrically looped or deliberately echoes what it received; this
 *     model has no such loopback, so it sends the echo explicitly.
 *   0x11 / 0x12 requests (3 bytes): opcode + its own 2-byte checksum (so
 *     e.g. 0x11's checksum is plain 0x0011). 0x11 is sent by SS_TSI after
 *     a 0x10 reply has status bit 0 set; 0x12 is sent on an internal flag
 *     nothing was found to ever set, so it's never actually observed.
 *   0x10 reply (11 bytes): byte[0]=0x40 (fixed ack marker, not an opcode
 *     echo), byte[1]=status (bit0: please follow up with 0x11; bits4-6:
 *     error; 0: normal), byte[4]=touch count (rising edge=press, falling
 *     edge=release), bytes[5,6]=X,Y, bytes[2,3,7,8]=unused/unobserved,
 *     bytes[9,10]=checksum. An idle "no touch" reply is
 *     40 00 00 00 00 00 00 00 00 00 40.
 *   0x11 reply (21 bytes): byte[0]=0x41, only byte[1] (status) is ever
 *     read back by SS_TSI, checksum in the last 2 bytes -- but a receive-
 *     code quirk also requires byte[11] to read as 0x11, and possibly 3
 *     more bytes to follow (24 total) -- flagged as unconfirmed/untested
 *     by the user's own analysis, not guessed at further here. 0x12's
 *     reply shares this same shape (SS_TSI's framing parser only ever
 *     recognizes 0x10/0x11, never a literal 0x12 echo).
 *   After 30 failed/missing replies in a row, SS_TSI resets this
 *     controller via GPIO and starts over (not modeled here -- this
 *     model always replies, so that path is never exercised).
 *
 * This model does not fabricate real touch input (no touchscreen is
 * wired up in this emulation to drive one) -- every reply reports
 * "idle, no touch," an honest invariant rather than a placeholder, same
 * reasoning as this port's other devices that have no real data source
 * (e.g. hw/misc/omap3_mcbsp.c's permanently-empty XBUFFSTAT).
 *
 * Any opcode byte other than 0x10/0x11/0x12 is logged via LOG_UNIMP
 * (-d unimp) rather than guessed at -- this is the real, intended behavior
 * for "an opcode we don't understand," not a placeholder for one we do.
 */

#include "qemu/osdep.h"
#include "char-p17fake.h"
#include "qemu/module.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/core/irq.h"

/* Set to 1 for verbose per-frame tracing (every valid frame seen/sent). */
#define P17FAKE_DEBUG 0

/*
 * How often to retry pushing queued reply bytes into the frontend's RX
 * FIFO. The real UART model only ever advertises a few bytes of FIFO
 * space at a time (its receive-trigger level, typically 1-14 bytes -- see
 * serial_can_receive() in hw/char/serial.c), not "the whole reply fits or
 * nothing does" -- an 11- or 21-byte reply has to trickle out over several
 * rounds as the guest drains its FIFO, same as any real device would.
 * Same period/rationale as hw/misc/omap3_mcbsp.c's MCBSP_DRQ_PERIOD_NS.
 */
#define P17FAKE_TX_RETRY_NS 100000 /* 100us of virtual time */

#define P17FAKE_RXBUF_MAX 64
#define P17FAKE_TXBUF_MAX 32

typedef struct P17FakeChardev {
    Chardev parent;
    uint8_t rxbuf[P17FAKE_RXBUF_MAX];
    int rxlen;

    uint8_t txbuf[P17FAKE_TXBUF_MAX];
    int txlen;
    int txoff;
    QEMUTimer *tx_timer;

    /*
     * Current touch state, driven by p17fake_chr_touch_event() (see
     * ccr.c's touch-input device, which feeds it from the QEMU
     * display's own mouse/touch events). Reported in every 0x10
     * reply's touch count/X/Y fields -- see p17fake_build_reply10().
     */
    bool touch_down;
    uint8_t touch_x;
    uint8_t touch_y;
    /*
     * Press latch (2026-12-13): a press that no 0x10 poll has reported
     * yet (press_unseen) keeps being reported even if the input side has
     * already released (release_held), so the release goes out on the
     * poll AFTER the press. Without it a tap shorter than SS_TSI's poll
     * gap -- seen live under guest load: whole taps vanished before
     * /eMsgBoxIDGui -- was never seen at all. last_count tracks what the
     * previous reply said, for the edge log lines below.
     */
    bool press_unseen;
    bool release_held;
    uint8_t last_count;
    uint32_t polls;

    /*
     * The display link's own wake/sleep state, driven by
     * p17fake_link_in() from GPIO6 bit 23 (ccr.c -- SS_TSI calls this
     * line "CAN wakeup"; confirmed low=link awake, high=link off/
     * asleep). While false, the real link's own transceiver would be
     * powered down, so this model drops incoming UART bytes rather
     * than buffering/answering them -- see p17fake_chr_write().
     */
    bool link_awake;
} P17FakeChardev;

DECLARE_INSTANCE_CHECKER(P17FakeChardev, P17FAKE_CHARDEV,
                          TYPE_CHARDEV_P17FAKE)

/*
 * Checksum: a plain running sum of every byte in [buf, buf+len), kept in a
 * 16-bit accumulator. Confirmed bit-for-bit against a real captured frame
 * (SS_TSI's own FUN_001025a4) -- see LOG.md's "AM3517-side pivot" entry.
 */
static uint16_t p17fake_checksum(const uint8_t *buf, int len)
{
    uint16_t sum = 0;
    int i;

    for (i = 0; i < len; i++) {
        sum += buf[i];
    }
    return sum;
}

/*
 * Render buf as a space-separated hex string into a caller-provided
 * stack buffer, for logging. Every log line below shows the actual
 * bytes involved, not just a terse summary -- this model talks to
 * reverse-engineered, still partly-unconfirmed protocol details (see
 * the file header comment), so seeing the raw wire content directly
 * in the log is the whole point, not an afterthought.
 */
static const char *p17fake_hex(char *out, size_t outsz, const uint8_t *buf,
                                int len)
{
    size_t pos = 0;
    int i;

    for (i = 0; i < len && pos + 3 <= outsz; i++) {
        pos += snprintf(out + pos, outsz - pos, "%02x ", buf[i]);
    }
    return out;
}

/* Big enough for a hex dump of anything in rxbuf/txbuf (64/32 bytes). */
#define P17FAKE_HEXBUF_SZ 256

/*
 * The 11-byte core of a 0x10 reply: fixed 0x40 marker, status/touch-
 * count/X/Y, checksum over the preceding 9 bytes. The caller still has
 * to append the 10-byte echo of the original request to get the real,
 * full 21-byte exchange -- see the call site.
 *
 * Touch count/X/Y semantics are confirmed, not guessed, from decompiling
 * SS_TSI's own reply handler (FUN_00103148, reached from the dispatcher's
 * state-1 "normal" branch -- see LOG.md's "Touch functionality" entry,
 * 2026-12-05): it compares this poll's count byte against the *previous*
 * poll's, and treats an increase as a new touch (uses this poll's X/Y),
 * a decrease as a release (uses the *previous* poll's X/Y, not this
 * one's), and specifically count==1 with a small X/Y delta as "no real
 * change" (debounce, SS_TSI's own, not something this model needs to
 * replicate). I.e. count is a live touch-point count, not an incrementing
 * ID -- for a single-touch panel that's just 1 while touched, 0
 * released, exactly what qemu's own BTN_down tracks. X/Y are single
 * bytes (0-255), so whatever the real panel's resolution is, it reports
 * coordinates pre-scaled into that range -- matched here by linearly
 * scaling qemu's normalized input-event axis range into 0-255.
 */
static void p17fake_build_reply10(P17FakeChardev *s, uint8_t *out)
{
    uint16_t sum;

    out[0] = 0x40; /* fixed ack marker -- not an opcode echo */
    /*
     * status: always reports "normal" (bit0 clear). This is why
     * SS_TSI is never observed sending 0x11/0x12 in any boot test --
     * bit0 is what asks it to follow up with 0x11, and it's never
     * set. That's correct as far as it goes (normal/idle really
     * shouldn't ask for a follow-up), but the real condition that
     * makes the actual P17 module set this bit is NOT known, and
     * can't be recovered from SS_TSI's own code even in principle
     * (confirmed by the user's own decompile review, 2026-12-05):
     * SS_TSI only reads this bit to decide whether to send 0x11 --
     * nothing shows what the display-side trigger is. Worse, nothing
     * in SS_TSI was found to ever *read back* the one byte of the
     * 0x11 reply it does store, so even setting this bit and sending
     * a real 0x11 reply wouldn't currently produce any observable
     * effect -- exercising that path may need a working real display
     * (or a capture from one), not just a guess at this byte. Not
     * modeled here for exactly that reason -- it'd be a guess with no
     * way to even confirm it did anything.
     */
    out[1] = 0x00;
    out[2] = 0x00; /* unused/unobserved */
    out[3] = 0x00; /* unused/unobserved */
    out[4] = s->touch_down ? 1 : 0; /* live touch-point count */
    out[5] = s->touch_x;
    out[6] = s->touch_y;
    s->polls++;
    if (out[4] != s->last_count) {
        qemu_log("p17fake: touch %s reported to SS_TSI at (%u,%u), poll %u, t=%" PRId64 " ms\n",
                 out[4] ? "PRESS" : "release", s->touch_x, s->touch_y, s->polls,
                 qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL));
        s->last_count = out[4];
    }
    if (out[4]) {
        s->press_unseen = false;
        if (s->release_held) {          /* input already let go: release on the next poll */
            s->release_held = false;
            s->touch_down = false;
        }
    }
    out[7] = 0x00; /* unused/unobserved */
    out[8] = 0x00; /* unused/unobserved */
    sum = p17fake_checksum(out, 9);
    out[9] = sum >> 8;
    out[10] = sum & 0xff;
}

/*
 * The 0x11/0x12 reply: fixed 0x41 marker, only byte[1] (status) is ever
 * read back by SS_TSI, byte[11]=0x11 to satisfy a receive-code quirk
 * (see the file header comment -- this may actually need to be 24 bytes
 * total, unconfirmed), checksum over the preceding 19 bytes.
 */
static const uint8_t p17fake_reply_11[21] = {
    0x41, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x11, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* payload */
    0x00, 0x52,                                      /* checksum */
};

/*
 * Push as many queued reply bytes as the frontend currently has room for,
 * and reschedule if any remain -- see P17FAKE_TX_RETRY_NS above for why
 * this can't just be one qemu_chr_be_write() call.
 */
static void p17fake_tx_drain(void *opaque)
{
    Chardev *chr = opaque;
    P17FakeChardev *s = P17FAKE_CHARDEV(chr);
    int can;

    if (s->txoff >= s->txlen) {
        return;
    }

    can = qemu_chr_be_can_write(chr);
    if (can > 0) {
        int n = MIN(can, s->txlen - s->txoff);

        qemu_chr_be_write(chr, s->txbuf + s->txoff, n);
        s->txoff += n;
    }

    if (s->txoff < s->txlen) {
        /*
         * Not logged per-tick (this fires every P17FAKE_TX_RETRY_NS
         * until the frontend has room) -- would-be log spam with no
         * diagnostic value beyond what's already visible: the "replying
         * with N bytes" line already shows the full reply, and if this
         * never completes, the next request's "new reply queued while
         * a previous one was still draining" message below will say so.
         */
        timer_mod(s->tx_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + P17FAKE_TX_RETRY_NS);
    }
#if P17FAKE_DEBUG
    else {
        qemu_log_mask(LOG_UNIMP,
                      "p17fake: finished delivering the full %d-byte "
                      "reply\n", s->txlen);
    }
#endif
}

static void p17fake_queue_reply(Chardev *chr, const uint8_t *reply, int len)
{
    P17FakeChardev *s = P17FAKE_CHARDEV(chr);

    if (s->txoff < s->txlen) {
        /*
         * Shouldn't happen in practice -- SS_TSI's state machine is
         * strictly request-then-wait-for-reply, never two requests in
         * flight at once -- but don't silently clobber a reply still
         * draining if it somehow does.
         */
        qemu_log_mask(LOG_UNIMP,
                      "p17fake: new reply queued while a previous one "
                      "(opcode 0x%02x, %d/%d bytes sent) was still "
                      "draining -- dropping the old one\n",
                      s->txbuf[0], s->txoff, s->txlen);
    }

    g_assert(len <= P17FAKE_TXBUF_MAX);
    memcpy(s->txbuf, reply, len);
    s->txlen = len;
    s->txoff = 0;

    p17fake_tx_drain(chr);
}

/* Parse and consume as many complete frames as are currently buffered. */
static void p17fake_process(Chardev *chr)
{
    P17FakeChardev *s = P17FAKE_CHARDEV(chr);
    char hex[P17FAKE_HEXBUF_SZ];

    while (s->rxlen > 0) {
        uint8_t opcode = s->rxbuf[0];
        int frame_len;
        uint16_t want, got;

        switch (opcode) {
        case 0x10:
            frame_len = 10;
            break;
        case 0x11:
        case 0x12:
            frame_len = 3;
            break;
        default:
            qemu_log_mask(LOG_UNIMP,
                          "p17fake: unrecognized opcode 0x%02x on UART4 "
                          "(not 0x10/0x11/0x12); %d byte(s) currently "
                          "buffered: %s -- discarding 1 byte to resync\n",
                          opcode, s->rxlen,
                          p17fake_hex(hex, sizeof(hex), s->rxbuf, s->rxlen));
            memmove(s->rxbuf, s->rxbuf + 1, --s->rxlen);
            continue;
        }

        if (s->rxlen < frame_len) {
            /*
             * Not logged -- QNX's write()s for a single frame routinely
             * arrive split across several 1-byte chr_write() calls, so
             * this would fire many times per frame with nothing new to
             * say; the eventual "received valid opcode" line below
             * already shows the complete, reassembled frame.
             */
            return; /* wait for the rest of this frame */
        }

        want = (uint16_t)(s->rxbuf[frame_len - 2] << 8) | s->rxbuf[frame_len - 1];
        got = p17fake_checksum(s->rxbuf, frame_len - 2);

        if (want != got) {
            /*
             * A checksum mismatch means the opcode byte we matched on
             * might not really be a frame start at all (e.g. a stray
             * byte ahead of the real frame -- the real captured UART4
             * log this model is based on has exactly one such leading
             * byte before its first real frame). Only ever resync 1 byte
             * at a time on failure, never assume frame_len was right.
             */
            qemu_log_mask(LOG_UNIMP,
                          "p17fake: byte 0x%02x looked like an opcode but "
                          "its would-be %d-byte frame's checksum doesn't "
                          "match (computed 0x%04x, frame trailer says "
                          "0x%04x); bytes received: %s -- discarding 1 "
                          "byte to resync\n",
                          opcode, frame_len, got, want,
                          p17fake_hex(hex, sizeof(hex), s->rxbuf, frame_len));
            memmove(s->rxbuf, s->rxbuf + 1, --s->rxlen);
            continue;
        }

#if P17FAKE_DEBUG
        qemu_log_mask(LOG_UNIMP,
                      "p17fake: received valid opcode 0x%02x frame: %s\n",
                      opcode, p17fake_hex(hex, sizeof(hex), s->rxbuf, frame_len));
#endif

        if (opcode == 0x10) {
            /*
             * SS_TSI's receive code for a 0x10 poll doesn't just wait
             * for the 11-byte reply -- it waits for 21 bytes total,
             * expecting its own 10-byte request echoed back too. This
             * chardev has no electrical loopback, so send the echo
             * explicitly: reply first, then the request exactly as
             * received (frame_len == 10 here).
             */
            uint8_t reply21[11 + 10];

            p17fake_build_reply10(s, reply21);
            memcpy(reply21 + 11, s->rxbuf, frame_len);
#if P17FAKE_DEBUG
            qemu_log_mask(LOG_UNIMP,
                          "p17fake: replying with %zu bytes: %s\n",
                          sizeof(reply21),
                          p17fake_hex(hex, sizeof(hex), reply21,
                                      sizeof(reply21)));
#endif
            p17fake_queue_reply(chr, reply21, sizeof(reply21));
        } else {
#if P17FAKE_DEBUG
            qemu_log_mask(LOG_UNIMP,
                          "p17fake: replying with %zu bytes: %s\n",
                          sizeof(p17fake_reply_11),
                          p17fake_hex(hex, sizeof(hex), p17fake_reply_11,
                                      sizeof(p17fake_reply_11)));
#endif
            p17fake_queue_reply(chr, p17fake_reply_11,
                                  sizeof(p17fake_reply_11));
        }

        memmove(s->rxbuf, s->rxbuf + frame_len, s->rxlen - frame_len);
        s->rxlen -= frame_len;
    }
}

static int p17fake_chr_write(Chardev *chr, const uint8_t *buf, int len)
{
    P17FakeChardev *s = P17FAKE_CHARDEV(chr);
    int n = len;

    if (!s->link_awake) {
        /* See p17fake_link_in()'s comment -- the real transceiver
         * wouldn't be receiving anything while off, so these bytes
         * never arrive at all, not even buffered. */
        qemu_log_mask(LOG_UNIMP,
                      "p17fake: link is off (GPIO183 high) -- ignoring "
                      "%d byte(s)\n", len);
        return len;
    }

    if (n > P17FAKE_RXBUF_MAX - s->rxlen) {
        n = P17FAKE_RXBUF_MAX - s->rxlen;
    }
    if (n <= 0) {
        qemu_log_mask(LOG_UNIMP,
                      "p17fake: rx buffer full, dropping %d bytes\n", len);
        return len;
    }
    memcpy(s->rxbuf + s->rxlen, buf, n);
    s->rxlen += n;

    p17fake_process(chr);

    return len;
}

static bool p17fake_chr_open(Chardev *chr, ChardevBackend *backend,
                               Error **errp)
{
    P17FakeChardev *s = P17FAKE_CHARDEV(chr);

    s->tx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, p17fake_tx_drain, chr);
    /*
     * Matches GPIO6 bit 23's real OMAP3 GPIO reset default (DATAOUT
     * resets to 0/low) before SS_TSI's init code ever drives it --
     * i.e. "awake" until proven otherwise, not a guess at the real
     * device's own power-on state.
     */
    s->link_awake = true;

    /* No real connection to wait for -- this endpoint is always "up". */
    qemu_chr_be_event(chr, CHR_EVENT_OPENED);
    return true;
}

static void p17fake_instance_finalize(Object *obj)
{
    P17FakeChardev *s = P17FAKE_CHARDEV(obj);

    if (s->tx_timer) {
        timer_free(s->tx_timer);
    }
}

static void char_p17fake_class_init(ObjectClass *oc, const void *data)
{
    ChardevClass *cc = CHARDEV_CLASS(oc);

    cc->internal = true;
    cc->chr_open = p17fake_chr_open;
    cc->chr_write = p17fake_chr_write;
}

static const TypeInfo char_p17fake_type_info = {
    .name = TYPE_CHARDEV_P17FAKE,
    .parent = TYPE_CHARDEV,
    .instance_size = sizeof(P17FakeChardev),
    .instance_finalize = p17fake_instance_finalize,
    .class_init = char_p17fake_class_init,
};

static void register_types(void)
{
    type_register_static(&char_p17fake_type_info);
}

type_init(register_types);

Chardev *p17fake_chr_new(const char *label)
{
    return qemu_chardev_new(label, TYPE_CHARDEV_P17FAKE, NULL, NULL,
                             &error_fatal);
}

/*
 * SS_TSI resets the real P17 module via a GPIO line after 30 failed/
 * missing replies in a row -- confirmed by decompiling SS_TSI's
 * FUN_00103f00 ("TSI_reset_display"/"Reset low"/"Reset High" strings)
 * and the two step functions that call it: GPIO2 (base 0x49050000)
 * bit 27, driven through the OE (0x34) and DATAOUT (0x3c) registers
 * via a bic/orr read-modify-write (confirmed from raw disassembly, not
 * just the decompile, since the two helper functions' set-vs-clear
 * roles were initially easy to get backwards).
 *
 * Polarity and sequence confirmed by the user's own independent
 * analysis (2026-12-05): the GPIO pin is driven high first (reset
 * asserted -- despite the "Reset low" log message; the log text
 * describes the external reset line's level after inversion, not the
 * GPIO pin itself), held for a timed interval, then driven low (reset
 * released). This handler still reacts to *either* edge rather than
 * just the asserting one -- a real reset pulse produces both anyway,
 * and resetting already-clear state on the release edge too is a
 * harmless no-op, so there's no need to special-case just one edge.
 *
 * A second, unrelated GPIO bit (GPIO6 bit 23, flat line 183) is the
 * display link's own wake/sleep control -- see p17fake_link_in()
 * below, not this reset line.
 */
static void p17fake_reset_in(void *opaque, int line, int level)
{
    Chardev *chr = opaque;
    P17FakeChardev *s = P17FAKE_CHARDEV(chr);

    if (s->rxlen == 0 && s->txoff >= s->txlen) {
        return; /* nothing outstanding -- quietly no-op */
    }

    qemu_log_mask(LOG_UNIMP,
                  "p17fake: reset line toggled (level=%d) -- dropping "
                  "%d outstanding rx byte(s) and %d/%d outstanding "
                  "reply byte(s)\n", level, s->rxlen, s->txoff, s->txlen);
    s->rxlen = 0;
    s->txlen = 0;
    s->txoff = 0;
    timer_del(s->tx_timer);
}

qemu_irq p17fake_chr_get_reset_irq(Chardev *chr)
{
    return qemu_allocate_irq(p17fake_reset_in, chr, 0);
}

/*
 * SS_TSI's own name for this line is "CAN wakeup" -- GPIO6 bit 23
 * (flat line 183), confirmed low = link awake, high = link off/asleep
 * (user's own analysis, 2026-12-05: driven low on link start/restart
 * after a 200ms wait, high when switching to a non-touch PWM-dimmed
 * display type or on certain IPC messages). The real transceiver this
 * almost certainly gates (the name suggests a CAN-type transceiver's
 * standby pin, carrying the UART bytes -- see the file header comment)
 * would stop actually receiving anything while off, not just stop
 * answering -- so this model drops incoming bytes outright while
 * !link_awake, in p17fake_chr_write(), rather than buffering them for
 * later. Not involved in the separate GPIO2-bit-27 reset line above.
 */
static void p17fake_link_in(void *opaque, int line, int level)
{
    Chardev *chr = opaque;
    P17FakeChardev *s = P17FAKE_CHARDEV(chr);
    bool awake = !level;

    if (awake != s->link_awake) {
        qemu_log_mask(LOG_UNIMP, "p17fake: display link %s\n",
                      awake ? "awake (GPIO183 low)" : "off (GPIO183 high)");
    }
    s->link_awake = awake;
}

qemu_irq p17fake_chr_get_link_irq(Chardev *chr)
{
    return qemu_allocate_irq(p17fake_link_in, chr, 0);
}

/*
 * Called by ccr.c's touch-input device (see its own comment for why
 * that's a separate object -- a Chardev isn't a DeviceState and can't
 * itself own a QemuInputHandlerState) on every input sync. x/y are
 * already scaled to 0-255 -- see p17fake_build_reply10()'s comment for
 * why that's the right range.
 */
void p17fake_chr_touch_event(Chardev *chr, bool down, uint8_t x, uint8_t y)
{
    P17FakeChardev *s = P17FAKE_CHARDEV(chr);

    if (down) {
        if (!s->touch_down) {
            s->press_unseen = true;
        }
        s->release_held = false;
        s->touch_down = true;
    } else if (s->touch_down && s->press_unseen && !getenv("CCR_P17_NOLATCH")) {
        s->release_held = true;          /* keep the press until a poll has seen it */
        return;                          /* and keep the press's X/Y */
    } else {
        s->touch_down = false;
    }
    s->touch_x = x;
    s->touch_y = y;
}
