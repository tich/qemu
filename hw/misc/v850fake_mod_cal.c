/*
 * v850fake module: CAL (calibration file) download service -- module
 * 0x11, dst key 0xa0, request opcode 0x62, reply opcode 0x63. Peer is
 * SS_V850_Proxy (src key 0xab). See this directory's v850fake.c for
 * the link/message framing this rides on.
 *
 * This module is modeled for OPCID
 * 0x62 only -- recovered 2026-12-06 by decompiling the real
 * SS_V850_Proxy binary (QNX/GM_Volt_22222221/fs0_extracted/
 * SS_V850_Proxy; see LOG.md). SS_V850_Proxy's own outbound sender
 * (FUN_00109d98, src hardcoded 0xab) uses dst=0xa0/msg=0x62 for two
 * purposes, distinguished by data[0], and *does* expect a genuine
 * wire type-1 reply (msg 0x63 = request's msg+1, not a link-level
 * ack -- it's module 0x11's own response message, same as any other
 * module's reply would be) -- confirmed by the real binary's inbound
 * dispatcher (FUN_00109e58/FUN_00109540), which only accepts replies
 * tagged 'c' (0x63):
 *
 *   data[0]=0x00  PowerManager wakeup notification (payload: just
 *                 [0x00]). Reply must carry exactly 67 bytes:
 *                   [0]    0x00 (echoed kind)
 *                   [1]    "force" flag (confirmed 2026-12-06, user's
 *                          own independent decompile of
 *                          FUN_001087bc/CalDataManager): non-zero
 *                          marks every one of the nine categories for
 *                          update unconditionally, skipping the
 *                          size/checksum comparison against any
 *                          already-existing `.cal_*.bin` file under
 *                          `$CALDATA_ROOT` (see [4-57] below). This
 *                          device sets it to 1 -- deliberately, not a
 *                          confirmed requirement -- since `/fs/rwdata`
 *                          now persists across boots in this
 *                          emulation (see STATUS.md), and forcing
 *                          keeps every boot's CAL exchange identical
 *                          regardless of whether a previous boot's
 *                          fabricated file made it to disk.
 *                   [2]    "window size" -- MUST be nonzero. Found the
 *                          hard way (2026-12-06, user's own review of
 *                          a live log): FUN_00104834 stores this byte
 *                          at obj+0x40, and FUN_0010794c later does
 *                          (chunk_count[i]-1)/window*window with it --
 *                          a zero here is a real SIGFPE (__div0) that
 *                          crashed SS_V850_Proxy once our seq-number
 *                          fix (see v850fake_arm_next_frame()) let it
 *                          actually start parsing this reply instead
 *                          of being stuck logging-only in state
 *                          obj+0x1c==1. Any value >= the largest
 *                          per-category chunk count (9 here) keeps
 *                          every category within one window; this
 *                          device uses 0x10. The same byte also sizes
 *                          FUN_00106324's receive-window allocation
 *                          (new[window * 0x7a] plus a same-sized flags
 *                          array), so it can't be left at 0 there
 *                          either.
 *                   [3]    unused/padding
 *                   [4-21] nine big-endian **uint16**: per-category
 *                          byte sizes of the nine real `.cal_*.bin`
 *                          files CalDataManager maintains under
 *                          `$CALDATA_ROOT` (confirmed 2026-12-06,
 *                          user's own independent decompile of
 *                          FUN_001087bc -- corrects this device's
 *                          earlier wrong guess that this field was
 *                          uint32). Real category order, also
 *                          confirmed the same way (was previously
 *                          this device's own alphabetical guess):
 *                          0=tuner, 1=audio, 2=equalization,
 *                          3=lighting, 4=system, 5=brand, 6=country,
 *                          7=button, 8=rvc -- see
 *                          v850fake_cal_categories[]. SS_V850_Proxy's
 *                          own read buffer for an existing file is
 *                          0x1080 (4224) bytes; a size above that is
 *                          presumably rejected, though that path was
 *                          not itself read.
 *                   [22-57] nine big-endian **uint32**: per-category
 *                          checksums (confirmed 2026-12-06 the same
 *                          way -- corrects this device's earlier
 *                          wrong guess that this field was uint16,
 *                          computed with this device's own unrelated
 *                          frame-checksum algorithm). Real algorithm
 *                          is FUN_0010496c: the arithmetic negation
 *                          (two's complement, not bitwise NOT) of the
 *                          sum of the file's own bytes read as
 *                          little-endian uint32 words, over exactly
 *                          `size & ~3` bytes (any trailing 1-3 bytes
 *                          are not included) -- see
 *                          v850fake_cal_file_checksum(). Only
 *                          consulted when comparing against an
 *                          already-existing file, which the force
 *                          flag above makes this device never
 *                          trigger -- computed correctly anyway, for
 *                          when/if that stops being true.
 *                   [58-66] nine bytes, one per category: the plain
 *                          chunk count for that category (confirmed
 *                          2026-12-06 by the user's own review of a
 *                          live log, correcting this device's earlier
 *                          "N+i" hypothesis below). SS_V850_Proxy's
 *                          FUN_00104734 completion check requires
 *                          this byte to equal (contiguous chunks
 *                          received + window_start) -- for a category
 *                          whose window never needs to advance past
 *                          0 (true here, since this device always
 *                          answers with exactly one chunk), that's
 *                          just "number of chunks this device will
 *                          send", so every entry here must be 1. A
 *                          category whose count byte claims more
 *                          chunks than are ever actually sent (this
 *                          device's original bug: it reused the
 *                          category index itself, i.e. "N+i", here)
 *                          leaves that category's transfer eternally
 *                          incomplete -- SS_V850_Proxy just re-sends
 *                          the same category's request forever,
 *                          exactly like module 0x11 being wholly
 *                          unmodeled would.
 *   data[0]=0x01  Per-category chunk request/reply, sent once
 *                 SS_V850_Proxy has decided (from the sizes above)
 *                 that a category has data; request payload is
 *                 [0x01, category_index+3, window_start] (the "+3" is
 *                 FUN_0010472c, undone on replies by its exact
 *                 inverse FUN_00104724, "-3" -- so a reply just
 *                 echoes request data[1] unchanged; this device
 *                 decodes the real category index back out of it to
 *                 pick which fake_data[] to send -- data[2] is NOT
 *                 the category index, despite this device's earlier
 *                 assumption that it was). `window_start` is which
 *                 chunk index the proxy is willing to accept next
 *                 (0 the first time; FUN_00104b84 rejects any reply
 *                 chunk index outside [window_start, window_start +
 *                 window_size)). Reply payload: [0]=0x01, [1]=echoed
 *                 data[1], [2]=chunk index (this device always echoes
 *                 the request's own window_start back unchanged,
 *                 since it only ever sends the one chunk the proxy
 *                 is currently waiting for), [3..]=up to 120 bytes of
 *                 actual data (storage slots are 0x7a=122 bytes each
 *                 in SS_V850_Proxy's FUN_00104b84, 1 byte for the
 *                 chunk index + up to 120 data bytes + 1 length
 *                 byte).
 *
 * This device fabricates small placeholder payloads for all nine
 * categories (see v850fake_cal_categories[]) rather than sending
 * all-zero sizes -- real CAL binaries aren't available to us. Each
 * category corresponds to a real file, `$CALDATA_ROOT/.cal_<name>.bin`
 * (with a `.cal_<name>.bak` backup slot), confirmed 2026-12-06 the
 * same way as the field layout above. Received chunks are stored as
 * raw opaque bytes (not parsed) and simply concatenated to build that
 * file -- confirmed not independently validated anywhere beyond the
 * plain chunk-count completion check (FUN_00104734) once a transfer is
 * in progress; the size/checksum fields above are consulted only on
 * the *next* boot's startup comparison, bypassed here by the force
 * flag. Once all nine categories complete, SS_V850_Proxy logs "CAL
 * GROUPS UPDATE COMPLETE" and creates the file named by the
 * `$CALDATA_UPDATE_FLAG` env var.
 *
 * **Verified via boot test (2026-12-06): all nine categories complete
 * in one request/reply cycle each, correct per-category content, zero
 * retries, zero crashes.** (Three real bugs -- a seq-number ordering
 * bug, a window-size-zero SIGFPE, and a chunk-count/category-index
 * mismatch -- had to be fixed first; see v850fake_arm_next_frame(),
 * V850FAKE_CAL_ACK_WINDOW_SIZE, and V850FAKE_CAL_ACK_COUNTS_OFF. Full
 * story in LOG.md's 2026-12-06 entries.)
 *
 */

#include "qemu/osdep.h"
#include "v850fake_priv.h"

/*
 * Module 0x11 / OPCID 0x62 -- see this file's header comment's
 * dedicated section for how all of these were recovered and what
 * they mean.
 */
enum {
    V850FAKE_MODULE_CAL = 0x11,         /* module id behind dst key 0xa0 */
    V850FAKE_CAL_OPCID = 0x62,          /* OPCID; reply is always +1 */
    V850FAKE_CAL_SUBOP_WAKEUP = 0x00,   /* data[0]: PowerManager wakeup */
    V850FAKE_CAL_SUBOP_GROUP = 0x01,    /* data[0]: per-category chunk */
};

/* Wakeup-ack (sub-op WAKEUP reply) payload layout -- offsets of each
 * field within the V850FAKE_CAL_ACK_LEN-byte payload. */
#define V850FAKE_CAL_ACK_FORCE_OFF  1   /* "force" flag -- see this file's
                                         * header comment */
#define V850FAKE_CAL_ACK_WINDOW_OFF 2   /* "window size" -- must be nonzero,
                                         * see this file's header comment */
#define V850FAKE_CAL_ACK_SIZES_OFF  4   /* 9 x be16 category sizes */
#define V850FAKE_CAL_ACK_CKSUM_OFF  22  /* 9 x be32 category checksums */
#define V850FAKE_CAL_ACK_COUNTS_OFF 58  /* 9 x plain chunk-count bytes */
#define V850FAKE_CAL_ACK_LEN        67  /* 4 + 9*2 + 9*4 + 9*1 */

/* Any value >= the largest per-category chunk count (9) keeps every
 * category within one window -- see this file's header comment. */
#define V850FAKE_CAL_ACK_WINDOW_SIZE 0x10

/* Per-category chunk reply: [0]=sub-op [1]=echoed tag [2]=chunk
 * index (this device always echoes back the request's window_start),
 * then up to this many bytes of fabricated data. */
#define V850FAKE_CAL_CHUNK_HDR_LEN   3
#define V850FAKE_CAL_CHUNK_MAX_DATA  120
#define V850FAKE_CAL_CHUNK_MAX_LEN \
    (V850FAKE_CAL_CHUNK_HDR_LEN + V850FAKE_CAL_CHUNK_MAX_DATA)

/* The request's data[1] tag is category_index + this (FUN_0010472c);
 * decode it back to get the category a GROUP request is actually
 * about -- see this file's header comment. */
#define V850FAKE_CAL_TAG_BIAS 3

/* Upper bound on a single category's fake_data[] below -- not a
 * protocol field, just a sanity cap for these hand-written strings. */
#define V850FAKE_CAL_FAKE_DATA_MAX 16

/*
 * Fabricated placeholder content for module 0x11's nine CAL
 * categories -- see this file's header comment's OPCID 0x62 section.
 * Real CAL binaries aren't available to this device; these are
 * short, recognizable stand-ins, not real calibration data. Category
 * order and real filename confirmed 2026-12-06 (user's own
 * independent decompile of FUN_001087bc/CalDataManager) -- corrects
 * this device's earlier alphabetical guess.
 */
struct V850FakeCalCategory {
    const char *name;      /* short name, used only in this device's
                             * own logging */
    const char *filename;  /* the real $CALDATA_ROOT/.cal_<x>.bin name,
                             * for reference only -- this device never
                             * touches a filesystem itself */
    const char *fake_data; /* sent verbatim, NUL terminator not included;
                             * must fit within V850FAKE_CAL_FAKE_DATA_MAX
                             * and V850FAKE_CAL_CHUNK_MAX_DATA bytes */
};

/*
 * TODO: these nine `fake_data` strings are placeholders, not real CAL
 * binary formats. SS_V850_Proxy itself only moves these bytes around
 * opaquely (see this file's header comment) -- it never parses them,
 * so it won't tell us what they should actually contain. The real
 * format of each `.cal_<x>.bin` has to come from whatever *consumes*
 * that file after SS_V850_Proxy writes it out.
 *
 * First hunting pass (2026-12-06), tuner only: the full 9-name
 * filename table (not just "tuner") turns up verbatim in several
 * `fs0_extracted` binaries beyond SS_V850_Proxy, so presence of the
 * table alone doesn't identify a real consumer -- it's evidently a
 * shared static helper linked wherever something touches *any*
 * category. The strongest lead found so far: `fs0_extracted/
 * elf_0x207d8400` (one of several binaries in that directory that
 * only have an address for a name -- recovered from `fs0.img` but
 * not resolved to a live path, see `investigations/
 * qnx-panasonic-emulation/LOG.md`'s "Went hunting for .cal_tuner.bin's
 * consumer" entry) contains the literal string "SS_SystemManager"
 * *alongside* named parameter constants "CALIBRATE_TUNER",
 * "CALIBRATE_AUDIO", "CALIBRATE_EQ", "CALIBRATE_LIGHTING",
 * "CALIBRATE_SYSTEMS" (5 of these 9 categories, by name) plus
 * `CALDATA_ROOT` and the full filename table -- consistent with
 * SS_SystemManager being the one process that actually opens/parses
 * these files and republishes named values over its own pub/sub
 * mechanism (`NPSERVICE_NS_NPS`, seen in a *different* candidate
 * binary that only *subscribes* to those same constant names without
 * the file table itself -- `elf_0x205e2c00`). **Not yet confirmed**:
 * Ghidra's static analysis didn't resolve a direct code
 * cross-reference to the ".cal_tuner.bin" string inside
 * `elf_0x207d8400` (likely PIE/indirect addressing) -- the actual
 * parse function and on-disk format are still unknown. Next step:
 * find that reference by other means (e.g. disassemble the ADR/LDR
 * pattern manually, or check nearby already-resolved strings for a
 * shared base register) rather than relying on Ghidra's automatic
 * xrefs. brand/country/button are unguessed; rvc is separately
 * already known to belong to SS_RVC (modeled elsewhere in this
 * project), independent of this table.
 */
static const struct V850FakeCalCategory v850fake_cal_categories[9] = {
    { "tuner",        ".cal_tuner.bin",        "FAKECAL:tuner" },
    { "audio",        ".cal_audio.bin",        "FAKECAL:audio" },
    { "equalization", ".cal_equalization.bin", "FAKECAL:eq" },
    { "lighting",     ".cal_lighting.bin",     "FAKECAL:lighting" },
    { "system",       ".cal_system.bin",       "FAKECAL:system" },
    { "brand",        ".cal_brand.bin",        "FAKECAL:brand" },
    { "country",      ".cal_country.bin",      "FAKECAL:country" },
    { "button",       ".cal_button.bin",       "FAKECAL:button" },
    { "rvc",          ".cal_rvc.bin",          "FAKECAL:rvc" },
};

/* Real checksum algorithm, FUN_0010496c (confirmed 2026-12-06, user's
 * own independent decompile): the arithmetic negation (two's
 * complement) of the sum of the buffer's own bytes read as
 * little-endian uint32 words, over exactly `len & ~3` bytes -- any
 * trailing 1-3 bytes are not included. Only consulted by
 * SS_V850_Proxy against an already-existing file, which this
 * device's force flag (see V850FAKE_CAL_ACK_FORCE_OFF) makes it never
 * do -- computed correctly anyway, for when/if that stops being
 * true. */
static uint32_t v850fake_cal_file_checksum(const char *data, uint8_t len)
{
    uint32_t sum = 0;
    uint8_t aligned = len & ~3;
    uint8_t i;

    for (i = 0; i < aligned; i += 4) {
        sum += (uint32_t)(uint8_t)data[i]
             | ((uint32_t)(uint8_t)data[i + 1] << 8)
             | ((uint32_t)(uint8_t)data[i + 2] << 16)
             | ((uint32_t)(uint8_t)data[i + 3] << 24);
    }
    return (uint32_t)(0 - sum);
}

/*
 * Builds the wakeup-ack payload (msg 0x63 data[], for a received msg
 * 0x62 data[0]=WAKEUP) -- see this file's header comment's OPCID
 * 0x62 section for the exact field layout. Every category's chunk
 * count is set to 1, matching the exactly one chunk this device ever
 * sends per category (see v850fake_build_cal_chunk_reply()) -- a
 * mismatch here (this device's earlier bug) leaves that category's
 * transfer permanently incomplete.
 */
static void v850fake_build_cal_wakeup_ack(uint8_t out[V850FAKE_CAL_ACK_LEN])
{
    size_t i;

    memset(out, 0, V850FAKE_CAL_ACK_LEN);
    out[0] = V850FAKE_CAL_SUBOP_WAKEUP;
    out[V850FAKE_CAL_ACK_FORCE_OFF] = 1;
    out[V850FAKE_CAL_ACK_WINDOW_OFF] = V850FAKE_CAL_ACK_WINDOW_SIZE;
    for (i = 0; i < ARRAY_SIZE(v850fake_cal_categories); i++) {
        const char *d = v850fake_cal_categories[i].fake_data;
        uint8_t len = (uint8_t)strlen(d);

        wr_be16(out + V850FAKE_CAL_ACK_SIZES_OFF + i * 2, len);
        wr_be32(out + V850FAKE_CAL_ACK_CKSUM_OFF + i * 4,
                v850fake_cal_file_checksum(d, len));
        out[V850FAKE_CAL_ACK_COUNTS_OFF + i] = 1;
    }
}

/*
 * Builds the single-chunk reply for a CAL-group request (msg 0x62
 * data[0]=GROUP) targeting category `category_idx` (0-8, decoded by
 * the caller from the request's data[1] tag, *not* its data[2] --
 * see this file's header comment). `echo_tag` is that same data[1],
 * echoed back unchanged. `window_start` is the request's data[2],
 * echoed back unchanged as this reply's chunk index, since this
 * device only ever sends the one chunk the proxy is currently
 * waiting for. Returns the reply length (V850FAKE_CAL_CHUNK_HDR_LEN +
 * payload length), or 0 if category_idx is out of range.
 */
static uint8_t v850fake_build_cal_chunk_reply(
    uint8_t category_idx, uint8_t echo_tag, uint8_t window_start,
    uint8_t out[V850FAKE_CAL_CHUNK_MAX_LEN])
{
    const char *d;
    uint8_t len;

    if (category_idx >= ARRAY_SIZE(v850fake_cal_categories)) {
        return 0;
    }
    d = v850fake_cal_categories[category_idx].fake_data;
    len = (uint8_t)strlen(d);

    out[0] = V850FAKE_CAL_SUBOP_GROUP;
    out[1] = echo_tag;
    out[2] = window_start;
    memcpy(out + V850FAKE_CAL_CHUNK_HDR_LEN, d, len);
    return V850FAKE_CAL_CHUNK_HDR_LEN + len;
}


static bool cal_on_msg(struct V850FakeState *s, const V850FakeModule *self,
                       const V850Msg *m)
{
    uint8_t sub_op;

    if (m->id != V850FAKE_CAL_OPCID || m->p3 < 1) {
        return false;
    }
    sub_op = m->data[0];

    if (sub_op == V850FAKE_CAL_SUBOP_WAKEUP) {
        uint8_t reply[V850FAKE_CAL_ACK_LEN];

        v850fake_build_cal_wakeup_ack(reply);
        v850fake_log(self, m,
                     "wakeup-notify, replying 0x%02x with fabricated CAL "
                     "metadata (real binaries not available)", m->id + 1);
        v850fake_reply(s, self, m, m->id + 1, reply, sizeof(reply));
    } else if (sub_op == V850FAKE_CAL_SUBOP_GROUP &&
               m->p3 >= V850FAKE_CAL_CHUNK_HDR_LEN) {
        uint8_t echo_tag = m->data[1];
        uint8_t window_start = m->data[2];
        uint8_t category_idx = (uint8_t)(echo_tag - V850FAKE_CAL_TAG_BIAS);
        uint8_t reply[V850FAKE_CAL_CHUNK_MAX_LEN];
        uint8_t reply_len = v850fake_build_cal_chunk_reply(
            category_idx, echo_tag, window_start, reply);

        if (reply_len) {
            v850fake_log(self, m,
                         "CAL-group %u request (window_start=%u), replying "
                         "0x%02x with fabricated chunk (%s)",
                         category_idx, window_start, m->id + 1,
                         v850fake_cal_categories[category_idx].name);
            v850fake_reply(s, self, m, m->id + 1, reply, reply_len);
        } else {
            v850fake_log(self, m,
                         "CAL-group request, category_idx=%u out of range, "
                         "no reply sent", category_idx);
        }
    } else {
        v850fake_log(self, m, "unrecognized sub-op 0x%02x, no reply sent",
                     sub_op);
    }
    return true;
}

const V850FakeModule v850fake_mod_cal = {
    .name = "CAL",
    .dst_key = 0xa0,
    .module_id = V850FAKE_MODULE_CAL,
    .p3_is_total = false, /* CAL messages: P[3] = data length */
    .on_msg = cal_on_msg,
};
