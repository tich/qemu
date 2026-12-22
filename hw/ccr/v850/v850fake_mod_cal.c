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
 *                          0 (true for every one of these nine
 *                          categories, even now that each sends its
 *                          real byte count chunked at 120 bytes/chunk
 *                          -- the largest, tuner at 1611 bytes, is
 *                          still only 14 chunks, under the window
 *                          size of 16), that's just "number of chunks
 *                          this device will send", now computed per
 *                          category from its real size rather than
 *                          hardcoded to 1 (see
 *                          v850fake_build_cal_wakeup_ack()). A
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
 *                 pick which category's real struct instance to send -- data[2] is NOT
 *                 the category index, despite this device's earlier
 *                 assumption that it was). `window_start` is which
 *                 chunk index the proxy is willing to accept next
 *                 (0 the first time; FUN_00104b84 rejects any reply
 *                 chunk index outside [window_start, window_start +
 *                 window_size)). Reply payload: [0]=0x01, [1]=echoed
 *                 data[1], [2]=chunk index (this device always echoes
 *                 the request's own window_start back unchanged,
 *                 using it directly as the chunk index -- the reply
 *                 sends exactly the 120-byte-or-shorter slice of that
 *                 category's real struct data the proxy is currently
 *                 waiting for, see v850fake_build_cal_chunk_reply()),
 *                 [3..]=up to 120 bytes of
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
 * story in LOG.md's 2026-12-06 entries.) **That test predates sending
 * real per-category struct data (2026-12-07) -- multi-chunk categories
 * (everything except brand/country/button/rvc, which are still a
 * single 14-byte chunk) are new, untested code; see STATUS.md for
 * whether this has been re-verified yet.**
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
#define V850FAKE_CAL_ACK_CKSUM_OFF  4   /* 9 x be32 category checksums --
                                         * checksums before sizes, confirmed
                                         * against the real proxy's parser
                                         * (FUN_00104834), 2026-12-07 */
#define V850FAKE_CAL_ACK_SIZES_OFF  40  /* 9 x be16 category sizes */
#define V850FAKE_CAL_ACK_COUNTS_OFF 58  /* 9 x plain chunk-count bytes */
#define V850FAKE_CAL_ACK_LEN        67  /* 4 + 9*4 + 9*2 + 9*1 */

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

/*
 * Fabricated placeholder content for module 0x11's nine CAL
 * categories -- see this file's header comment's OPCID 0x62 section.
 * Real CAL binaries aren't available to this device; these are
 * short, recognizable stand-ins, not real calibration data. Category
 * order and real filename confirmed 2026-12-06 (user's own
 * independent decompile of FUN_001087bc/CalDataManager) -- corrects
 * this device's earlier alphabetical guess.
 */
/*
 * Per-category layout structs, one per `.cal_<x>.bin` file, built
 * directly from the schema table in `reference/cal_properties.md`,
 * and now **instantiated and wired into the real reply path**
 * (2026-12-07) -- `v850fake_cal_categories[]` below points at these
 * instances' real bytes/size instead of the old short placeholder
 * strings, and the GROUP chunk reply genuinely slices them into
 * multiple 120-byte chunks where they don't fit in one (see
 * `v850fake_build_cal_chunk_reply()`). Every instance is
 * zero-initialized except each category's own `CALIBRATE_<X>` header
 * field, set to `{1, 0}` -- **a guess, not confirmed**: byte 0 = 1 is
 * read as a plausible "calibration present/valid" marker given the
 * name, byte 1 is the still-unexplained always-skipped byte noted
 * when this field's real 2-byte width was first worked out (see
 * LOG.md's "Added per-file layout structs..." entry). Every other
 * field is left zero, which is simply "unknown" -- not a claim that
 * zero is the real calibrated value, just the most honest default
 * when we have no real engineering data for a tuning parameter.
 * **Not yet re-verified by boot test** -- see STATUS.md.
 *
 * Field sizing is **empirical**, not derived from `type_code`
 * directly: each field's size is the real on-disk gap to the next
 * known field (next_offset - this_offset), which is the only ground
 * truth we have. Observation worth recording here: for `type_code`
 * values >= 2, this empirical size matches `type_code` itself almost
 * exactly (e.g. `type_code=108` -> a 108-byte field, `type_code=7`/
 * `=14` -> 7 or 14-byte fields) -- suggesting `type_code` may just
 * *be* the field's byte length for composite/wide fields. `type_code
 * =1` fields don't follow this (empirically 1-4 bytes each, not a
 * fixed width), so for those the type_code tells us nothing and only
 * the measured gap is trustworthy. This refines, and may supersede,
 * the earlier `FUN_00109a30` 8-entry-table theory above -- that
 * table's existence is real (directly read: 2,4,1,1,2,4,4,8 for
 * type_code 1-8) but whether/how it's actually used by this read path
 * is now in question; not re-resolved as of this writing.
 *
 * The last field in each category's confirmed range is exactly that
 * -- where our knowledge currently ends, not where the real file
 * ends (category 4/system in particular is known to continue well
 * past its last confirmed field here; see cal_properties.md). Gaps
 * between the 14-byte header and the first field, and any byte not
 * accounted for by a reserved/empty id, are not separately called
 * out -- the generated field sizes already absorb them.
 */

/* category 0 (tuner) -- 469 confirmed fields of this category's real schema entries; see reference/cal_properties.md */
struct V850FakeCalTunerData {
    uint8_t header[14];        /* offset 0-13, contents unconfirmed */
    uint8_t calibrate_tuner[2];     /* id=0 off=14 type=1 CALIBRATE_TUNER */
    uint8_t am_range;                /* id=1 off=16 type=1 AM_RANGE */
    uint8_t fm_range;                /* id=2 off=17 type=1 FM_RANGE */
    uint8_t am_step;                 /* id=3 off=18 type=1 AM_STEP */
    uint8_t fm_step;                 /* id=4 off=19 type=1 FM_STEP */
    uint8_t am_seek;                 /* id=5 off=20 type=1 AM_SEEK */
    uint8_t fm_seek;                 /* id=6 off=21 type=1 FM_SEEK */
    uint8_t fm_seekc_high_level;     /* id=7 off=22 type=1 FM_SEEKC_HIGH_LEVEL */
    uint8_t fm_seekc_low_level;      /* id=8 off=23 type=1 FM_SEEKC_LOW_LEVEL */
    uint8_t am_seekc_high_level;     /* id=9 off=24 type=1 AM_SEEKC_HIGH_LEVEL */
    uint8_t am_seekc_low_level;      /* id=10 off=25 type=1 AM_SEEKC_LOW_LEVEL */
    uint8_t am_autostore;            /* id=11 off=26 type=1 AM_AUTOSTORE */
    uint8_t fm_autostore;            /* id=12 off=27 type=1 FM_AUTOSTORE */
    uint8_t am_autoc_level;          /* id=13 off=28 type=1 AM_AUTOC_LEVEL */
    uint8_t fm_autoc_nonrds_level;   /* id=14 off=29 type=1 FM_AUTOC_NONRDS_LEVEL */
    uint8_t fm_autoc_rds_level;      /* id=15 off=30 type=1 FM_AUTOC_RDS_LEVEL */
    uint8_t fm_seperation;           /* id=16 off=31 type=1 FM_SEPERATION */
    uint8_t fm_limiting;             /* id=17 off=32 type=1 FM_LIMITING */
    uint8_t fm_multipath;            /* id=18 off=33 type=1 FM_MULTIPATH */
    uint8_t fm_high_cut;             /* id=19 off=34 type=1 FM_HIGH_CUT */
    uint8_t am_softmute;             /* id=20 off=35 type=1 AM_SOFTMUTE */
    uint8_t fm_softmute;             /* id=21 off=36 type=1 FM_SOFTMUTE */
    uint8_t fm_nonrds[3];           /* id=22 off=37 type=1 FM_NONRDS */
    uint8_t tuner_presets[108];       /* id=23 off=40 type=108 TUNER_PRESETS */
    uint8_t recall_preset;           /* id=24 off=148 type=1 RECALL_PRESET */
    uint8_t bandwidth_cntl;          /* id=25 off=149 type=1 BANDWIDTH_CNTL */
    uint8_t fm_mem_scan_lvl;         /* id=26 off=150 type=1 FM_MEM_SCAN_LVL */
    uint8_t tp_seek_lvl;             /* id=27 off=151 type=1 TP_SEEK_LVL */
    uint8_t fm_nonrds_lvl;           /* id=28 off=152 type=1 FM_NONRDS_LVL */
    uint8_t fm_autost_rds_acc_lvl;   /* id=29 off=153 type=1 FM_AUTOST_RDS_ACC_LVL */
    uint8_t fm_autost_nonrds_acc_lvl; /* id=30 off=154 type=1 FM_AUTOST_NONRDS_ACC_LVL */
    uint8_t fm_eon_ta;               /* id=31 off=155 type=1 FM_EON_TA */
    uint8_t eontahold;               /* id=32 off=156 type=1 EONTAHOLD */
    uint8_t tp_lost_hold_time;       /* id=33 off=157 type=1 TP_LOST_HOLD_TIME */
    uint8_t mult_sens;               /* id=34 off=158 type=1 MULT_SENS */
    uint8_t noise_sens;              /* id=35 off=159 type=1 NOISE_SENS */
    uint8_t fld_stren_sens;          /* id=36 off=160 type=1 FLD_STREN_SENS */
    uint8_t tunn_rec_sens;           /* id=37 off=161 type=1 TUNN_REC_SENS */
    uint8_t af_fld_stren_sens;       /* id=38 off=162 type=1 AF_FLD_STREN_SENS */
    uint8_t af_qlty;                 /* id=39 off=163 type=1 AF_QLTY */
    uint8_t min_af_qlty;             /* id=40 off=164 type=1 MIN_AF_QLTY */
    uint8_t min_af_fldsten_lvl;      /* id=41 off=165 type=1 MIN_AF_FLDSTEN_LVL */
    uint8_t reg_qlty_cnt;            /* id=42 off=166 type=1 REG_QLTY_CNT */
    uint8_t last_lead_cnt;           /* id=43 off=167 type=1 LAST_LEAD_CNT */
    uint8_t af_chg_mute_lvl;         /* id=44 off=168 type=1 AF_CHG_MUTE_LVL */
    uint8_t af_chg_mute_qlty;        /* id=45 off=169 type=1 AF_CHG_MUTE_QLTY */
    uint8_t fm_mem_lvl;              /* id=46 off=170 type=1 FM_MEM_LVL */
    uint8_t pi_step_lvl;             /* id=47 off=171 type=1 PI_STEP_LVL */
    uint8_t sensbest;                /* id=48 off=172 type=1 SENSBEST */
    uint8_t rds_lvl;                 /* id=49 off=173 type=1 RDS_LVL */
    uint8_t mpmeasth;                /* id=50 off=174 type=1 MPMEASTH */
    uint8_t mfmpint;                 /* id=51 off=175 type=1 MFMPINT */
    uint8_t pafield;                 /* id=52 off=176 type=1 PAFIELD */
    uint8_t dist_threshold;          /* id=53 off=177 type=1 DIST_THRESHOLD */
    uint8_t maxaf;                   /* id=54 off=178 type=1 MAXAF */
    uint8_t pactrl;                  /* id=55 off=179 type=1 PACTRL */
    uint8_t fmnoise;                 /* id=56 off=180 type=1 FMNOISE */
    uint8_t amnoise;                 /* id=57 off=181 type=1 AMNOISE */
    uint8_t afctrl;                  /* id=58 off=182 type=1 AFCTRL */
    uint8_t mplevel2;                /* id=59 off=183 type=1 MPLEVEL2 */
    uint8_t mp_verybad;              /* id=60 off=184 type=1 MP_VERYBAD */
    uint8_t mp_medium;               /* id=61 off=185 type=1 MP_MEDIUM */
    uint8_t hiddenseak;              /* id=62 off=186 type=1 HIDDENSEAK */
    uint8_t deviation_threshold_for_neighbour_channel; /* id=63 off=187 type=1 DEVIATION_THRESHOLD_FOR_NEIGHBOUR_CHANNEL */
    uint8_t bandwidth_ll;            /* id=64 off=188 type=1 BANDWIDTH_LL */
    uint8_t bandwidth_ul;            /* id=65 off=189 type=1 BANDWIDTH_UL */
    uint8_t ta_user_neutral_pos;     /* id=66 off=190 type=1 TA_USER_NEUTRAL_POS */
    uint8_t ta_user_offset;          /* id=67 off=191 type=1 TA_USER_OFFSET */
    uint8_t ta_offset;               /* id=68 off=192 type=1 TA_OFFSET */
    uint8_t rqi_enable;              /* id=69 off=193 type=1 RQI_ENABLE */
    uint8_t rqi_level_1_am;          /* id=70 off=194 type=1 RQI_LEVEL_1_AM */
    uint8_t rqi_level_2_am;          /* id=71 off=195 type=1 RQI_LEVEL_2_AM */
    uint8_t rqi_level_3_am;          /* id=72 off=196 type=1 RQI_LEVEL_3_AM */
    uint8_t rqi_level_4_am;          /* id=73 off=197 type=1 RQI_LEVEL_4_AM */
    uint8_t rqi_level_5_am;          /* id=74 off=198 type=1 RQI_LEVEL_5_AM */
    uint8_t rqi_hyst_am;             /* id=75 off=199 type=1 RQI_HYST_AM */
    uint8_t rqi_level_1_fm;          /* id=76 off=200 type=1 RQI_LEVEL_1_FM */
    uint8_t rqi_level_2_fm;          /* id=77 off=201 type=1 RQI_LEVEL_2_FM */
    uint8_t rqi_level_3_fm;          /* id=78 off=202 type=1 RQI_LEVEL_3_FM */
    uint8_t rqi_level_4_fm;          /* id=79 off=203 type=1 RQI_LEVEL_4_FM */
    uint8_t rqi_level_5_fm;          /* id=80 off=204 type=1 RQI_LEVEL_5_FM */
    uint8_t rqi_hyst_fm;             /* id=81 off=205 type=1 RQI_HYST_FM */
    uint8_t rqi_time_damping;        /* id=82 off=206 type=1 RQI_TIME_DAMPING */
    uint8_t rqi_signal_smooth_time;  /* id=83 off=207 type=1 RQI_SIGNAL_SMOOTH_TIME */
    uint8_t rds_config;              /* id=84 off=208 type=1 RDS_CONFIG */
    uint8_t fm_qual_cal[243];         /* id=85 off=209 type=240 FM_QUAL_CAL */
    uint8_t rad_timer_cal_muteoff_rad[4]; /* id=86 off=452 type=1 RAD_TIMER_CAL_MUTEOFF_RAD */
    uint8_t ph01;                    /* id=87 off=456 type=1 PH01 */
    uint8_t ph02[3];                /* id=88 off=457 type=1 PH02 */
    uint8_t rad_timer_cal_muteoff_sw[4]; /* id=89 off=460 type=1 RAD_TIMER_CAL_MUTEOFF_SW */
    uint8_t ph03;                    /* id=90 off=464 type=1 PH03 */
    uint8_t ph04[3];                /* id=91 off=465 type=1 PH04 */
    uint8_t rad_timer_cal_pty_seek[4]; /* id=92 off=468 type=1 RAD_TIMER_CAL_PTY_SEEK */
    uint8_t ph05;                    /* id=93 off=472 type=1 PH05 */
    uint8_t ph06[3];                /* id=94 off=473 type=1 PH06 */
    uint8_t rad_timer_cal_setmode_cd[4]; /* id=95 off=476 type=1 RAD_TIMER_CAL_SETMODE_CD */
    uint8_t ph07;                    /* id=96 off=480 type=1 PH07 */
    uint8_t ph08[3];                /* id=97 off=481 type=1 PH08 */
    uint8_t rad_timer_cal_ps_normal[4]; /* id=98 off=484 type=1 RAD_TIMER_CAL_PS_NORMAL */
    uint8_t ph09;                    /* id=99 off=488 type=1 PH09 */
    uint8_t ph10[3];                /* id=100 off=489 type=1 PH10 */
    uint8_t rad_timer_cal_dab_fm_link[4]; /* id=101 off=492 type=1 RAD_TIMER_CAL_DAB_FM_LINK */
    uint8_t ph11;                    /* id=102 off=496 type=1 PH11 */
    uint8_t ph12[3];                /* id=103 off=497 type=1 PH12 */
    uint8_t rad_timer_cal_pi_fm_bgautostore[4]; /* id=104 off=500 type=1 RAD_TIMER_CAL_PI_FM_BGAUTOSTORE */
    uint8_t ph13;                    /* id=105 off=504 type=1 PH13 */
    uint8_t ph14[3];                /* id=106 off=505 type=1 PH14 */
    uint8_t rad_timer_cal_ps_fm_bgautostore[4]; /* id=107 off=508 type=1 RAD_TIMER_CAL_PS_FM_BGAUTOSTORE */
    uint8_t ph15;                    /* id=108 off=512 type=1 PH15 */
    uint8_t ph16[3];                /* id=109 off=513 type=1 PH16 */
    uint8_t rad_timer_cal_updatestationlist[4]; /* id=110 off=516 type=1 RAD_TIMER_CAL_UPDATESTATIONLIST */
    uint8_t ph17;                    /* id=111 off=520 type=1 PH17 */
    uint8_t ph18[3];                /* id=112 off=521 type=1 PH18 */
    uint8_t rad_timer_cal_ps_ta[4]; /* id=113 off=524 type=1 RAD_TIMER_CAL_PS_TA */
    uint8_t ph19;                    /* id=114 off=528 type=1 PH19 */
    uint8_t ph20[3];                /* id=115 off=529 type=1 PH20 */
    uint8_t rad_timer_cal_taprhbt_user[4]; /* id=116 off=532 type=1 RAD_TIMER_CAL_TAPRHBT_USER */
    uint8_t ph21;                    /* id=117 off=536 type=1 PH21 */
    uint8_t ph22[3];                /* id=118 off=537 type=1 PH22 */
    uint8_t rad_timer_cal_taprhbt_rcvqual[4]; /* id=119 off=540 type=1 RAD_TIMER_CAL_TAPRHBT_RCVQUAL */
    uint8_t ph23;                    /* id=120 off=544 type=1 PH23 */
    uint8_t ph24[3];                /* id=121 off=545 type=1 PH24 */
    uint8_t rad_timer_cal_pi_fm_bgseek[4]; /* id=122 off=548 type=1 RAD_TIMER_CAL_PI_FM_BGSEEK */
    uint8_t ph25;                    /* id=123 off=552 type=1 PH25 */
    uint8_t ph26[3];                /* id=124 off=553 type=1 PH26 */
    uint8_t rad_timer_cal_pi_preset[4]; /* id=125 off=556 type=1 RAD_TIMER_CAL_PI_PRESET */
    uint8_t ph27;                    /* id=126 off=560 type=1 PH27 */
    uint8_t ph28[3];                /* id=127 off=561 type=1 PH28 */
    uint8_t rad_timer_cal_set_regauto[4]; /* id=128 off=564 type=1 RAD_TIMER_CAL_SET_REGAUTO */
    uint8_t ph29;                    /* id=129 off=568 type=1 PH29 */
    uint8_t ph30[3];                /* id=130 off=569 type=1 PH30 */
    uint8_t rad_timer_cal_start_tpseek[4]; /* id=131 off=572 type=1 RAD_TIMER_CAL_START_TPSEEK */
    uint8_t ph31;                    /* id=132 off=576 type=1 PH31 */
    uint8_t ph32[3];                /* id=133 off=577 type=1 PH32 */
    uint8_t rad_timer_cal_start_tpseek_short[4]; /* id=134 off=580 type=1 RAD_TIMER_CAL_START_TPSEEK_SHORT */
    uint8_t ph33;                    /* id=135 off=584 type=1 PH33 */
    uint8_t ph34[3];                /* id=136 off=585 type=1 PH34 */
    uint8_t rad_timer_cal_execute_skip[4]; /* id=137 off=588 type=1 RAD_TIMER_CAL_EXECUTE_SKIP */
    uint8_t ph35;                    /* id=138 off=592 type=1 PH35 */
    uint8_t ph36[3];                /* id=139 off=593 type=1 PH36 */
    uint8_t rad_timer_cal_dab_fm_link_background_monitor[4]; /* id=140 off=596 type=1 RAD_TIMER_CAL_DAB_FM_LINK_BACKGROUND_MONITOR */
    uint8_t ph37;                    /* id=141 off=600 type=1 PH37 */
    uint8_t ph38[3];                /* id=142 off=601 type=1 PH38 */
    uint8_t rad_timer_cal_two_min_cancel_flm_update[4]; /* id=143 off=604 type=1 RAD_TIMER_CAL_TWO_MIN_CANCEL_FLM_UPDATE */
    uint8_t ph39;                    /* id=144 off=608 type=1 PH39 */
    uint8_t ph40[3];                /* id=145 off=609 type=1 PH40 */
    uint8_t rad_timer_cal_forty_five_sec_cancel_flm_update[4]; /* id=146 off=612 type=1 RAD_TIMER_CAL_FORTY_FIVE_SEC_CANCEL_FLM_UPDATE */
    uint8_t ph41;                    /* id=147 off=616 type=1 PH41 */
    uint8_t ph42[3];                /* id=148 off=617 type=1 PH42 */
    uint8_t rad_timer_cal_phtm_pwr_enable_wait_500ms[4]; /* id=149 off=620 type=1 RAD_TIMER_CAL_PHTM_PWR_ENABLE_WAIT_500MS */
    uint8_t ph43;                    /* id=150 off=624 type=1 PH43 */
    uint8_t ph44[3];                /* id=151 off=625 type=1 PH44 */
    uint8_t rad_timer_cal_phtm_pwr_sense_wait_40ms[4]; /* id=152 off=628 type=1 RAD_TIMER_CAL_PHTM_PWR_SENSE_WAIT_40MS */
    uint8_t ph45;                    /* id=153 off=632 type=1 PH45 */
    uint8_t ph46[3];                /* id=154 off=633 type=1 PH46 */
    uint8_t rad_timer_cal_phtm_pwr_sense_debounce_10ms[4]; /* id=155 off=636 type=1 RAD_TIMER_CAL_PHTM_PWR_SENSE_DEBOUNCE_10MS */
    uint8_t ph47;                    /* id=156 off=640 type=1 PH47 */
    uint8_t ph48[3];                /* id=157 off=641 type=1 PH48 */
    uint8_t rad_timer_cal_phtm_pwr_sense_debounce_15ms[4]; /* id=158 off=644 type=1 RAD_TIMER_CAL_PHTM_PWR_SENSE_DEBOUNCE_15MS */
    uint8_t ph49;                    /* id=159 off=648 type=1 PH49 */
    uint8_t ph50[3];                /* id=160 off=649 type=1 PH50 */
    uint8_t rad_timer_cal_phtm_pwr_sense_debounce_5000ms[4]; /* id=161 off=652 type=1 RAD_TIMER_CAL_PHTM_PWR_SENSE_DEBOUNCE_5000MS */
    uint8_t ph51;                    /* id=162 off=656 type=1 PH51 */
    uint8_t ph52[3];                /* id=163 off=657 type=1 PH52 */
    uint8_t rad_timer_cal_pipsn_pswait_5000ms[4]; /* id=164 off=660 type=1 RAD_TIMER_CAL_PIPSN_PSWAIT_5000MS */
    uint8_t ph53;                    /* id=165 off=664 type=1 PH53 */
    uint8_t ph54[3];                /* id=166 off=665 type=1 PH54 */
    uint8_t rad_timer_cal_seek_fmdx_threshold[4]; /* id=167 off=668 type=1 RAD_TIMER_CAL_SEEK_FMDX_THRESHOLD */
    uint8_t ph55;                    /* id=168 off=672 type=1 PH55 */
    uint8_t ph56[3];                /* id=169 off=673 type=1 PH56 */
    uint8_t rad_timer_cal_seek_amdx_threshold[4]; /* id=170 off=676 type=1 RAD_TIMER_CAL_SEEK_AMDX_THRESHOLD */
    uint8_t ph57;                    /* id=171 off=680 type=1 PH57 */
    uint8_t ph58;                    /* id=172 off=681 type=1 PH58 */
    uint8_t fm_num_strong;           /* id=173 off=682 type=1 FM_NUM_STRONG */
    uint8_t pause_af_switch;         /* id=174 off=683 type=1 PAUSE_AF_SWITCH */
    uint8_t rad_timer_cal_fm_stationlist_background_update[4]; /* id=175 off=684 type=1 RAD_TIMER_CAL_FM_STATIONLIST_BACKGROUND_UPDATE */
    uint8_t rad_timer_cal_manual_tune[4]; /* id=176 off=688 type=1 RAD_TIMER_CAL_MANUAL_TUNE */
    uint8_t rad_timer_cal_seekspeed_am[4]; /* id=177 off=692 type=1 RAD_TIMER_CAL_SEEKSPEED_AM */
    uint8_t rad_timer_cal_seekspeed_fm[4]; /* id=178 off=696 type=1 RAD_TIMER_CAL_SEEKSPEED_FM */
    uint8_t tp_qual;                 /* id=179 off=700 type=1 TP_QUAL */
    uint8_t quality;                 /* id=180 off=701 type=1 QUALITY */
    uint8_t tunnel_rec_qual;         /* id=181 off=702 type=1 TUNNEL_REC_QUAL */
    uint8_t mp_level0;               /* id=182 off=703 type=1 MP_LEVEL0 */
    uint8_t mp_level1;               /* id=183 off=704 type=1 MP_LEVEL1 */
    uint8_t mp_level2;               /* id=184 off=705 type=1 MP_LEVEL2 */
    uint8_t mp_level3;               /* id=185 off=706 type=1 MP_LEVEL3 */
    uint8_t adj_level0;              /* id=186 off=707 type=1 ADJ_LEVEL0 */
    uint8_t adj_level1;              /* id=187 off=708 type=1 ADJ_LEVEL1 */
    uint8_t adj_level2;              /* id=188 off=709 type=1 ADJ_LEVEL2 */
    uint8_t adj_level3;              /* id=189 off=710 type=1 ADJ_LEVEL3 */
    uint8_t antenna_type;            /* id=190 off=711 type=1 ANTENNA_TYPE */
    uint8_t phantom_power_on;        /* id=191 off=712 type=1 PHANTOM_POWER_ON */
    uint8_t v_trip_d2a_value_msb;    /* id=192 off=713 type=1 V_TRIP_D2A_VALUE_MSB */
    uint8_t v_trip_d2a_value_lsb;    /* id=193 off=714 type=1 V_TRIP_D2A_VALUE_LSB */
    uint8_t v_trip_d2a_offset;       /* id=194 off=715 type=1 V_TRIP_D2A_OFFSET */
    uint8_t af_update_qual_level;    /* id=195 off=716 type=1 AF_UPDATE_QUAL_LEVEL */
    uint8_t af_update_qual_levellow; /* id=196 off=717 type=1 AF_UPDATE_QUAL_LEVELLOW */
    uint8_t tunnel_af_check_quality_threshold; /* id=197 off=718 type=1 TUNNEL_AF_CHECK_QUALITY_THRESHOLD */
    uint8_t tunnel_af_check_fs_diff_threshold; /* id=198 off=719 type=1 TUNNEL_AF_CHECK_FS_DIFF_THRESHOLD */
    uint8_t af_search_try_again_wait; /* id=199 off=720 type=1 AF_SEARCH_TRY_AGAIN_WAIT */
    uint8_t af_search_start_af_count_max; /* id=200 off=721 type=1 AF_SEARCH_START_AF_COUNT_MAX */
    uint8_t af_check_interval_q_level1; /* id=201 off=722 type=1 AF_CHECK_INTERVAL_Q_LEVEL1 */
    uint8_t randomize_inteval_q_level1; /* id=202 off=723 type=1 RANDOMIZE_INTEVAL_Q_LEVEL1 */
    uint8_t only_q_check_q_level1;   /* id=203 off=724 type=1 ONLY_Q_CHECK_Q_LEVEL1 */
    uint8_t pause_q_chk_q_level1;    /* id=204 off=725 type=1 PAUSE_Q_CHK_Q_LEVEL1 */
    uint8_t af_check_interval_q_level2; /* id=205 off=726 type=1 AF_CHECK_INTERVAL_Q_LEVEL2 */
    uint8_t randomize_inteval_q_level2; /* id=206 off=727 type=1 RANDOMIZE_INTEVAL_Q_LEVEL2 */
    uint8_t only_q_check_q_level2;   /* id=207 off=728 type=1 ONLY_Q_CHECK_Q_LEVEL2 */
    uint8_t pause_q_chk_q_level2;    /* id=208 off=729 type=1 PAUSE_Q_CHK_Q_LEVEL2 */
    uint8_t af_check_interval_q_level3; /* id=209 off=730 type=1 AF_CHECK_INTERVAL_Q_LEVEL3 */
    uint8_t randomize_inteval_q_level3; /* id=210 off=731 type=1 RANDOMIZE_INTEVAL_Q_LEVEL3 */
    uint8_t only_q_check_q_level3;   /* id=211 off=732 type=1 ONLY_Q_CHECK_Q_LEVEL3 */
    uint8_t pause_q_chk_q_level3;    /* id=212 off=733 type=1 PAUSE_Q_CHK_Q_LEVEL3 */
    uint8_t af_check_interval_q_level4; /* id=213 off=734 type=1 AF_CHECK_INTERVAL_Q_LEVEL4 */
    uint8_t randomize_inteval_q_level4; /* id=214 off=735 type=1 RANDOMIZE_INTEVAL_Q_LEVEL4 */
    uint8_t only_q_check_q_level4;   /* id=215 off=736 type=1 ONLY_Q_CHECK_Q_LEVEL4 */
    uint8_t pause_q_chk_q_level4;    /* id=216 off=737 type=1 PAUSE_Q_CHK_Q_LEVEL4 */
    uint8_t af_check_interval_q_level5; /* id=217 off=738 type=1 AF_CHECK_INTERVAL_Q_LEVEL5 */
    uint8_t randomize_inteval_q_level5; /* id=218 off=739 type=1 RANDOMIZE_INTEVAL_Q_LEVEL5 */
    uint8_t only_q_check_q_level5;   /* id=219 off=740 type=1 ONLY_Q_CHECK_Q_LEVEL5 */
    uint8_t pause_q_chk_q_leve5;     /* id=220 off=741 type=1 PAUSE_Q_CHK_Q_LEVE5 */
    uint8_t af_check_interval_q_level6; /* id=221 off=742 type=1 AF_CHECK_INTERVAL_Q_LEVEL6 */
    uint8_t randomize_inteval_q_level6; /* id=222 off=743 type=1 RANDOMIZE_INTEVAL_Q_LEVEL6 */
    uint8_t only_q_check_q_level6;   /* id=223 off=744 type=1 ONLY_Q_CHECK_Q_LEVEL6 */
    uint8_t pause_q_chk_q_level6;    /* id=224 off=745 type=1 PAUSE_Q_CHK_Q_LEVEL6 */
    uint8_t af_check_interval_q_level7; /* id=225 off=746 type=1 AF_CHECK_INTERVAL_Q_LEVEL7 */
    uint8_t randomize_inteval_q_level7; /* id=226 off=747 type=1 RANDOMIZE_INTEVAL_Q_LEVEL7 */
    uint8_t only_q_check_q_level7;   /* id=227 off=748 type=1 ONLY_Q_CHECK_Q_LEVEL7 */
    uint8_t pause_q_chk_q_level7;    /* id=228 off=749 type=1 PAUSE_Q_CHK_Q_LEVEL7 */
    uint8_t af_check_interval_q_level8; /* id=229 off=750 type=1 AF_CHECK_INTERVAL_Q_LEVEL8 */
    uint8_t randomize_inteval_q_level8; /* id=230 off=751 type=1 RANDOMIZE_INTEVAL_Q_LEVEL8 */
    uint8_t only_q_check_q_level8;   /* id=231 off=752 type=1 ONLY_Q_CHECK_Q_LEVEL8 */
    uint8_t pause_q_chk_q_level8;    /* id=232 off=753 type=1 PAUSE_Q_CHK_Q_LEVEL8 */
    uint8_t af_check_interval_q_level9; /* id=233 off=754 type=1 AF_CHECK_INTERVAL_Q_LEVEL9 */
    uint8_t randomize_inteval_q_level9; /* id=234 off=755 type=1 RANDOMIZE_INTEVAL_Q_LEVEL9 */
    uint8_t only_q_check_q_level9;   /* id=235 off=756 type=1 ONLY_Q_CHECK_Q_LEVEL9 */
    uint8_t pause_q_chk_q_level9;    /* id=236 off=757 type=1 PAUSE_Q_CHK_Q_LEVEL9 */
    uint8_t af_check_interval_q_level10; /* id=237 off=758 type=1 AF_CHECK_INTERVAL_Q_LEVEL10 */
    uint8_t randomize_inteval_q_level10; /* id=238 off=759 type=1 RANDOMIZE_INTEVAL_Q_LEVEL10 */
    uint8_t only_q_check_q_level10;  /* id=239 off=760 type=1 ONLY_Q_CHECK_Q_LEVEL10 */
    uint8_t pause_q_chk_q_level10;   /* id=240 off=761 type=1 PAUSE_Q_CHK_Q_LEVEL10 */
    uint8_t lower_interval_q_level1; /* id=241 off=762 type=1 LOWER_INTERVAL_Q_LEVEL1 */
    uint8_t offset_q_level1;         /* id=242 off=763 type=1 OFFSET_Q_LEVEL1 */
    uint8_t lower_interval_q_level2; /* id=243 off=764 type=1 LOWER_INTERVAL_Q_LEVEL2 */
    uint8_t offset_q_level2;         /* id=244 off=765 type=1 OFFSET_Q_LEVEL2 */
    uint8_t lower_interval_q_level3; /* id=245 off=766 type=1 LOWER_INTERVAL_Q_LEVEL3 */
    uint8_t offset_q_level3;         /* id=246 off=767 type=1 OFFSET_Q_LEVEL3 */
    uint8_t lower_interval_q_level4; /* id=247 off=768 type=1 LOWER_INTERVAL_Q_LEVEL4 */
    uint8_t offset_q_level4;         /* id=248 off=769 type=1 OFFSET_Q_LEVEL4 */
    uint8_t lower_interval_q_level5; /* id=249 off=770 type=1 LOWER_INTERVAL_Q_LEVEL5 */
    uint8_t offset_q_level5;         /* id=250 off=771 type=1 OFFSET_Q_LEVEL5 */
    uint8_t lower_interval_q_level6; /* id=251 off=772 type=1 LOWER_INTERVAL_Q_LEVEL6 */
    uint8_t offset_q_level6;         /* id=252 off=773 type=1 OFFSET_Q_LEVEL6 */
    uint8_t lower_interval_q_level7; /* id=253 off=774 type=1 LOWER_INTERVAL_Q_LEVEL7 */
    uint8_t offset_q_level7;         /* id=254 off=775 type=1 OFFSET_Q_LEVEL7 */
    uint8_t lower_interval_q_level8; /* id=255 off=776 type=1 LOWER_INTERVAL_Q_LEVEL8 */
    uint8_t offset_q_level8;         /* id=256 off=777 type=1 OFFSET_Q_LEVEL8 */
    uint8_t lower_interval_q_level9; /* id=257 off=778 type=1 LOWER_INTERVAL_Q_LEVEL9 */
    uint8_t offset_q_level9;         /* id=258 off=779 type=1 OFFSET_Q_LEVEL9 */
    uint8_t lower_interval_q_level10; /* id=259 off=780 type=1 LOWER_INTERVAL_Q_LEVEL10 */
    uint8_t offset_q_level10;        /* id=260 off=781 type=1 OFFSET_Q_LEVEL10 */
    uint8_t af_pause_freq_offset_min; /* id=261 off=782 type=1 AF_PAUSE_FREQ_OFFSET_MIN */
    uint8_t af_pause_freq_offset_max; /* id=262 off=783 type=1 AF_PAUSE_FREQ_OFFSET_MAX */
    uint8_t disable_timer_1_value[2]; /* id=263 off=784 type=1 DISABLE_TIMER_1_VALUE */
    uint8_t disable_timer_2_value[2]; /* id=264 off=786 type=1 DISABLE_TIMER_2_VALUE */
    uint8_t disable_timer_3_value[2]; /* id=265 off=788 type=1 DISABLE_TIMER_3_VALUE */
    uint8_t disable_timer_4_value[2]; /* id=266 off=790 type=1 DISABLE_TIMER_4_VALUE */
    uint8_t disable_timer_5_value[2]; /* id=267 off=792 type=1 DISABLE_TIMER_5_VALUE */
    uint8_t disable_timer_6_value[2]; /* id=268 off=794 type=1 DISABLE_TIMER_6_VALUE */
    uint8_t disable_timer_7_value[2]; /* id=269 off=796 type=1 DISABLE_TIMER_7_VALUE */
    uint8_t disable_timer_8_value[2]; /* id=270 off=798 type=1 DISABLE_TIMER_8_VALUE */
    uint8_t y_fcsb_1_lvlranslp_fmsep1_value[2]; /* id=271 off=800 type=1 Y_FCSB_1_LVLRANSLP_FMSEP1_VALUE */
    uint8_t y_fcsb_1_lvlranofs_fmsep1_value[2]; /* id=272 off=802 type=1 Y_FCSB_1_LVLRANOFS_FMSEP1_VALUE */
    uint8_t y_fcsb_1_lvlranslp_fmsep2_value[2]; /* id=273 off=804 type=1 Y_FCSB_1_LVLRANSLP_FMSEP2_VALUE */
    uint8_t y_fcsb_1_lvlranofs_fmsep2_value[2]; /* id=274 off=806 type=1 Y_FCSB_1_LVLRANOFS_FMSEP2_VALUE */
    uint8_t y_fcab_1_lvlranslp__fmhighcut1_value[2]; /* id=275 off=808 type=1 Y_FCAB_1_LVLRANSLP__FMHIGHCUT1_VALUE */
    uint8_t y_fcab_1_lvlranofs_fmhighcut1_value[2]; /* id=276 off=810 type=1 Y_FCAB_1_LVLRANOFS_FMHIGHCUT1_VALUE */
    uint8_t y_fcab_1_lvlranslp_fmhighcut2_value[2]; /* id=277 off=812 type=1 Y_FCAB_1_LVLRANSLP_FMHIGHCUT2_VALUE */
    uint8_t y_fcab_1_lvlranofs_fmhighcut2_value[2]; /* id=278 off=814 type=1 Y_FCAB_1_LVLRANOFS_FMHIGHCUT2_VALUE */
    uint8_t y_fcab_1_lvlranslp_fmhighcut3_value[2]; /* id=279 off=816 type=1 Y_FCAB_1_LVLRANSLP_FMHIGHCUT3_VALUE */
    uint8_t y_fcab_1_lvlranofs_fmhighcut3_value[2]; /* id=280 off=818 type=1 Y_FCAB_1_LVLRANOFS_FMHIGHCUT3_VALUE */
    uint8_t y_fcab_1_lvlranslp_fmhighcut4_value[2]; /* id=281 off=820 type=1 Y_FCAB_1_LVLRANSLP_FMHIGHCUT4_VALUE */
    uint8_t y_fcab_1_lvlranofs_fmhighcut4_value[2]; /* id=282 off=822 type=1 Y_FCAB_1_LVLRANOFS_FMHIGHCUT4_VALUE */
    uint8_t y_fcab_1_lvlranslp_fmhighcut5_value[2]; /* id=283 off=824 type=1 Y_FCAB_1_LVLRANSLP_FMHIGHCUT5_VALUE */
    uint8_t y_fcab_1_lvlranofs_fmhighcut5_value[2]; /* id=284 off=826 type=1 Y_FCAB_1_LVLRANOFS_FMHIGHCUT5_VALUE */
    uint8_t y_fcab_1_lvlranslp_fmhighcutoff_value[2]; /* id=285 off=828 type=1 Y_FCAB_1_LVLRANSLP_FMHIGHCUTOFF_VALUE */
    uint8_t y_fcab_1_lvlranofs_fmhighcutoff_value[2]; /* id=286 off=830 type=1 Y_FCAB_1_LVLRANOFS_FMHIGHCUTOFF_VALUE */
    uint8_t y_fcsb_1_mltranslp_multipath1_value[2]; /* id=287 off=832 type=1 Y_FCSB_1_MLTRANSLP_MULTIPATH1_VALUE */
    uint8_t y_fcsb_1_mltranofs_multipath1_value[2]; /* id=288 off=834 type=1 Y_FCSB_1_MLTRANOFS_MULTIPATH1_VALUE */
    uint8_t y_fcsb_1_mltranslp_multipath2_value[2]; /* id=289 off=836 type=1 Y_FCSB_1_MLTRANSLP_MULTIPATH2_VALUE */
    uint8_t y_fcsb_1_mltranofs_multipath2_value[2]; /* id=290 off=838 type=1 Y_FCSB_1_MLTRANOFS_MULTIPATH2_VALUE */
    uint8_t y_fcsb_1_mltranslp_multipath3_value[2]; /* id=291 off=840 type=1 Y_FCSB_1_MLTRANSLP_MULTIPATH3_VALUE */
    uint8_t y_fcsb_1_mltranofs_multipath3_value[2]; /* id=292 off=842 type=1 Y_FCSB_1_MLTRANOFS_MULTIPATH3_VALUE */
    uint8_t y_fcsb_1_mltranslp_multipath4_value[2]; /* id=293 off=844 type=1 Y_FCSB_1_MLTRANSLP_MULTIPATH4_VALUE */
    uint8_t y_fcsb_1_mltranofs_multipath4_value[2]; /* id=294 off=846 type=1 Y_FCSB_1_MLTRANOFS_MULTIPATH4_VALUE */
    uint8_t y_fcsb_1_mltranslp_multipath5_value[2]; /* id=295 off=848 type=1 Y_FCSB_1_MLTRANSLP_MULTIPATH5_VALUE */
    uint8_t y_fcsb_1_mltranofs_multipath5_value[2]; /* id=296 off=850 type=1 Y_FCSB_1_MLTRANOFS_MULTIPATH5_VALUE */
    uint8_t y_acvr_1_lvlranslp_ammute1_value[2]; /* id=297 off=852 type=1 Y_ACVR_1_LVLRANSLP_AMMUTE1_VALUE */
    uint8_t y_acvr_1_lvlranofs_ammute1_value[2]; /* id=298 off=854 type=1 Y_ACVR_1_LVLRANOFS_AMMUTE1_VALUE */
    uint8_t y_acvr_1_lvlranmin_ammute1_value[2]; /* id=299 off=856 type=1 Y_ACVR_1_LVLRANMIN_AMMUTE1_VALUE */
    uint8_t y_acvr_1_lvlranslp_ammute2_value[2]; /* id=300 off=858 type=1 Y_ACVR_1_LVLRANSLP_AMMUTE2_VALUE */
    uint8_t y_acvr_1_lvlranofs_ammute2_value[2]; /* id=301 off=860 type=1 Y_ACVR_1_LVLRANOFS_AMMUTE2_VALUE */
    uint8_t y_acvr_1_lvlranmin_ammute2_value[2]; /* id=302 off=862 type=1 Y_ACVR_1_LVLRANMIN_AMMUTE2_VALUE */
    uint8_t y_acvr_1_lvlranslp_ammute3_value[2]; /* id=303 off=864 type=1 Y_ACVR_1_LVLRANSLP_AMMUTE3_VALUE */
    uint8_t y_acvr_1_lvlranofs_ammute3_value[2]; /* id=304 off=866 type=1 Y_ACVR_1_LVLRANOFS_AMMUTE3_VALUE */
    uint8_t y_acvr_1_lvlranmin_ammute3_value[2]; /* id=305 off=868 type=1 Y_ACVR_1_LVLRANMIN_AMMUTE3_VALUE */
    uint8_t y_acvr_1_lvlranslp_ammute4_value[2]; /* id=306 off=870 type=1 Y_ACVR_1_LVLRANSLP_AMMUTE4_VALUE */
    uint8_t y_acvr_1_lvlranofs_ammute4_value[2]; /* id=307 off=872 type=1 Y_ACVR_1_LVLRANOFS_AMMUTE4_VALUE */
    uint8_t y_acvr_1_lvlranmin_ammute4_value[2]; /* id=308 off=874 type=1 Y_ACVR_1_LVLRANMIN_AMMUTE4_VALUE */
    uint8_t y_fcvr_1_lvlranslp_fmmute1_value[2]; /* id=309 off=876 type=1 Y_FCVR_1_LVLRANSLP_FMMUTE1_VALUE */
    uint8_t y_fcvr_1_lvlranofs_fmmute1_value[2]; /* id=310 off=878 type=1 Y_FCVR_1_LVLRANOFS_FMMUTE1_VALUE */
    uint8_t y_fcvr_1_lvlranmin_fmmute1_value[2]; /* id=311 off=880 type=1 Y_FCVR_1_LVLRANMIN_FMMUTE1_VALUE */
    uint8_t y_fcvr_1_lvlranslp_fmmute2_value[2]; /* id=312 off=882 type=1 Y_FCVR_1_LVLRANSLP_FMMUTE2_VALUE */
    uint8_t y_fcvr_1_lvlranofs_fmmute2_value[2]; /* id=313 off=884 type=1 Y_FCVR_1_LVLRANOFS_FMMUTE2_VALUE */
    uint8_t y_fcvr_1_lvlranmin_fmmute2_value[2]; /* id=314 off=886 type=1 Y_FCVR_1_LVLRANMIN_FMMUTE2_VALUE */
    uint8_t y_fcvr_1_lvlranslp_fmmute3_value[2]; /* id=315 off=888 type=1 Y_FCVR_1_LVLRANSLP_FMMUTE3_VALUE */
    uint8_t y_fcvr_1_lvlranofs_fmmute3_value[2]; /* id=316 off=890 type=1 Y_FCVR_1_LVLRANOFS_FMMUTE3_VALUE */
    uint8_t y_fcvr_1_lvlranmin_fmmute3_value[2]; /* id=317 off=892 type=1 Y_FCVR_1_LVLRANMIN_FMMUTE3_VALUE */
    uint8_t y_fcvr_1_lvlranslp_fmmute4_value[2]; /* id=318 off=894 type=1 Y_FCVR_1_LVLRANSLP_FMMUTE4_VALUE */
    uint8_t y_fcvr_1_lvlranofs_fmmute4_value[2]; /* id=319 off=896 type=1 Y_FCVR_1_LVLRANOFS_FMMUTE4_VALUE */
    uint8_t y_fcvr_1_lvlranmin_fmmute4_value[2]; /* id=320 off=898 type=1 Y_FCVR_1_LVLRANMIN_FMMUTE4_VALUE */
    uint8_t y_fcib_1_bwsetman_value[4]; /* id=321 off=900 type=1 Y_FCIB_1_BWSETMAN_VALUE */
    uint8_t x_fcib_1_fixset_value[4]; /* id=322 off=904 type=1 X_FCIB_1_FIXSET_VALUE */
    uint8_t dab_fm_linking_fm_quality_avg_factor; /* id=323 off=908 type=1 DAB_FM_LINKING_FM_QUALITY_AVG_FACTOR */
    uint8_t dab_fm_linking_fm_quality_threshold; /* id=324 off=909 type=1 DAB_FM_LINKING_FM_QUALITY_THRESHOLD */
    uint8_t dab_fm_linking_fm_quality_hysteresis; /* id=325 off=910 type=1 DAB_FM_LINKING_FM_QUALITY_HYSTERESIS */
    uint8_t tp_quality_level;        /* id=326 off=911 type=1 TP_QUALITY_LEVEL */
    uint8_t dirana_tun_params_fm[396]; /* id=327 off=912 type=396 DIRANA_TUN_PARAMS_FM */
    uint8_t dirana_tun_params_am[104]; /* id=328 off=1308 type=104 DIRANA_TUN_PARAMS_AM */
    uint8_t af_check_eon_qual_1[2]; /* id=329 off=1412 type=1 AF_CHECK_EON_QUAL_1 */
    uint8_t af_check_eon_qual_2[2]; /* id=330 off=1414 type=1 AF_CHECK_EON_QUAL_2 */
    uint8_t af_check_eon_qual_3[2]; /* id=331 off=1416 type=1 AF_CHECK_EON_QUAL_3 */
    uint8_t af_check_eon_qual_4[2]; /* id=332 off=1418 type=1 AF_CHECK_EON_QUAL_4 */
    uint8_t af_check_eon_qual_5[2]; /* id=333 off=1420 type=1 AF_CHECK_EON_QUAL_5 */
    uint8_t af_check_eon_qual_6[2]; /* id=334 off=1422 type=1 AF_CHECK_EON_QUAL_6 */
    uint8_t af_check_eon_qual_7[2]; /* id=335 off=1424 type=1 AF_CHECK_EON_QUAL_7 */
    uint8_t af_check_eon_qual_8[2]; /* id=336 off=1426 type=1 AF_CHECK_EON_QUAL_8 */
    uint8_t af_check_eon_qual_9[2]; /* id=337 off=1428 type=1 AF_CHECK_EON_QUAL_9 */
    uint8_t af_check_eon_qual_10[2]; /* id=338 off=1430 type=1 AF_CHECK_EON_QUAL_10 */
    uint8_t disable_timer_9_value;   /* id=339 off=1432 type=1 DISABLE_TIMER_9_VALUE */
    uint8_t best_af_quality_offset_val; /* id=340 off=1433 type=1 BEST_AF_QUALITY_OFFSET_VAL */
    uint8_t best_af_quality_offset_avg_val; /* id=341 off=1434 type=1 BEST_AF_QUALITY_OFFSET_AVG_VAL */
    uint8_t best_af_fs_offset_val;   /* id=342 off=1435 type=1 BEST_AF_FS_OFFSET_VAL */
    uint8_t tun_rds_scan_fm_qual_min_val; /* id=343 off=1436 type=1 TUN_RDS_SCAN_FM_QUAL_MIN_VAL */
    uint8_t tun_rds_scan_fm_best_station_prio1_min_val; /* id=344 off=1437 type=1 TUN_RDS_SCAN_FM_BEST_STATION_PRIO1_MIN_VAL */
    uint8_t tun_rds_scan_fm_best_station_min_val; /* id=345 off=1438 type=1 TUN_RDS_SCAN_FM_BEST_STATION_MIN_VAL */
    uint8_t tun_rds_scan_fm_autostore_qual_val; /* id=346 off=1439 type=1 TUN_RDS_SCAN_FM_AUTOSTORE_QUAL_VAL */
    uint8_t bad_qual_network_loss_val; /* id=347 off=1440 type=1 BAD_QUAL_NETWORK_LOSS_VAL */
    uint8_t tunnel_detect_af_check_val; /* id=348 off=1441 type=1 TUNNEL_DETECT_AF_CHECK_VAL */
    uint8_t poor_qual_af_update_level_val; /* id=349 off=1442 type=1 POOR_QUAL_AF_UPDATE_LEVEL_VAL */
    uint8_t af_update_qual_level_val; /* id=350 off=1443 type=1 AF_UPDATE_QUAL_LEVEL_VAL */
    uint8_t af_update_qual_levellow_val; /* id=351 off=1444 type=1 AF_UPDATE_QUAL_LEVELLOW_VAL */
    uint8_t tunnel_detect_station_min_qual_val; /* id=352 off=1445 type=1 TUNNEL_DETECT_STATION_MIN_QUAL_VAL */
    uint8_t autoseek_local_quality_val; /* id=353 off=1446 type=1 AUTOSEEK_LOCAL_QUALITY_VAL */
    uint8_t autoseek_dx_quality_val; /* id=354 off=1447 type=1 AUTOSEEK_DX_QUALITY_VAL */
    uint8_t tun_rds_get_neighbour_threshold_val; /* id=355 off=1448 type=1 TUN_RDS_GET_NEIGHBOUR_THRESHOLD_VAL */
    uint8_t tun_rds_get_neighbour_check_number_val; /* id=356 off=1449 type=1 TUN_RDS_GET_NEIGHBOUR_CHECK_NUMBER_VAL */
    uint8_t tun_rds_tp_seek_threshold_val; /* id=357 off=1450 type=1 TUN_RDS_TP_SEEK_THRESHOLD_VAL */
    uint8_t tun_rds_pi_check_quality_val; /* id=358 off=1451 type=1 TUN_RDS_PI_CHECK_QUALITY_VAL */
    uint8_t tun_rds_pi_tim_check_quality_val; /* id=359 off=1452 type=1 TUN_RDS_PI_TIM_CHECK_QUALITY_VAL */
    uint8_t pdice2data_cal_default[16]; /* id=360 off=1453 type=16 PDICE2DATA_CAL_DEFAULT */
    uint8_t fm_mp;                   /* id=361 off=1469 type=1 FM_MP */
    uint8_t fm_adj;                  /* id=362 off=1470 type=1 FM_ADJ */
    uint8_t fm_offset_max;           /* id=363 off=1471 type=1 FM_OFFSET_MAX */
    uint8_t fm_offset_min;           /* id=364 off=1472 type=1 FM_OFFSET_MIN */
    uint8_t am_mp;                   /* id=365 off=1473 type=1 AM_MP */
    uint8_t am_adj;                  /* id=366 off=1474 type=1 AM_ADJ */
    uint8_t am_offset_max;           /* id=367 off=1475 type=1 AM_OFFSET_MAX */
    uint8_t am_offset_min;           /* id=368 off=1476 type=1 AM_OFFSET_MIN */
    uint8_t am_mp_cc;                /* id=369 off=1477 type=1 AM_MP_CC */
    uint8_t best_af_quality_offset_min_val; /* id=370 off=1478 type=1 BEST_AF_QUALITY_OFFSET_MIN_VAL */
    uint8_t best_af_quality_level_high_val; /* id=371 off=1479 type=1 BEST_AF_QUALITY_LEVEL_HIGH_VAL */
    uint8_t best_af_fs_level_high_val; /* id=372 off=1480 type=1 BEST_AF_FS_LEVEL_HIGH_VAL */
    uint8_t pi_check_qual_cnt_max_val; /* id=373 off=1481 type=1 PI_CHECK_QUAL_CNT_MAX_VAL */
    uint8_t best_af_wait_for_pi_timeout_dt_val[2]; /* id=374 off=1482 type=1 BEST_AF_WAIT_FOR_PI_TIMEOUT_DT_VAL */
    uint8_t best_af_wait_for_pi_timeout_st_val[2]; /* id=375 off=1484 type=1 BEST_AF_WAIT_FOR_PI_TIMEOUT_ST_VAL */
    uint8_t eon_pi_wait_for_pi_timeout_val[2]; /* id=376 off=1486 type=1 EON_PI_WAIT_FOR_PI_TIMEOUT_VAL */
    uint8_t eon_pi_qual_observe_time_val; /* id=377 off=1488 type=1 EON_PI_QUAL_OBSERVE_TIME_VAL */
    uint8_t eon_pi_qual_observe_max_err_val; /* id=378 off=1489 type=1 EON_PI_QUAL_OBSERVE_MAX_ERR_VAL */
    uint8_t best_station_wait_for_pi_short_timeout_val[2]; /* id=379 off=1490 type=1 BEST_STATION_WAIT_FOR_PI_SHORT_TIMEOUT_VAL */
    uint8_t best_station_wait_for_pi_long_timeout_val[2]; /* id=380 off=1492 type=1 BEST_STATION_WAIT_FOR_PI_LONG_TIMEOUT_VAL */
    uint8_t best_station_freq_avaible_val; /* id=381 off=1494 type=1 BEST_STATION_FREQ_AVAIBLE_VAL */
    uint8_t next_eon_af_check_timeout_val; /* id=382 off=1495 type=1 NEXT_EON_AF_CHECK_TIMEOUT_VAL */
    uint8_t afcheck_wait_for_pi_timeout_val[2]; /* id=383 off=1496 type=1 AFCHECK_WAIT_FOR_PI_TIMEOUT_VAL */
    uint8_t tunnel_detect_fs_diff_val; /* id=384 off=1498 type=1 TUNNEL_DETECT_FS_DIFF_VAL */
    uint8_t tunnel_undetect_fs_diff_val; /* id=385 off=1499 type=1 TUNNEL_UNDETECT_FS_DIFF_VAL */
    uint8_t tunnel_detect_station_count_val; /* id=386 off=1500 type=1 TUNNEL_DETECT_STATION_COUNT_VAL */
    uint8_t af_update_try_again_timer_max_val; /* id=387 off=1501 type=1 AF_UPDATE_TRY_AGAIN_TIMER_MAX_VAL */
    uint8_t af_update_start_wait_val[2]; /* id=388 off=1502 type=1 AF_UPDATE_START_WAIT_VAL */
    uint8_t af_pause_q_start_wait_val[2]; /* id=389 off=1504 type=1 AF_PAUSE_Q_START_WAIT_VAL */
    uint8_t best_af_qual_observe_time_val; /* id=390 off=1506 type=1 BEST_AF_QUAL_OBSERVE_TIME_VAL */
    uint8_t best_af_qual_observe_max_err_val; /* id=391 off=1507 type=1 BEST_AF_QUAL_OBSERVE_MAX_ERR_VAL */
    uint8_t best_af_quality_offset_without_pi_check_val; /* id=392 off=1508 type=1 BEST_AF_QUALITY_OFFSET_WITHOUT_PI_CHECK_VAL */
    uint8_t am_qual_observe_count_max_val; /* id=393 off=1509 type=1 AM_QUAL_OBSERVE_COUNT_MAX_VAL */
    uint8_t am_qual_observe_max_err_count_val[2]; /* id=394 off=1510 type=1 AM_QUAL_OBSERVE_MAX_ERR_COUNT_VAL */
    uint8_t best_af_wait_for_pi_timeout_long_val[2]; /* id=395 off=1512 type=1 BEST_AF_WAIT_FOR_PI_TIMEOUT_LONG_VAL */
    uint8_t best_af_wait_for_pi_timeout_mid_val[2]; /* id=396 off=1514 type=1 BEST_AF_WAIT_FOR_PI_TIMEOUT_MID_VAL */
    uint8_t best_af_wait_for_pi_timeout_val[2]; /* id=397 off=1516 type=1 BEST_AF_WAIT_FOR_PI_TIMEOUT_VAL */
    uint8_t rad_timer_autostore_timeout_cal_val[2]; /* id=398 off=1518 type=1 RAD_TIMER_AUTOSTORE_TIMEOUT_CAL_VAL */
    uint8_t skip_success_time_for_fast_bandscan[2]; /* id=399 off=1520 type=1 SKIP_SUCCESS_TIME_FOR_FAST_BANDSCAN */
    uint8_t skip_giveup_timer[2];   /* id=400 off=1522 type=1 SKIP_GIVEUP_TIMER */
    uint8_t skip_bandscan_after_giveup[2]; /* id=401 off=1524 type=1 SKIP_BANDSCAN_AFTER_GIVEUP */
    uint8_t eon_af_count_for_muted_check; /* id=402 off=1526 type=1 EON_AF_COUNT_FOR_MUTED_CHECK */
    uint8_t rds_skip_error_max_val;  /* id=403 off=1527 type=1 RDS_SKIP_ERROR_MAX_VAL */
    uint8_t eon_trust_timer_for_diff_pi_val; /* id=404 off=1528 type=1 EON_TRUST_TIMER_FOR_DIFF_PI_VAL */
    uint8_t pause_freq_offset_fail_max_val; /* id=405 off=1529 type=1 PAUSE_FREQ_OFFSET_FAIL_MAX_VAL */
    uint8_t update_learn_mem_wait_for_pi_timeout_val[2]; /* id=406 off=1530 type=1 UPDATE_LEARN_MEM_WAIT_FOR_PI_TIMEOUT_VAL */
    uint8_t update_learn_mem_wait_for_psn_timeout_val[2]; /* id=407 off=1532 type=1 UPDATE_LEARN_MEM_WAIT_FOR_PSN_TIMEOUT_VAL */
    uint8_t y_anle_avefltmeda1_value[2]; /* id=408 off=1534 type=1 Y_ANLE_AVEFLTMEDA1_VALUE */
    uint8_t y_anle_avefltmetb0_value[2]; /* id=409 off=1536 type=1 Y_ANLE_AVEFLTMETB0_VALUE */
    uint8_t y_acob_1_qpdkpll_value[2]; /* id=410 off=1538 type=1 Y_ACOB_1_QPDKPLL_VALUE */
    uint8_t y_acob_1_qpdkplm_value[2]; /* id=411 off=1540 type=1 Y_ACOB_1_QPDKPLM_VALUE */
    uint8_t y_acob_1_qpdkmil_value[2]; /* id=412 off=1542 type=1 Y_ACOB_1_QPDKMIL_VALUE */
    uint8_t y_acob_1_qpdkmim_value[2]; /* id=413 off=1544 type=1 Y_ACOB_1_QPDKMIM_VALUE */
    uint8_t station_list_damp_timer_cal[2]; /* id=414 off=1546 type=1 STATION_LIST_DAMP_TIMER_CAL */
    uint8_t tuner_sw_version[4];    /* id=415 off=1548 type=1 TUNER_SW_VERSION */
    uint8_t fm_bandscan_rds_lvl;     /* id=416 off=1552 type=1 FM_BANDSCAN_RDS_LVL */
    uint8_t fm_mem_update_rds_station; /* id=417 off=1553 type=1 FM_MEM_UPDATE_RDS_STATION */
    uint8_t fm_mem_update_non_rds_station; /* id=418 off=1554 type=1 FM_MEM_UPDATE_NON_RDS_STATION */
    uint8_t am_station_list_damping_timer_counter; /* id=419 off=1555 type=1 AM_STATION_LIST_DAMPING_TIMER_COUNTER */
    uint8_t rad_timer_cal_am_auto_station_list[4]; /* id=420 off=1556 type=1 RAD_TIMER_CAL_AM_AUTO_STATION_LIST */
    uint8_t rad_timer_cal_am_manualtune_update[4]; /* id=421 off=1560 type=1 RAD_TIMER_CAL_AM_MANUALTUNE_UPDATE */
    uint8_t am_station_list_failure_counter; /* id=422 off=1564 type=1 AM_STATION_LIST_FAILURE_COUNTER */
    uint8_t tuner_placeholder_1;     /* id=423 off=1565 type=1 TUNER_PLACEHOLDER_1 */
    uint8_t tuner_placeholder_2;     /* id=424 off=1566 type=1 TUNER_PLACEHOLDER_2 */
    uint8_t tuner_placeholder_3;     /* id=425 off=1567 type=1 TUNER_PLACEHOLDER_3 */
    uint8_t tuner_placeholder_4;     /* id=426 off=1568 type=1 TUNER_PLACEHOLDER_4 */
    uint8_t tuner_placeholder_5;     /* id=427 off=1569 type=1 TUNER_PLACEHOLDER_5 */
    uint8_t tuner_placeholder_6;     /* id=428 off=1570 type=1 TUNER_PLACEHOLDER_6 */
    uint8_t tuner_placeholder_7;     /* id=429 off=1571 type=1 TUNER_PLACEHOLDER_7 */
    uint8_t tuner_placeholder_8;     /* id=430 off=1572 type=1 TUNER_PLACEHOLDER_8 */
    uint8_t tuner_placeholder_9;     /* id=431 off=1573 type=1 TUNER_PLACEHOLDER_9 */
    uint8_t tuner_placeholder_10;    /* id=432 off=1574 type=1 TUNER_PLACEHOLDER_10 */
    uint8_t dvd_region_code;         /* id=433 off=1575 type=1 DVD_REGION_CODE */
    uint8_t tmc_neighboring_country_distance; /* id=434 off=1576 type=1 TMC_NEIGHBORING_COUNTRY_DISTANCE */
    uint8_t tmc_station_list_timeout; /* id=435 off=1577 type=1 TMC_STATION_LIST_TIMEOUT */
    uint8_t tmc_af_threshold_ratio;  /* id=436 off=1578 type=1 TMC_AF_THRESHOLD_RATIO */
    uint8_t tmc_ratio_q1;            /* id=437 off=1579 type=1 TMC_RATIO_Q1 */
    uint8_t tmc_ratio_q2;            /* id=438 off=1580 type=1 TMC_RATIO_Q2 */
    uint8_t tmc_ratio_q3;            /* id=439 off=1581 type=1 TMC_RATIO_Q3 */
    uint8_t tmc_ratio_q4;            /* id=440 off=1582 type=1 TMC_RATIO_Q4 */
    uint8_t tmc_ratio_q5;            /* id=441 off=1583 type=1 TMC_RATIO_Q5 */
    uint8_t tmc_ratio_q6;            /* id=442 off=1584 type=1 TMC_RATIO_Q6 */
    uint8_t tmc_ratio_q7;            /* id=443 off=1585 type=1 TMC_RATIO_Q7 */
    uint8_t tmc_ratio_q8;            /* id=444 off=1586 type=1 TMC_RATIO_Q8 */
    uint8_t tmc_ratio_q9;            /* id=445 off=1587 type=1 TMC_RATIO_Q9 */
    uint8_t tmc_ratio_q10;           /* id=446 off=1588 type=1 TMC_RATIO_Q10 */
    uint8_t tmc_giveup_threshold_fq; /* id=447 off=1589 type=1 TMC_GIVEUP_THRESHOLD_FQ */
    uint8_t tmc_giveup_threshold_fr; /* id=448 off=1590 type=1 TMC_GIVEUP_THRESHOLD_FR */
    uint8_t tmc_station_ratio;       /* id=449 off=1591 type=1 TMC_STATION_RATIO */
    uint8_t tmc_station_ext_acc_off_timer; /* id=450 off=1592 type=1 TMC_STATION_EXT_ACC_OFF_TIMER */
    uint8_t tuner_placeholder_11;    /* id=451 off=1593 type=1 TUNER_PLACEHOLDER_11 */
    uint8_t tuner_placeholder_12;    /* id=452 off=1594 type=1 TUNER_PLACEHOLDER_12 */
    uint8_t tuner_placeholder_13;    /* id=453 off=1595 type=1 TUNER_PLACEHOLDER_13 */
    uint8_t tuner_placeholder_14;    /* id=454 off=1596 type=1 TUNER_PLACEHOLDER_14 */
    uint8_t tuner_placeholder_15;    /* id=455 off=1597 type=1 TUNER_PLACEHOLDER_15 */
    uint8_t tuner_placeholder_16;    /* id=456 off=1598 type=1 TUNER_PLACEHOLDER_16 */
    uint8_t tuner_placeholder_17;    /* id=457 off=1599 type=1 TUNER_PLACEHOLDER_17 */
    uint8_t tuner_placeholder_18;    /* id=458 off=1600 type=1 TUNER_PLACEHOLDER_18 */
    uint8_t tuner_placeholder_19;    /* id=459 off=1601 type=1 TUNER_PLACEHOLDER_19 */
    uint8_t tuner_placeholder_20;    /* id=460 off=1602 type=1 TUNER_PLACEHOLDER_20 */
    uint8_t preset_display_order_cal; /* id=461 off=1603 type=1 PRESET_DISPLAY_ORDER_CAL */
    uint8_t fm_station_list_damping_timer_counter; /* id=462 off=1604 type=1 FM_STATION_LIST_DAMPING_TIMER_COUNTER */
    uint8_t fm_station_list_failure_counter; /* id=463 off=1605 type=1 FM_STATION_LIST_FAILURE_COUNTER */
    uint8_t rad_timer_cal_fm_auto_station_list; /* id=464 off=1606 type=1 RAD_TIMER_CAL_FM_AUTO_STATION_LIST */
    uint8_t am_dx_qual_observe_count_val; /* id=465 off=1607 type=1 AM_DX_QUAL_OBSERVE_COUNT_VAL */
    uint8_t dtc_trigger_level;       /* id=466 off=1608 type=1 DTC_TRIGGER_LEVEL */
    uint8_t phanton_circuit_type;    /* id=467 off=1609 type=1 PHANTON_CIRCUIT_TYPE */
    uint8_t rds_extended_simulation; /* id=468 off=1610 type=1 RDS_EXTENDED_SIMULATION */
};

/* category 1 (audio) -- 87 confirmed fields of this category's real schema entries; see reference/cal_properties.md */
struct V850FakeCalAudioData {
    uint8_t header[14];        /* offset 0-13, contents unconfirmed */
    uint8_t calibrate_audio[2];     /* id=469 off=14 type=1 CALIBRATE_AUDIO */
    uint8_t vradio_min;              /* id=470 off=16 type=1 VRADIO_MIN */
    uint8_t delta_mix;               /* id=471 off=17 type=1 DELTA_MIX */
    uint8_t amp_mute_unmute_delay;   /* id=472 off=18 type=1 AMP_MUTE_UNMUTE_DELAY */
    uint8_t mid_eq_enable;           /* id=473 off=19 type=1 MID_EQ_ENABLE */
    uint8_t loudness_comp_enable;    /* id=474 off=20 type=1 LOUDNESS_COMP_ENABLE */
    uint8_t ncv_enable;              /* id=475 off=21 type=1 NCV_ENABLE */
    uint8_t scv_enable;              /* id=476 off=22 type=1 SCV_ENABLE */
    uint8_t scv_mono_enable;         /* id=477 off=23 type=1 SCV_MONO_ENABLE */
    uint8_t vcf_x_table[4];         /* id=478 off=24 type=4 VCF_X_TABLE */
    uint8_t vcf_y_table[4];         /* id=479 off=28 type=4 VCF_Y_TABLE */
    uint8_t scf_x_table[5];         /* id=480 off=32 type=5 SCF_X_TABLE */
    uint8_t scf_high_table[5];      /* id=481 off=37 type=5 SCF_HIGH_TABLE */
    uint8_t scbb_high_table[5];     /* id=482 off=42 type=5 SCBB_HIGH_TABLE */
    uint8_t band_switch_audio_delay; /* id=483 off=47 type=1 BAND_SWITCH_AUDIO_DELAY */
    uint8_t source_switch_audio_delay; /* id=484 off=48 type=1 SOURCE_SWITCH_AUDIO_DELAY */
    uint8_t tone_bass_min;           /* id=485 off=49 type=1 TONE_BASS_MIN */
    uint8_t tone_bass_max;           /* id=486 off=50 type=1 TONE_BASS_MAX */
    uint8_t tone_mid_min;            /* id=487 off=51 type=1 TONE_MID_MIN */
    uint8_t tone_mid_max;            /* id=488 off=52 type=1 TONE_MID_MAX */
    uint8_t tone_treble_min;         /* id=489 off=53 type=1 TONE_TREBLE_MIN */
    uint8_t tone_treble_max;         /* id=490 off=54 type=1 TONE_TREBLE_MAX */
    uint8_t atc_menu_option_enable;  /* id=491 off=55 type=1 ATC_MENU_OPTION_ENABLE */
    uint8_t atc_enable_mask[5];     /* id=492 off=56 type=5 ATC_ENABLE_MASK */
    uint8_t au_atc_settings[15];     /* id=493 off=61 type=15 AU_ATC_SETTINGS */
    uint8_t phone_mode_bass_setting; /* id=494 off=76 type=1 PHONE_MODE_BASS_SETTING */
    uint8_t phone_mode_mid_setting;  /* id=495 off=77 type=1 PHONE_MODE_MID_SETTING */
    uint8_t phone_mode_treble_setting; /* id=496 off=78 type=1 PHONE_MODE_TREBLE_SETTING */
    uint8_t phone_minimum_volume_setting; /* id=497 off=79 type=1 PHONE_MINIMUM_VOLUME_SETTING */
    uint8_t dsp_enable_mask[6];     /* id=498 off=80 type=6 DSP_ENABLE_MASK */
    uint8_t click_clack_normal;      /* id=499 off=86 type=1 CLICK_CLACK_NORMAL */
    uint8_t click_clack_loud;        /* id=500 off=87 type=1 CLICK_CLACK_LOUD */
    uint8_t chime_beep_750_normal_level; /* id=501 off=88 type=1 CHIME_BEEP_750_NORMAL_LEVEL */
    uint8_t chime_beep_750_loud_level; /* id=502 off=89 type=1 CHIME_BEEP_750_LOUD_LEVEL */
    uint8_t chime_beep_2000_normal_level; /* id=503 off=90 type=1 CHIME_BEEP_2000_NORMAL_LEVEL */
    uint8_t chime_beep_2000_loud_level; /* id=504 off=91 type=1 CHIME_BEEP_2000_LOUD_LEVEL */
    uint8_t chime_gong_750_normal_level; /* id=505 off=92 type=1 CHIME_GONG_750_NORMAL_LEVEL */
    uint8_t chime_gong_750_loud_level; /* id=506 off=93 type=1 CHIME_GONG_750_LOUD_LEVEL */
    uint8_t chime_gong_2000_normal_level; /* id=507 off=94 type=1 CHIME_GONG_2000_NORMAL_LEVEL */
    uint8_t chime_gong_2000_loud_level; /* id=508 off=95 type=1 CHIME_GONG_2000_LOUD_LEVEL */
    uint8_t steering_wheel_control_volume_slew_rate; /* id=509 off=96 type=1 STEERING_WHEEL_CONTROL_VOLUME_SLEW_RATE */
    uint8_t num_volume_steps;        /* id=510 off=97 type=1 NUM_VOLUME_STEPS */
    uint8_t volume_table[64];        /* id=511 off=98 type=64 VOLUME_TABLE */
    uint8_t balance_table[62];       /* id=512 off=162 type=62 BALANCE_TABLE */
    uint8_t fade_table[62];          /* id=513 off=224 type=62 FADE_TABLE */
    uint8_t cd_reload_delay_time;    /* id=514 off=286 type=1 CD_RELOAD_DELAY_TIME */
    uint8_t simulated_surround_display_text_enable; /* id=515 off=287 type=1 SIMULATED_SURROUND_DISPLAY_TEXT_ENABLE */
    uint8_t simulated_surround_display_text[11]; /* id=516 off=288 type=11 SIMULATED_SURROUND_DISPLAY_TEXT */
    uint8_t chime_level;             /* id=517 off=299 type=1 CHIME_LEVEL */
    uint8_t click_clack_mode;        /* id=518 off=300 type=1 CLICK_CLACK_MODE */
    uint8_t chime_mute_delay;        /* id=519 off=301 type=1 CHIME_MUTE_DELAY */
    uint8_t mode_balance[13];        /* id=520 off=302 type=13 MODE_BALANCE */
    uint8_t sub_woof_cal;            /* id=521 off=315 type=1 SUB_WOOF_CAL */
    uint8_t chime_production_loc;    /* id=522 off=316 type=1 CHIME_PRODUCTION_LOC */
    uint8_t chime_enable;            /* id=523 off=317 type=1 CHIME_ENABLE */
    uint8_t fade_enable;             /* id=524 off=318 type=1 FADE_ENABLE */
    uint8_t remote_amp_type;         /* id=525 off=319 type=1 REMOTE_AMP_TYPE */
    uint8_t top_down_states_enable;  /* id=526 off=320 type=1 TOP_DOWN_STATES_ENABLE */
    uint8_t amp_softbadge_display_time; /* id=527 off=321 type=1 AMP_SOFTBADGE_DISPLAY_TIME */
    uint8_t amp_softbadge_enable;    /* id=528 off=322 type=1 AMP_SOFTBADGE_ENABLE */
    uint8_t premium_audio_brand_display; /* id=529 off=323 type=1 PREMIUM_AUDIO_BRAND_DISPLAY */
    uint8_t premium_audio_brand_string[31]; /* id=530 off=324 type=31 PREMIUM_AUDIO_BRAND_STRING */
    uint8_t noise_comp_text_enable;  /* id=531 off=355 type=1 NOISE_COMP_TEXT_ENABLE */
    uint8_t noise_comp_text_str[31]; /* id=532 off=356 type=31 NOISE_COMP_TEXT_STR */
    uint8_t vprompt_volume_table[7]; /* id=533 off=387 type=7 VPROMPT_VOLUME_TABLE */
    uint8_t k_surround_downmix_clicks[2]; /* id=534 off=394 type=1 K_SURROUND_DOWNMIX_CLICKS */
    uint8_t audio_sw_version[4];    /* id=535 off=396 type=1 AUDIO_SW_VERSION */
    uint8_t mono_vol_min_emer;       /* id=536 off=400 type=1 MONO_VOL_MIN_EMER */
    uint8_t mono_vol_init_emer;      /* id=537 off=401 type=1 MONO_VOL_INIT_EMER */
    uint8_t default_max_startup_vol; /* id=538 off=402 type=1 DEFAULT_MAX_STARTUP_VOL */
    uint8_t max_startup_vol_enable;  /* id=539 off=403 type=1 MAX_STARTUP_VOL_ENABLE */
    uint8_t audio_cue_vol_min;       /* id=540 off=404 type=1 AUDIO_CUE_VOL_MIN */
    uint8_t mb_external_mtp;         /* id=541 off=405 type=1 MB_EXTERNAL_MTP */
    uint8_t mb_external_ipod;        /* id=542 off=406 type=1 MB_EXTERNAL_IPOD */
    uint8_t mb_external_usb_mass_storage; /* id=543 off=407 type=1 MB_EXTERNAL_USB_MASS_STORAGE */
    uint8_t mb_navigation_guidance_vr_prompt; /* id=544 off=408 type=1 MB_NAVIGATION_GUIDANCE_VR_PROMPT */
    uint8_t mb_text_to_speech;       /* id=545 off=409 type=1 MB_TEXT_TO_SPEECH */
    uint8_t mb_internal_hdd_mem_audio; /* id=546 off=410 type=1 MB_INTERNAL_HDD_MEM_AUDIO */
    uint8_t mb_internal_hdd_mem_timeshift_am; /* id=547 off=411 type=1 MB_INTERNAL_HDD_MEM_TIMESHIFT_AM */
    uint8_t mb_internal_hdd_mem_timeshift_fm; /* id=548 off=412 type=1 MB_INTERNAL_HDD_MEM_TIMESHIFT_FM */
    uint8_t mb_internal_hdd_mem_timeshift_xm; /* id=549 off=413 type=1 MB_INTERNAL_HDD_MEM_TIMESHIFT_XM */
    uint8_t mb_btsa;                 /* id=550 off=414 type=1 MB_BTSA */
    uint8_t mb_apps;                 /* id=551 off=415 type=1 MB_APPS */
    uint8_t guidance_volume;         /* id=552 off=416 type=1 GUIDANCE_VOLUME */
    uint8_t background_vol_referenced_guid; /* id=553 off=417 type=1 BACKGROUND_VOL_REFERENCED_GUID */
    uint8_t vr_default_vol_level;    /* id=554 off=418 type=1 VR_DEFAULT_VOL_LEVEL */
    uint8_t bt_default_vol_level;    /* id=555 off=419 type=1 BT_DEFAULT_VOL_LEVEL */
};

/* category 2 (eq) -- 222 confirmed fields of this category's real schema entries; see reference/cal_properties.md */
struct V850FakeCalEqData {
    uint8_t header[14];        /* offset 0-13, contents unconfirmed */
    uint8_t calibrate_eq[2];        /* id=556 off=14 type=1 CALIBRATE_EQ */
    uint8_t parametric_eq_filter_left_front_band_1[14]; /* id=557 off=16 type=7 PARAMETRIC_EQ_FILTER_LEFT_FRONT_BAND_1 */
    uint8_t parametric_eq_filter_left_front_band_2[14]; /* id=558 off=30 type=7 PARAMETRIC_EQ_FILTER_LEFT_FRONT_BAND_2 */
    uint8_t parametric_eq_filter_left_front_band_3[14]; /* id=559 off=44 type=7 PARAMETRIC_EQ_FILTER_LEFT_FRONT_BAND_3 */
    uint8_t parametric_eq_filter_left_front_band_4[14]; /* id=560 off=58 type=7 PARAMETRIC_EQ_FILTER_LEFT_FRONT_BAND_4 */
    uint8_t parametric_eq_filter_left_front_band_5[20]; /* id=561 off=72 type=10 PARAMETRIC_EQ_FILTER_LEFT_FRONT_BAND_5 */
    uint8_t shelving_filters_left_front[20]; /* id=562 off=92 type=10 SHELVING_FILTERS_LEFT_FRONT */
    uint8_t parametric_eq_filter_right_front_band_1[14]; /* id=563 off=112 type=7 PARAMETRIC_EQ_FILTER_RIGHT_FRONT_BAND_1 */
    uint8_t parametric_eq_filter_right_front_band_2[14]; /* id=564 off=126 type=7 PARAMETRIC_EQ_FILTER_RIGHT_FRONT_BAND_2 */
    uint8_t parametric_eq_filter_right_front_band_3[14]; /* id=565 off=140 type=7 PARAMETRIC_EQ_FILTER_RIGHT_FRONT_BAND_3 */
    uint8_t parametric_eq_filter_right_front_band_4[14]; /* id=566 off=154 type=7 PARAMETRIC_EQ_FILTER_RIGHT_FRONT_BAND_4 */
    uint8_t parametric_eq_filter_right_front_band_5[20]; /* id=567 off=168 type=10 PARAMETRIC_EQ_FILTER_RIGHT_FRONT_BAND_5 */
    uint8_t shelving_filters_right_front[20]; /* id=568 off=188 type=10 SHELVING_FILTERS_RIGHT_FRONT */
    uint8_t parametric_eq_filter_left_rear_band_1[14]; /* id=569 off=208 type=7 PARAMETRIC_EQ_FILTER_LEFT_REAR_BAND_1 */
    uint8_t parametric_eq_filter_left_rear_band_2[14]; /* id=570 off=222 type=7 PARAMETRIC_EQ_FILTER_LEFT_REAR_BAND_2 */
    uint8_t parametric_eq_filter_left_rear_band_3[14]; /* id=571 off=236 type=7 PARAMETRIC_EQ_FILTER_LEFT_REAR_BAND_3 */
    uint8_t parametric_eq_filter_left_rear_band_4[14]; /* id=572 off=250 type=7 PARAMETRIC_EQ_FILTER_LEFT_REAR_BAND_4 */
    uint8_t parametric_eq_filter_left_rear_band_5[20]; /* id=573 off=264 type=10 PARAMETRIC_EQ_FILTER_LEFT_REAR_BAND_5 */
    uint8_t shelving_filters_left_rear[20]; /* id=574 off=284 type=10 SHELVING_FILTERS_LEFT_REAR */
    uint8_t parametric_eq_filter_right_rear_band_1[14]; /* id=575 off=304 type=7 PARAMETRIC_EQ_FILTER_RIGHT_REAR_BAND_1 */
    uint8_t parametric_eq_filter_right_rear_band_2[14]; /* id=576 off=318 type=7 PARAMETRIC_EQ_FILTER_RIGHT_REAR_BAND_2 */
    uint8_t parametric_eq_filter_right_rear_band_3[14]; /* id=577 off=332 type=7 PARAMETRIC_EQ_FILTER_RIGHT_REAR_BAND_3 */
    uint8_t parametric_eq_filter_right_rear_band_4[14]; /* id=578 off=346 type=7 PARAMETRIC_EQ_FILTER_RIGHT_REAR_BAND_4 */
    uint8_t parametric_eq_filter_right_rear_band_5[20]; /* id=579 off=360 type=10 PARAMETRIC_EQ_FILTER_RIGHT_REAR_BAND_5 */
    uint8_t shelving_filters_right_rear[20]; /* id=580 off=380 type=10 SHELVING_FILTERS_RIGHT_REAR */
    uint8_t delay_length1_in[2];    /* id=581 off=400 type=1 DELAY_LENGTH1_IN */
    uint8_t delay_length2_in[2];    /* id=582 off=402 type=1 DELAY_LENGTH2_IN */
    uint8_t delay_length3_in[2];    /* id=583 off=404 type=1 DELAY_LENGTH3_IN */
    uint8_t delay_length4_in[2];    /* id=584 off=406 type=1 DELAY_LENGTH4_IN */
    uint8_t parametric_eq_filter_left_front_band_7[20]; /* id=585 off=408 type=10 PARAMETRIC_EQ_FILTER_LEFT_FRONT_BAND_7 */
    uint8_t parametric_eq_filter_right_front_band_7[20]; /* id=586 off=428 type=10 PARAMETRIC_EQ_FILTER_RIGHT_FRONT_BAND_7 */
    uint8_t parametric_eq_filter_left_rear_band_7[20]; /* id=587 off=448 type=10 PARAMETRIC_EQ_FILTER_LEFT_REAR_BAND_7 */
    uint8_t parametric_eq_filter_right_rear_band_7[20]; /* id=588 off=468 type=10 PARAMETRIC_EQ_FILTER_RIGHT_REAR_BAND_7 */
    uint8_t peqmax_f;                /* id=589 off=488 type=1 PEQMAX_F */
    uint8_t peqmax_r;                /* id=590 off=489 type=1 PEQMAX_R */
    uint8_t comp_exp_switch[2];     /* id=591 off=490 type=1 COMP_EXP_SWITCH */
    uint8_t comp_exp_pone[4];       /* id=592 off=492 type=1 COMP_EXP_PONE */
    uint8_t comp_exp_a0dl[2];       /* id=593 off=496 type=1 COMP_EXP_A0DL */
    uint8_t comp_exp_a0dh[2];       /* id=594 off=498 type=1 COMP_EXP_A0DH */
    uint8_t comp_exp_b1dl[2];       /* id=595 off=500 type=1 COMP_EXP_B1DL */
    uint8_t comp_exp_b1dh[2];       /* id=596 off=502 type=1 COMP_EXP_B1DH */
    uint8_t comp_exp_k3[2];         /* id=597 off=504 type=1 COMP_EXP_K3 */
    uint8_t comp_exp_k4[2];         /* id=598 off=506 type=1 COMP_EXP_K4 */
    uint8_t comp_exp_gexp[2];       /* id=599 off=508 type=1 COMP_EXP_GEXP */
    uint8_t comp_exp_expl[2];       /* id=600 off=510 type=1 COMP_EXP_EXPL */
    uint8_t comp_exp_b1a[2];        /* id=601 off=512 type=1 COMP_EXP_B1A */
    uint8_t comp_exp_a0a[2];        /* id=602 off=514 type=1 COMP_EXP_A0A */
    uint8_t comp_exp_a1a[2];        /* id=603 off=516 type=1 COMP_EXP_A1A */
    uint8_t comp_exp_scal[2];       /* id=604 off=518 type=1 COMP_EXP_SCAL */
    uint8_t boost_1[64];             /* id=605 off=520 type=64 BOOST_1 */
    uint8_t boost_2[64];             /* id=606 off=584 type=64 BOOST_2 */
    uint8_t ld1_setting;             /* id=607 off=648 type=1 LD1_SETTING */
    uint8_t ld2_setting;             /* id=608 off=649 type=1 LD2_SETTING */
    uint8_t sta_loudf_a1bl_1[2];    /* id=609 off=650 type=1 STA_LOUDF_A1BL_1 */
    uint8_t sta_loudf_a1bh_1[2];    /* id=610 off=652 type=1 STA_LOUDF_A1BH_1 */
    uint8_t sta_loudf_a2bl_1[2];    /* id=611 off=654 type=1 STA_LOUDF_A2BL_1 */
    uint8_t sta_loudf_a2bh_1[2];    /* id=612 off=656 type=1 STA_LOUDF_A2BH_1 */
    uint8_t sta_loudf_b0bl_1[2];    /* id=613 off=658 type=1 STA_LOUDF_B0BL_1 */
    uint8_t sta_loudf_b0bh_1[2];    /* id=614 off=660 type=1 STA_LOUDF_B0BH_1 */
    uint8_t sta_loudf_b2bl_1[2];    /* id=615 off=662 type=1 STA_LOUDF_B2BL_1 */
    uint8_t sta_loudf_b2bh_1[2];    /* id=616 off=664 type=1 STA_LOUDF_B2BH_1 */
    uint8_t sta_loudf_a1t_1[2];     /* id=617 off=666 type=1 STA_LOUDF_A1T_1 */
    uint8_t sta_loudf_a2t_1[2];     /* id=618 off=668 type=1 STA_LOUDF_A2T_1 */
    uint8_t sta_loudf_b0t_1[2];     /* id=619 off=670 type=1 STA_LOUDF_B0T_1 */
    uint8_t sta_loudf_b1t_1[2];     /* id=620 off=672 type=1 STA_LOUDF_B1T_1 */
    uint8_t sta_loudf_b2t_1[2];     /* id=621 off=674 type=1 STA_LOUDF_B2T_1 */
    uint8_t sta_loudf_maxbstb_1[2]; /* id=622 off=676 type=1 STA_LOUDF_MAXBSTB_1 */
    uint8_t sta_loudf_maxbstt_1[2]; /* id=623 off=678 type=1 STA_LOUDF_MAXBSTT_1 */
    uint8_t sta_loudf_a1bl_2[2];    /* id=624 off=680 type=1 STA_LOUDF_A1BL_2 */
    uint8_t sta_loudf_a1bh_2[2];    /* id=625 off=682 type=1 STA_LOUDF_A1BH_2 */
    uint8_t sta_loudf_a2bl_2[2];    /* id=626 off=684 type=1 STA_LOUDF_A2BL_2 */
    uint8_t sta_loudf_a2bh_2[2];    /* id=627 off=686 type=1 STA_LOUDF_A2BH_2 */
    uint8_t sta_loudf_b0bl_2[2];    /* id=628 off=688 type=1 STA_LOUDF_B0BL_2 */
    uint8_t sta_loudf_b0bh_2[2];    /* id=629 off=690 type=1 STA_LOUDF_B0BH_2 */
    uint8_t sta_loudf_b2bl_2[2];    /* id=630 off=692 type=1 STA_LOUDF_B2BL_2 */
    uint8_t sta_loudf_b2bh_2[2];    /* id=631 off=694 type=1 STA_LOUDF_B2BH_2 */
    uint8_t sta_loudf_a1t_2[2];     /* id=632 off=696 type=1 STA_LOUDF_A1T_2 */
    uint8_t sta_loudf_a2t_2[2];     /* id=633 off=698 type=1 STA_LOUDF_A2T_2 */
    uint8_t sta_loudf_b0t_2[2];     /* id=634 off=700 type=1 STA_LOUDF_B0T_2 */
    uint8_t sta_loudf_b1t_2[2];     /* id=635 off=702 type=1 STA_LOUDF_B1T_2 */
    uint8_t sta_loudf_b2t_2[2];     /* id=636 off=704 type=1 STA_LOUDF_B2T_2 */
    uint8_t sta_loudf_maxbstb_2[2]; /* id=637 off=706 type=1 STA_LOUDF_MAXBSTB_2 */
    uint8_t sta_loudf_maxbstt_2[2]; /* id=638 off=708 type=1 STA_LOUDF_MAXBSTT_2 */
    uint8_t dyn_loudf_a1bl_1[2];    /* id=639 off=710 type=1 DYN_LOUDF_A1BL_1 */
    uint8_t dyn_loudf_a1bh_1[2];    /* id=640 off=712 type=1 DYN_LOUDF_A1BH_1 */
    uint8_t dyn_loudf_a2bl_1[2];    /* id=641 off=714 type=1 DYN_LOUDF_A2BL_1 */
    uint8_t dyn_loudf_a2bh_1[2];    /* id=642 off=716 type=1 DYN_LOUDF_A2BH_1 */
    uint8_t dyn_loudf_b0bl_1[2];    /* id=643 off=718 type=1 DYN_LOUDF_B0BL_1 */
    uint8_t dyn_loudf_b0bh_1[2];    /* id=644 off=720 type=1 DYN_LOUDF_B0BH_1 */
    uint8_t dyn_loudf_b2bl_1[2];    /* id=645 off=722 type=1 DYN_LOUDF_B2BL_1 */
    uint8_t dyn_loudf_b2bh_1[2];    /* id=646 off=724 type=1 DYN_LOUDF_B2BH_1 */
    uint8_t dyn_loudf_a1t_1[2];     /* id=647 off=726 type=1 DYN_LOUDF_A1T_1 */
    uint8_t dyn_loudf_a2t_1[2];     /* id=648 off=728 type=1 DYN_LOUDF_A2T_1 */
    uint8_t dyn_loudf_b0t_1[2];     /* id=649 off=730 type=1 DYN_LOUDF_B0T_1 */
    uint8_t dyn_loudf_b1t_1[2];     /* id=650 off=732 type=1 DYN_LOUDF_B1T_1 */
    uint8_t dyn_loudf_b2t_1[2];     /* id=651 off=734 type=1 DYN_LOUDF_B2T_1 */
    uint8_t dyn_loudf_maxbstb_1[2]; /* id=652 off=736 type=1 DYN_LOUDF_MAXBSTB_1 */
    uint8_t dyn_loudf_maxbstt_1[2]; /* id=653 off=738 type=1 DYN_LOUDF_MAXBSTT_1 */
    uint8_t dyn_loudf_a1bl_2[2];    /* id=654 off=740 type=1 DYN_LOUDF_A1BL_2 */
    uint8_t dyn_loudf_a1bh_2[2];    /* id=655 off=742 type=1 DYN_LOUDF_A1BH_2 */
    uint8_t dyn_loudf_a2bl_2[2];    /* id=656 off=744 type=1 DYN_LOUDF_A2BL_2 */
    uint8_t dyn_loudf_a2bh_2[2];    /* id=657 off=746 type=1 DYN_LOUDF_A2BH_2 */
    uint8_t dyn_loudf_b0bl_2[2];    /* id=658 off=748 type=1 DYN_LOUDF_B0BL_2 */
    uint8_t dyn_loudf_b0bh_2[2];    /* id=659 off=750 type=1 DYN_LOUDF_B0BH_2 */
    uint8_t dyn_loudf_b2bl_2[2];    /* id=660 off=752 type=1 DYN_LOUDF_B2BL_2 */
    uint8_t dyn_loudf_b2bh_2[2];    /* id=661 off=754 type=1 DYN_LOUDF_B2BH_2 */
    uint8_t dyn_loudf_a1t_2[2];     /* id=662 off=756 type=1 DYN_LOUDF_A1T_2 */
    uint8_t dyn_loudf_a2t_2[2];     /* id=663 off=758 type=1 DYN_LOUDF_A2T_2 */
    uint8_t dyn_loudf_b0t_2[2];     /* id=664 off=760 type=1 DYN_LOUDF_B0T_2 */
    uint8_t dyn_loudf_b1t_2[2];     /* id=665 off=762 type=1 DYN_LOUDF_B1T_2 */
    uint8_t dyn_loudf_b2t_2[2];     /* id=666 off=764 type=1 DYN_LOUDF_B2T_2 */
    uint8_t dyn_loudf_maxbstb_2[2]; /* id=667 off=766 type=1 DYN_LOUDF_MAXBSTB_2 */
    uint8_t dyn_loudf_maxbstt_2[2]; /* id=668 off=768 type=1 DYN_LOUDF_MAXBSTT_2 */
    uint8_t loudf_offsb_1[2];       /* id=669 off=770 type=1 LOUDF_OFFSB_1 */
    uint8_t loudf_kpbl_1[2];        /* id=670 off=772 type=1 LOUDF_KPBL_1 */
    uint8_t loudf_kpbh_1[2];        /* id=671 off=774 type=1 LOUDF_KPBH_1 */
    uint8_t loudf_kmbl_1[2];        /* id=672 off=776 type=1 LOUDF_KMBL_1 */
    uint8_t loudf_kmbh_1[2];        /* id=673 off=778 type=1 LOUDF_KMBH_1 */
    uint8_t loudf_offst_1[2];       /* id=674 off=780 type=1 LOUDF_OFFST_1 */
    uint8_t loudf_kptl_1[2];        /* id=675 off=782 type=1 LOUDF_KPTL_1 */
    uint8_t loudf_kpth_1[2];        /* id=676 off=784 type=1 LOUDF_KPTH_1 */
    uint8_t loudf_kmtl_1[2];        /* id=677 off=786 type=1 LOUDF_KMTL_1 */
    uint8_t loudf_kmth_1[2];        /* id=678 off=788 type=1 LOUDF_KMTH_1 */
    uint8_t loudf_gchancorrect_1[2]; /* id=679 off=790 type=1 LOUDF_GCHANCORRECT_1 */
    uint8_t loudf_offsb_2[2];       /* id=680 off=792 type=1 LOUDF_OFFSB_2 */
    uint8_t loudf_kpbl_2[2];        /* id=681 off=794 type=1 LOUDF_KPBL_2 */
    uint8_t loudf_kpbh_2[2];        /* id=682 off=796 type=1 LOUDF_KPBH_2 */
    uint8_t loudf_kmbl_2[2];        /* id=683 off=798 type=1 LOUDF_KMBL_2 */
    uint8_t loudf_kmbh_2[2];        /* id=684 off=800 type=1 LOUDF_KMBH_2 */
    uint8_t loudf_offst_2[2];       /* id=685 off=802 type=1 LOUDF_OFFST_2 */
    uint8_t loudf_kptl_2[2];        /* id=686 off=804 type=1 LOUDF_KPTL_2 */
    uint8_t loudf_kpth_2[2];        /* id=687 off=806 type=1 LOUDF_KPTH_2 */
    uint8_t loudf_kmtl_2[2];        /* id=688 off=808 type=1 LOUDF_KMTL_2 */
    uint8_t loudf_kmth_2[2];        /* id=689 off=810 type=1 LOUDF_KMTH_2 */
    uint8_t loudf_gchancorrect_2[2]; /* id=690 off=812 type=1 LOUDF_GCHANCORRECT_2 */
    uint8_t chg_max_f;               /* id=691 off=814 type=1 CHG_MAX_F */
    uint8_t chg_max_r;               /* id=692 off=815 type=1 CHG_MAX_R */
    uint8_t chgain_fl;               /* id=693 off=816 type=1 CHGAIN_FL */
    uint8_t chgain_fr;               /* id=694 off=817 type=1 CHGAIN_FR */
    uint8_t chgain_rl;               /* id=695 off=818 type=1 CHGAIN_RL */
    uint8_t chgain_rr;               /* id=696 off=819 type=1 CHGAIN_RR */
    uint8_t x_fclim_mingainfr[4];   /* id=697 off=820 type=1 X_FCLIM_MINGAINFR */
    uint8_t y_fclim_atthfr[2];      /* id=698 off=824 type=1 Y_FCLIM_ATTHFR */
    uint8_t y_fclim_attlfr[2];      /* id=699 off=826 type=1 Y_FCLIM_ATTLFR */
    uint8_t y_fclim_dechfr[2];      /* id=700 off=828 type=1 Y_FCLIM_DECHFR */
    uint8_t y_fclim_declfr[2];      /* id=701 off=830 type=1 Y_FCLIM_DECLFR */
    uint8_t addgain_f;               /* id=702 off=832 type=1 ADDGAIN_F */
    uint8_t addgain_r[3];           /* id=703 off=833 type=1 ADDGAIN_R */
    uint8_t eq_sw_version[4];       /* id=704 off=836 type=1 EQ_SW_VERSION */
    uint8_t lf_level_adjustment[2]; /* id=705 off=840 type=1 LF_LEVEL_ADJUSTMENT */
    uint8_t rf_level_adjustment[2]; /* id=706 off=842 type=1 RF_LEVEL_ADJUSTMENT */
    uint8_t lr_level_adjustment[2]; /* id=707 off=844 type=1 LR_LEVEL_ADJUSTMENT */
    uint8_t rr_level_adjustment[2]; /* id=708 off=846 type=1 RR_LEVEL_ADJUSTMENT */
    uint8_t loudness_offset[2];     /* id=709 off=848 type=1 LOUDNESS_OFFSET */
    uint8_t distortion_management_enable[2]; /* id=710 off=850 type=1 DISTORTION_MANAGEMENT_ENABLE */
    uint8_t distortion_management_coefficient_0[2]; /* id=711 off=852 type=1 DISTORTION_MANAGEMENT_COEFFICIENT_0 */
    uint8_t distortion_management_coefficient_1[2]; /* id=712 off=854 type=1 DISTORTION_MANAGEMENT_COEFFICIENT_1 */
    uint8_t distortion_management_coefficient_2[2]; /* id=713 off=856 type=1 DISTORTION_MANAGEMENT_COEFFICIENT_2 */
    uint8_t distortion_management_coefficient_3[2]; /* id=714 off=858 type=1 DISTORTION_MANAGEMENT_COEFFICIENT_3 */
    uint8_t distortion_management_coefficient_4[2]; /* id=715 off=860 type=1 DISTORTION_MANAGEMENT_COEFFICIENT_4 */
    uint8_t distortion_management_coefficient_5[2]; /* id=716 off=862 type=1 DISTORTION_MANAGEMENT_COEFFICIENT_5 */
    uint8_t distortion_management_coefficient_6[2]; /* id=717 off=864 type=1 DISTORTION_MANAGEMENT_COEFFICIENT_6 */
    uint8_t distortion_management_coefficient_7[2]; /* id=718 off=866 type=1 DISTORTION_MANAGEMENT_COEFFICIENT_7 */
    uint8_t distortion_management_coefficient_8[2]; /* id=719 off=868 type=1 DISTORTION_MANAGEMENT_COEFFICIENT_8 */
    uint8_t distortion_management_coefficient_9[2]; /* id=720 off=870 type=1 DISTORTION_MANAGEMENT_COEFFICIENT_9 */
    uint8_t distortion_management_coefficient_10[2]; /* id=721 off=872 type=1 DISTORTION_MANAGEMENT_COEFFICIENT_10 */
    uint8_t distortion_management_coefficient_11[2]; /* id=722 off=874 type=1 DISTORTION_MANAGEMENT_COEFFICIENT_11 */
    uint8_t distortion_management_coefficient_12[2]; /* id=723 off=876 type=1 DISTORTION_MANAGEMENT_COEFFICIENT_12 */
    uint8_t distortion_management_coefficient_13[2]; /* id=724 off=878 type=1 DISTORTION_MANAGEMENT_COEFFICIENT_13 */
    uint8_t distortion_management_coefficient_14[2]; /* id=725 off=880 type=1 DISTORTION_MANAGEMENT_COEFFICIENT_14 */
    uint8_t distortion_management_coefficient_15[2]; /* id=726 off=882 type=1 DISTORTION_MANAGEMENT_COEFFICIENT_15 */
    uint8_t qwaaecswitch;            /* id=727 off=884 type=1 QWAAECSWITCH */
    uint8_t qwaagcswitch;            /* id=728 off=885 type=1 QWAAGCSWITCH */
    uint8_t qwadiagswitch;           /* id=729 off=886 type=1 QWADIAGSWITCH */
    uint8_t qwahfeswitch;            /* id=730 off=887 type=1 QWAHFESWITCH */
    uint8_t qwamixfiltswitch;        /* id=731 off=888 type=1 QWAMIXFILTSWITCH */
    uint8_t qwamixswitch;            /* id=732 off=889 type=1 QWAMIXSWITCH */
    uint8_t qwanrswitch;             /* id=733 off=890 type=1 QWANRSWITCH */
    uint8_t qwaopmode;               /* id=734 off=891 type=1 QWAOPMODE */
    uint8_t qwapassthruswitch;       /* id=735 off=892 type=1 QWAPASSTHRUSWITCH */
    uint8_t qwarecswitch;            /* id=736 off=893 type=1 QWARECSWITCH */
    uint8_t qwarecvagcswitch;        /* id=737 off=894 type=1 QWARECVAGCSWITCH */
    uint8_t qwarecvbweswitch;        /* id=738 off=895 type=1 QWARECVBWESWITCH */
    uint8_t qwarecvdlcswitch;        /* id=739 off=896 type=1 QWARECVDLCSWITCH */
    uint8_t qwarecvdtfswitch;        /* id=740 off=897 type=1 QWARECVDTFSWITCH */
    uint8_t qwarecvensswitch;        /* id=741 off=898 type=1 QWARECVENSSWITCH */
    uint8_t qwarecveqswitch;         /* id=742 off=899 type=1 QWARECVEQSWITCH */
    uint8_t qwarecvmuteswitch;       /* id=743 off=900 type=1 QWARECVMUTESWITCH */
    uint8_t qwasenddyneqswitch;      /* id=744 off=901 type=1 QWASENDDYNEQSWITCH */
    uint8_t qwasendeqswitch;         /* id=745 off=902 type=1 QWASENDEQSWITCH */
    uint8_t qwasendmuteswitch;       /* id=746 off=903 type=1 QWASENDMUTESWITCH */
    uint8_t qwawndbmode;             /* id=747 off=904 type=1 QWAWNDBMODE */
    uint8_t qwawndbswitch;           /* id=748 off=905 type=1 QWAWNDBSWITCH */
    uint8_t qwaaecfiltlen[2];       /* id=749 off=906 type=1 QWAAECFILTLEN */
    uint8_t qwaframeshiftin[2];     /* id=750 off=908 type=1 QWAFRAMESHIFTIN */
    uint8_t qwahfeextent[2];        /* id=751 off=910 type=1 QWAHFEEXTENT */
    uint8_t qwamaxfreqproc[2];      /* id=752 off=912 type=1 QWAMAXFREQPROC */
    uint8_t qwamicincnt[2];         /* id=753 off=914 type=1 QWAMICINCNT */
    uint8_t qwancparams[10];         /* id=754 off=916 type=5 QWANCPARAMS */
    uint8_t qwanratten[2];          /* id=755 off=926 type=1 QWANRATTEN */
    uint8_t qwarecsuppress[2];      /* id=756 off=928 type=1 QWARECSUPPRESS */
    uint8_t qwarecvagcamptgts[4];   /* id=757 off=930 type=2 QWARECVAGCAMPTGTS */
    uint8_t qwarecvagcgainvals[6];  /* id=758 off=934 type=3 QWARECVAGCGAINVALS */
    uint8_t qwarecvagcmaxrates[4];  /* id=759 off=940 type=2 QWARECVAGCMAXRATES */
    uint8_t qwarecvgain[2];         /* id=760 off=944 type=1 QWARECVGAIN */
    uint8_t qwarecvincnt[2];        /* id=761 off=946 type=1 QWARECVINCNT */
    uint8_t qwarecvlimitthresh[2];  /* id=762 off=948 type=1 QWARECVLIMITTHRESH */
    uint8_t qwarecvparameqnodes[30]; /* id=763 off=950 type=15 QWARECVPARAMEQNODES */
    uint8_t qwarecvsampleratein[2]; /* id=764 off=980 type=1 QWARECVSAMPLERATEIN */
    uint8_t qwarefdelay[2];         /* id=765 off=982 type=1 QWAREFDELAY */
    uint8_t qwarefmaxdelay[2];      /* id=766 off=984 type=1 QWAREFMAXDELAY */
    uint8_t qwarefsampleratein[2];  /* id=767 off=986 type=1 QWAREFSAMPLERATEIN */
    uint8_t qwasampleratein[2];     /* id=768 off=988 type=1 QWASAMPLERATEIN */
    uint8_t qwasendagcmaxrates[4];  /* id=769 off=990 type=2 QWASENDAGCMAXRATES */
    uint8_t qwasendagcamptgts[4];   /* id=770 off=994 type=2 QWASENDAGCAMPTGTS */
    uint8_t qwasendagcgainvals[6];  /* id=771 off=998 type=3 QWASENDAGCGAINVALS */
    uint8_t qwasenddyneqminmaxsnr[4]; /* id=772 off=1004 type=2 QWASENDDYNEQMINMAXSNR */
    uint8_t qwasendgain[2];         /* id=773 off=1008 type=1 QWASENDGAIN */
    uint8_t qwasendlimitthresh[2];  /* id=774 off=1010 type=1 QWASENDLIMITTHRESH */
    uint8_t qwasendparameq2nodes[30]; /* id=775 off=1012 type=15 QWASENDPARAMEQ2NODES */
    uint8_t qwasendparameqnodes[30]; /* id=776 off=1042 type=15 QWASENDPARAMEQNODES */
    uint8_t qwawndbsuppress;         /* id=777 off=1072 type=1 QWAWNDBSUPPRESS */
};

/* category 3 (lighting) -- 31 fields from SS_TSI's embedded schema (ids 778-808); 270 bytes */
struct V850FakeCalLightingData {
    uint8_t header[14];        /* offset 0-13, contents unconfirmed */
    uint8_t calibrate_lighting[2];              /* id=778 off=14 type=1 CALIBRATE_LIGHTING */
    uint8_t main_disp_bright_inp_tbl[20];       /* id=779 off=16 type=19 MAIN_DISP_BRIGHT_INP_TBL */
    uint8_t main_disp_bright_outp_tbl[38];      /* id=780 off=36 type=19 MAIN_DISP_BRIGHT_OUTP_TBL */
    uint8_t main_disp_failsoft[2];              /* id=781 off=74 type=1 MAIN_DISP_FAILSOFT */
    uint8_t dim_main_disp_daytime[2];           /* id=782 off=76 type=1 DIM_MAIN_DISP_DAYTIME */
    uint8_t main_disp_lag_fil_le_thresh[2];     /* id=783 off=78 type=1 MAIN_DISP_LAG_FIL_LE_THRESH */
    uint8_t main_disp_lag_fil_const[2];         /* id=784 off=80 type=1 MAIN_DISP_LAG_FIL_CONST */
    uint8_t led_backlt_bright_inp_tbl[20];      /* id=785 off=82 type=19 LED_BACKLT_BRIGHT_INP_TBL */
    uint8_t led_backlt_outp_tbl[38];            /* id=786 off=102 type=19 LED_BACKLT_OUTP_TBL */
    uint8_t led_backlt_failsoft[2];             /* id=787 off=140 type=1 LED_BACKLT_FAILSOFT */
    uint8_t led_backlt_lag_fil_le_thresh[2];    /* id=788 off=142 type=1 LED_BACKLT_LAG_FIL_LE_THRESH */
    uint8_t led_backlt_lag_fil_const[2];        /* id=789 off=144 type=1 LED_BACKLT_LAG_FIL_CONST */
    uint8_t aux_col_bright_inp_tbl[20];         /* id=790 off=146 type=19 AUX_COL_BRIGHT_INP_TBL */
    uint8_t aux_col_bright_outp_tbl[38];        /* id=791 off=166 type=19 AUX_COL_BRIGHT_OUTP_TBL */
    uint8_t aux_col_failsoft[2];                /* id=792 off=204 type=1 AUX_COL_FAILSOFT */
    uint8_t aux_col_disp_daytime[2];            /* id=793 off=206 type=1 AUX_COL_DISP_DAYTIME */
    uint8_t aux_col_lag_fil_le_thresh[2];       /* id=794 off=208 type=1 AUX_COL_LAG_FIL_LE_THRESH */
    uint8_t aux_col_lag_fil_const[2];           /* id=795 off=210 type=1 AUX_COL_LAG_FIL_CONST */
    uint8_t aux_brightness_select;              /* id=796 off=212 type=1 AUX_BRIGHTNESS_SELECT */
    uint8_t welcome_light;                      /* id=797 off=213 type=1 WELCOME_LIGHT */
    uint8_t welcome_light_timeout;              /* id=798 off=214 type=1 WELCOME_LIGHT_TIMEOUT */
    uint8_t welcome_light_big_timeout;          /* id=799 off=215 type=1 WELCOME_LIGHT_BIG_TIMEOUT */
    uint8_t night_panel_mode_enable;            /* id=800 off=216 type=1 NIGHT_PANEL_MODE_ENABLE */
    uint8_t night_panel_break_through_timer;    /* id=801 off=217 type=1 NIGHT_PANEL_BREAK_THROUGH_TIMER */
    uint8_t night_panel_display_illumination_slew_rate[2];/* id=802 off=218 type=1 NIGHT_PANEL_DISPLAY_ILLUMINATION_SLEW_RATE */
    uint8_t lighting_sw_version[4];             /* id=803 off=220 type=1 LIGHTING_SW_VERSION */
    uint8_t navigation_display_off_feature[2];  /* id=804 off=224 type=1 NAVIGATION_DISPLAY_OFF_FEATURE */
    uint8_t main_disp_failsoft_daytime[2];      /* id=805 off=226 type=1 MAIN_DISP_FAILSOFT_DAYTIME */
    uint8_t main_disp_lag_fil_le_thresh_daytime[2];/* id=806 off=228 type=1 MAIN_DISP_LAG_FIL_LE_THRESH_DAYTIME */
    uint8_t main_disp_lag_fil_const_daytime[2]; /* id=807 off=230 type=1 MAIN_DISP_LAG_FIL_CONST_DAYTIME */
    uint8_t main_disp_bright_outp_daytime_tbl[38];/* id=808 off=232 type=19 MAIN_DISP_BRIGHT_OUTP_DAYTIME_TBL */
};

/* category 4 (system) -- 507 fields from SS_TSI's embedded schema (ids 809-1315); 818 bytes */
struct V850FakeCalSystemData {
    uint8_t header[14];        /* offset 0-13, contents unconfirmed */
    uint8_t calibrate_systems[2];               /* id=809 off=14 type=1 CALIBRATE_SYSTEMS */
    uint8_t cgi_highspeed_tresponse_max;        /* id=810 off=16 type=1 CGI_HIGHSPEED_TRESPONSE_MAX */
    uint8_t cgi_lowspeed_tresponse_max;         /* id=811 off=17 type=1 CGI_LOWSPEED_TRESPONSE_MAX */
    uint8_t cgi_reset_threshold_count;          /* id=812 off=18 type=1 CGI_RESET_THRESHOLD_COUNT */
    uint8_t cgi_fp_reset_delay;                 /* id=813 off=19 type=1 CGI_FP_RESET_DELAY */
    uint8_t cgi_display_power_on_time;          /* id=814 off=20 type=1 CGI_DISPLAY_POWER_ON_TIME */
    uint8_t cntr_stack_wake_false_counter_threshold;/* id=815 off=21 type=1 CNTR_STACK_WAKE_FALSE_COUNTER_THRESHOLD */
    uint8_t bus_off_recovery_delay_time;        /* id=816 off=22 type=1 BUS_OFF_RECOVERY_DELAY_TIME */
    uint8_t vnmf_periodic_rate;                 /* id=817 off=23 type=1 VNMF_PERIODIC_RATE */
    uint8_t node_comm_active_periodic_rate;     /* id=818 off=24 type=1 NODE_COMM_ACTIVE_PERIODIC_RATE */
    uint8_t enable_tx_module_substituion_status;/* id=819 off=25 type=1 ENABLE_TX_MODULE_SUBSTITUION_STATUS */
    uint8_t enable_tx_infotainment_operation_allo;/* id=820 off=26 type=1 ENABLE_TX_INFOTAINMENT_OPERATION_ALLO */
    uint8_t enable_tx_chime_command;            /* id=821 off=27 type=1 ENABLE_TX_CHIME_COMMAND */
    uint8_t enable_tx_chime_status;             /* id=822 off=28 type=1 ENABLE_TX_CHIME_STATUS */
    uint8_t enable_tx_pers_chime_status;        /* id=823 off=29 type=1 ENABLE_TX_PERS_CHIME_STATUS */
    uint8_t enable_tx_time_of_day;              /* id=824 off=30 type=1 ENABLE_TX_TIME_OF_DAY */
    uint8_t enable_tx_audio_master_amplifier_comm;/* id=825 off=31 type=1 ENABLE_TX_AUDIO_MASTER_AMPLIFIER_COMM */
    uint8_t enable_tx_audio_master_amplifier_sett;/* id=826 off=32 type=1 ENABLE_TX_AUDIO_MASTER_AMPLIFIER_SETT */
    uint8_t enable_tx_audio_master_amplifier_mute;/* id=827 off=33 type=1 ENABLE_TX_AUDIO_MASTER_AMPLIFIER_MUTE */
    uint8_t enable_tx_audio_master_arbitration_co;/* id=828 off=34 type=1 ENABLE_TX_AUDIO_MASTER_ARBITRATION_CO */
    uint8_t enable_tx_phone_dial_command_1;     /* id=829 off=35 type=1 ENABLE_TX_PHONE_DIAL_COMMAND_1 */
    uint8_t enable_tx_phone_dial_command_2;     /* id=830 off=36 type=1 ENABLE_TX_PHONE_DIAL_COMMAND_2 */
    uint8_t enable_tx_auxiliary_nav_data_display;/* id=831 off=37 type=1 ENABLE_TX_AUXILIARY_NAV_DATA_DISPLAY */
    uint8_t enable_tx_audio_master_amplifier_cont;/* id=832 off=38 type=1 ENABLE_TX_AUDIO_MASTER_AMPLIFIER_CONT */
    uint8_t enable_tx_remote_change_command;    /* id=833 off=39 type=1 ENABLE_TX_REMOTE_CHANGE_COMMAND */
    uint8_t enable_tx_advanced_remote_receiver_co;/* id=834 off=40 type=1 ENABLE_TX_ADVANCED_REMOTE_RECEIVER_CO */
    uint8_t enable_tx_voice_recognition_status; /* id=835 off=41 type=1 ENABLE_TX_VOICE_RECOGNITION_STATUS */
    uint8_t enable_tx_rear_seat_audio_status;   /* id=836 off=42 type=1 ENABLE_TX_REAR_SEAT_AUDIO_STATUS */
    uint8_t enable_tx_remote_receiver_control;  /* id=837 off=43 type=1 ENABLE_TX_REMOTE_RECEIVER_CONTROL */
    uint8_t enable_tx_onstar_voice_prompt_status;/* id=838 off=44 type=1 ENABLE_TX_ONSTAR_VOICE_PROMPT_STATUS */
    uint8_t enable_tx_uudt_resp_rom_irc_chm;    /* id=839 off=45 type=1 ENABLE_TX_UUDT_RESP_ROM_IRC_CHM */
    uint8_t enable_tx_vnmf_irc_chm;             /* id=840 off=46 type=1 ENABLE_TX_VNMF_IRC_CHM */
    uint8_t enable_rx_system_power_mode;        /* id=841 off=47 type=1 ENABLE_RX_SYSTEM_POWER_MODE */
    uint8_t enable_rx_system_power_mode_backup; /* id=842 off=48 type=1 ENABLE_RX_SYSTEM_POWER_MODE_BACKUP */
    uint8_t enable_rx_chime_command;            /* id=843 off=49 type=1 ENABLE_RX_CHIME_COMMAND */
    uint8_t enable_rx_chime_status;             /* id=844 off=50 type=1 ENABLE_RX_CHIME_STATUS */
    uint8_t enable_rx_dimming_information;      /* id=845 off=51 type=1 ENABLE_RX_DIMMING_INFORMATION */
    uint8_t enable_rx_vin_digits_2_to_9;        /* id=846 off=52 type=1 ENABLE_RX_VIN_DIGITS_2_TO_9 */
    uint8_t enable_rx_vin_digits_10_to_17;      /* id=847 off=53 type=1 ENABLE_RX_VIN_DIGITS_10_TO_17 */
    uint8_t enable_rx_hs_device_information;    /* id=848 off=54 type=1 ENABLE_RX_HS_DEVICE_INFORMATION */
    uint8_t enable_rx_display_measurement_system;/* id=849 off=55 type=1 ENABLE_RX_DISPLAY_MEASUREMENT_SYSTEM */
    uint8_t enable_rx_driver_door_status;       /* id=850 off=56 type=1 ENABLE_RX_DRIVER_DOOR_STATUS */
    uint8_t enable_rx_passenger_door_status;    /* id=851 off=57 type=1 ENABLE_RX_PASSENGER_DOOR_STATUS */
    uint8_t enable_rx_left_rear_door_status;    /* id=852 off=58 type=1 ENABLE_RX_LEFT_REAR_DOOR_STATUS */
    uint8_t enable_rx_right_rear_door_status;   /* id=853 off=59 type=1 ENABLE_RX_RIGHT_REAR_DOOR_STATUS */
    uint8_t enable_rx_transmission_gear_informati;/* id=854 off=60 type=1 ENABLE_RX_TRANSMISSION_GEAR_INFORMATI */
    uint8_t enable_rx_vehicle_speed_infrmation; /* id=855 off=61 type=1 ENABLE_RX_VEHICLE_SPEED_INFRMATION */
    uint8_t enable_rx_pers_chime_request;       /* id=856 off=62 type=1 ENABLE_RX_PERS_CHIME_REQUEST */
    uint8_t enable_rx_steering_wheel_angle;     /* id=857 off=63 type=1 ENABLE_RX_STEERING_WHEEL_ANGLE */
    uint8_t enable_rx_digital_audio_receiver_stat;/* id=858 off=64 type=1 ENABLE_RX_DIGITAL_AUDIO_RECEIVER_STAT */
    uint8_t enable_rx_rear_seat_entertainment_sta;/* id=859 off=65 type=1 ENABLE_RX_REAR_SEAT_ENTERTAINMENT_STA */
    uint8_t enable_rx_personalization_information;/* id=860 off=66 type=1 ENABLE_RX_PERSONALIZATION_INFORMATION */
    uint8_t enable_rx_usdt_rq_to_all_ls_ecus;   /* id=861 off=67 type=1 ENABLE_RX_USDT_RQ_TO_ALL_LS_ECUS */
    uint8_t enable_rx_phone_status;             /* id=862 off=68 type=1 ENABLE_RX_PHONE_STATUS */
    uint8_t enable_rx_auxiliary_nav_data_display;/* id=863 off=69 type=1 ENABLE_RX_AUXILIARY_NAV_DATA_DISPLAY */
    uint8_t enable_rx_audio_amplifier_status;   /* id=864 off=70 type=1 ENABLE_RX_AUDIO_AMPLIFIER_STATUS */
    uint8_t enable_rx_rear_seat_audio_command_1;/* id=865 off=71 type=1 ENABLE_RX_REAR_SEAT_AUDIO_COMMAND_1 */
    uint8_t enable_rx_remote_changer_status;    /* id=866 off=72 type=1 ENABLE_RX_REMOTE_CHANGER_STATUS */
    uint8_t enable_rx_remote_change_media_status;/* id=867 off=73 type=1 ENABLE_RX_REMOTE_CHANGE_MEDIA_STATUS */
    uint8_t enable_rx_audio_source_status;      /* id=868 off=74 type=1 ENABLE_RX_AUDIO_SOURCE_STATUS */
    uint8_t enable_rx_remote_receiver_status;   /* id=869 off=75 type=1 ENABLE_RX_REMOTE_RECEIVER_STATUS */
    uint8_t enable_rx_remote_receiver_channel_sta;/* id=870 off=76 type=1 ENABLE_RX_REMOTE_RECEIVER_CHANNEL_STA */
    uint8_t enable_rx_remote_receiver_preset_info;/* id=871 off=77 type=1 ENABLE_RX_REMOTE_RECEIVER_PRESET_INFO */
    uint8_t enable_rx_remote_receiver_status_2; /* id=872 off=78 type=1 ENABLE_RX_REMOTE_RECEIVER_STATUS_2 */
    uint8_t enable_rx_onstar_voice_prompt_request;/* id=873 off=79 type=1 ENABLE_RX_ONSTAR_VOICE_PROMPT_REQUEST */
    uint8_t enable_rx_onstar_min_digits_1_15;   /* id=874 off=80 type=1 ENABLE_RX_ONSTAR_MIN_DIGITS_1_15 */
    uint8_t enable_rx_onstar_min_digits_16_30;  /* id=875 off=81 type=1 ENABLE_RX_ONSTAR_MIN_DIGITS_16_30 */
    uint8_t enable_rx_usdt_req_to_irc_chm;      /* id=876 off=82 type=1 ENABLE_RX_USDT_REQ_TO_IRC_CHM */
    uint8_t steering_wheel_control_map_voice_ptt_answer_call;/* id=877 off=83 type=1 STEERING_WHEEL_CONTROL_MAP_VOICE_PTT_ANSWER_CALL */
    uint8_t steering_wheel_control_map_volume_plus;/* id=878 off=84 type=1 STEERING_WHEEL_CONTROL_MAP_VOLUME_PLUS */
    uint8_t steering_wheel_control_map_volume_minus;/* id=879 off=85 type=1 STEERING_WHEEL_CONTROL_MAP_VOLUME_MINUS */
    uint8_t steering_wheel_control_map_source;  /* id=880 off=86 type=1 STEERING_WHEEL_CONTROL_MAP_SOURCE */
    uint8_t steering_wheel_control_map_next;    /* id=881 off=87 type=1 STEERING_WHEEL_CONTROL_MAP_NEXT */
    uint8_t steering_wheel_control_map_previous;/* id=882 off=88 type=1 STEERING_WHEEL_CONTROL_MAP_PREVIOUS */
    uint8_t steering_wheel_control_map_mute_end_reject_call;/* id=883 off=89 type=1 STEERING_WHEEL_CONTROL_MAP_MUTE_END_REJECT_CALL */
    uint8_t hvac_radio_display_enable;          /* id=884 off=90 type=1 HVAC_RADIO_DISPLAY_ENABLE */
    uint8_t accessory_power_timer;              /* id=885 off=91 type=1 ACCESSORY_POWER_TIMER */
    uint8_t rsa_present;                        /* id=886 off=92 type=1 RSA_PRESENT */
    uint8_t rsa_amp_mute_time;                  /* id=887 off=93 type=1 RSA_AMP_MUTE_TIME */
    uint8_t tv_tuner_present;                   /* id=888 off=94 type=1 TV_TUNER_PRESENT */
    uint8_t dmb_present;                        /* id=889 off=95 type=1 DMB_PRESENT */
    uint8_t dab_present;                        /* id=890 off=96 type=1 DAB_PRESENT */
    uint8_t am_fm_antenna_type;                 /* id=891 off=97 type=1 AM_FM_ANTENNA_TYPE */
    uint8_t phone_support;                      /* id=892 off=98 type=1 PHONE_SUPPORT */
    uint8_t xm_disable;                         /* id=893 off=99 type=1 XM_DISABLE */
    uint8_t xm_album_art_options_menu;          /* id=894 off=100 type=1 XM_ALBUM_ART_OPTIONS_MENU */
    uint8_t pdi_enabled;                        /* id=895 off=101 type=1 PDI_ENABLED */
    uint8_t microphone_type;                    /* id=896 off=102 type=1 MICROPHONE_TYPE */
    uint8_t phone_mute_line_delay_transition;   /* id=897 off=103 type=1 PHONE_MUTE_LINE_DELAY_TRANSITION */
    uint8_t personalization_enable;             /* id=898 off=104 type=1 PERSONALIZATION_ENABLE */
    uint8_t pers_display_mod_enable;            /* id=899 off=105 type=1 PERS_DISPLAY_MOD_ENABLE */
    uint8_t driver_id_enable;                   /* id=900 off=106 type=1 DRIVER_ID_ENABLE */
    uint8_t deleted__pers_menu_no_act_timeout;  /* id=901 off=107 type=1 DELETED__PERS_MENU_NO_ACT_TIMEOUT */
    uint8_t temperature_regulation;             /* id=902 off=108 type=1 TEMPERATURE_REGULATION */
    uint8_t volume_reduction_level_1;           /* id=903 off=109 type=1 VOLUME_REDUCTION_LEVEL_1 */
    uint8_t volume_reduction_level_2;           /* id=904 off=110 type=1 VOLUME_REDUCTION_LEVEL_2 */
    uint8_t volume_reduction_level_3;           /* id=905 off=111 type=1 VOLUME_REDUCTION_LEVEL_3 */
    uint8_t volume_reduction_level_4;           /* id=906 off=112 type=1 VOLUME_REDUCTION_LEVEL_4 */
    uint8_t volume_reduction_level_5;           /* id=907 off=113 type=1 VOLUME_REDUCTION_LEVEL_5 */
    uint8_t volume_reduction_level_6;           /* id=908 off=114 type=1 VOLUME_REDUCTION_LEVEL_6 */
    uint8_t pwm_fan_level1;                     /* id=909 off=115 type=1 PWM_FAN_LEVEL1 */
    uint8_t pwm_fan_level2;                     /* id=910 off=116 type=1 PWM_FAN_LEVEL2 */
    uint8_t pwm_fan_level3;                     /* id=911 off=117 type=1 PWM_FAN_LEVEL3 */
    uint8_t pwm_fan_level4;                     /* id=912 off=118 type=1 PWM_FAN_LEVEL4 */
    uint8_t pwm_fan_level5;                     /* id=913 off=119 type=1 PWM_FAN_LEVEL5 */
    uint8_t pwm_fan_level6;                     /* id=914 off=120 type=1 PWM_FAN_LEVEL6 */
    uint8_t t_sensor1_entry_level_1;            /* id=915 off=121 type=1 T_SENSOR1_ENTRY_LEVEL_1 */
    uint8_t t_sensor1_entry_level_2;            /* id=916 off=122 type=1 T_SENSOR1_ENTRY_LEVEL_2 */
    uint8_t t_sensor1_entry_level_3;            /* id=917 off=123 type=1 T_SENSOR1_ENTRY_LEVEL_3 */
    uint8_t t_sensor1_entry_level_4;            /* id=918 off=124 type=1 T_SENSOR1_ENTRY_LEVEL_4 */
    uint8_t t_sensor1_entry_level_5;            /* id=919 off=125 type=1 T_SENSOR1_ENTRY_LEVEL_5 */
    uint8_t t_sensor1_entry_level_6;            /* id=920 off=126 type=1 T_SENSOR1_ENTRY_LEVEL_6 */
    uint8_t t_sensor1_exit_level_1;             /* id=921 off=127 type=1 T_SENSOR1_EXIT_LEVEL_1 */
    uint8_t t_sensor1_exit_level_2;             /* id=922 off=128 type=1 T_SENSOR1_EXIT_LEVEL_2 */
    uint8_t t_sensor1_exit_level_3;             /* id=923 off=129 type=1 T_SENSOR1_EXIT_LEVEL_3 */
    uint8_t t_sensor1_exit_level_4;             /* id=924 off=130 type=1 T_SENSOR1_EXIT_LEVEL_4 */
    uint8_t t_sensor1_exit_level_5;             /* id=925 off=131 type=1 T_SENSOR1_EXIT_LEVEL_5 */
    uint8_t t_sensor1_exit_level_6;             /* id=926 off=132 type=1 T_SENSOR1_EXIT_LEVEL_6 */
    uint8_t t_sensor2_entry_level_1;            /* id=927 off=133 type=1 T_SENSOR2_ENTRY_LEVEL_1 */
    uint8_t t_sensor2_entry_level_2;            /* id=928 off=134 type=1 T_SENSOR2_ENTRY_LEVEL_2 */
    uint8_t t_sensor2_entry_level_3;            /* id=929 off=135 type=1 T_SENSOR2_ENTRY_LEVEL_3 */
    uint8_t t_sensor2_entry_level_4;            /* id=930 off=136 type=1 T_SENSOR2_ENTRY_LEVEL_4 */
    uint8_t t_sensor2_entry_level_5;            /* id=931 off=137 type=1 T_SENSOR2_ENTRY_LEVEL_5 */
    uint8_t t_sensor2_entry_level_6;            /* id=932 off=138 type=1 T_SENSOR2_ENTRY_LEVEL_6 */
    uint8_t t_sensor2_exit_level_1;             /* id=933 off=139 type=1 T_SENSOR2_EXIT_LEVEL_1 */
    uint8_t t_sensor2_exit_level_2;             /* id=934 off=140 type=1 T_SENSOR2_EXIT_LEVEL_2 */
    uint8_t t_sensor2_exit_level_3;             /* id=935 off=141 type=1 T_SENSOR2_EXIT_LEVEL_3 */
    uint8_t t_sensor2_exit_level_4;             /* id=936 off=142 type=1 T_SENSOR2_EXIT_LEVEL_4 */
    uint8_t t_sensor2_exit_level_5;             /* id=937 off=143 type=1 T_SENSOR2_EXIT_LEVEL_5 */
    uint8_t t_sensor2_exit_level_6;             /* id=938 off=144 type=1 T_SENSOR2_EXIT_LEVEL_6 */
    uint8_t decrement_volume_time;              /* id=939 off=145 type=1 DECREMENT_VOLUME_TIME */
    uint8_t increment_volume_time;              /* id=940 off=146 type=1 INCREMENT_VOLUME_TIME */
    uint8_t min_threshold_vol_avg_vol_calc;     /* id=941 off=147 type=1 MIN_THRESHOLD_VOL_AVG_VOL_CALC */
    uint8_t num_polled_samples_for_avg_vol_calc;/* id=942 off=148 type=1 NUM_POLLED_SAMPLES_FOR_AVG_VOL_CALC */
    uint8_t min_vol_level_vol_reduction;        /* id=943 off=149 type=1 MIN_VOL_LEVEL_VOL_REDUCTION */
    uint8_t display_config;                     /* id=944 off=150 type=1 DISPLAY_CONFIG */
    uint8_t odi_cust_fu40_ind01_enabled;        /* id=945 off=151 type=1 ODI_CUST_FU40_IND01_ENABLED */
    uint8_t odi_cust_fu40_ind02_enabled;        /* id=946 off=152 type=1 ODI_CUST_FU40_IND02_ENABLED */
    uint8_t odi_cust_fu40_ind03_enabled;        /* id=947 off=153 type=1 ODI_CUST_FU40_IND03_ENABLED */
    uint8_t odi_cust_fu40_ind04_enabled;        /* id=948 off=154 type=1 ODI_CUST_FU40_IND04_ENABLED */
    uint8_t odi_cust_fu40_ind05_enabled;        /* id=949 off=155 type=1 ODI_CUST_FU40_IND05_ENABLED */
    uint8_t odi_cust_fu40_ind06_enabled;        /* id=950 off=156 type=1 ODI_CUST_FU40_IND06_ENABLED */
    uint8_t odi_cust_fu40_ind07_enabled;        /* id=951 off=157 type=1 ODI_CUST_FU40_IND07_ENABLED */
    uint8_t odi_cust_fu40_ind08_enabled;        /* id=952 off=158 type=1 ODI_CUST_FU40_IND08_ENABLED */
    uint8_t odi_cust_fu41_ind01_enabled;        /* id=953 off=159 type=1 ODI_CUST_FU41_IND01_ENABLED */
    uint8_t odi_cust_fu41_ind02_enabled;        /* id=954 off=160 type=1 ODI_CUST_FU41_IND02_ENABLED */
    uint8_t odi_cust_fu41_ind03_enabled;        /* id=955 off=161 type=1 ODI_CUST_FU41_IND03_ENABLED */
    uint8_t odi_cust_fu41_ind04_enabled;        /* id=956 off=162 type=1 ODI_CUST_FU41_IND04_ENABLED */
    uint8_t odi_cust_fu41_ind05_enabled;        /* id=957 off=163 type=1 ODI_CUST_FU41_IND05_ENABLED */
    uint8_t odi_cust_fu41_ind06_enabled;        /* id=958 off=164 type=1 ODI_CUST_FU41_IND06_ENABLED */
    uint8_t odi_cust_fu41_ind07_enabled;        /* id=959 off=165 type=1 ODI_CUST_FU41_IND07_ENABLED */
    uint8_t odi_cust_fu42_ind01_enabled;        /* id=960 off=166 type=1 ODI_CUST_FU42_IND01_ENABLED */
    uint8_t odi_cust_fu42_ind02_enabled;        /* id=961 off=167 type=1 ODI_CUST_FU42_IND02_ENABLED */
    uint8_t odi_cust_fu42_ind03_enabled;        /* id=962 off=168 type=1 ODI_CUST_FU42_IND03_ENABLED */
    uint8_t odi_cust_fu42_ind04_enabled;        /* id=963 off=169 type=1 ODI_CUST_FU42_IND04_ENABLED */
    uint8_t odi_cust_fu42_ind05_enabled;        /* id=964 off=170 type=1 ODI_CUST_FU42_IND05_ENABLED */
    uint8_t odi_cust_fu42_ind06_enabled;        /* id=965 off=171 type=1 ODI_CUST_FU42_IND06_ENABLED */
    uint8_t odi_cust_fu42_ind07_enabled;        /* id=966 off=172 type=1 ODI_CUST_FU42_IND07_ENABLED */
    uint8_t odi_cust_fu42_ind08_enabled;        /* id=967 off=173 type=1 ODI_CUST_FU42_IND08_ENABLED */
    uint8_t odi_cust_fu42_ind09_enabled;        /* id=968 off=174 type=1 ODI_CUST_FU42_IND09_ENABLED */
    uint8_t odi_cust_fu42_ind10_enabled;        /* id=969 off=175 type=1 ODI_CUST_FU42_IND10_ENABLED */
    uint8_t odi_cust_fu42_ind11_enabled;        /* id=970 off=176 type=1 ODI_CUST_FU42_IND11_ENABLED */
    uint8_t odi_cust_fu43_ind01_enabled;        /* id=971 off=177 type=1 ODI_CUST_FU43_IND01_ENABLED */
    uint8_t odi_cust_fu43_ind02_enabled;        /* id=972 off=178 type=1 ODI_CUST_FU43_IND02_ENABLED */
    uint8_t odi_cust_fu43_ind03_enabled;        /* id=973 off=179 type=1 ODI_CUST_FU43_IND03_ENABLED */
    uint8_t odi_cust_fu44_ind01_enabled;        /* id=974 off=180 type=1 ODI_CUST_FU44_IND01_ENABLED */
    uint8_t odi_cust_fu44_ind02_enabled;        /* id=975 off=181 type=1 ODI_CUST_FU44_IND02_ENABLED */
    uint8_t odi_cust_fu44_ind03_enabled;        /* id=976 off=182 type=1 ODI_CUST_FU44_IND03_ENABLED */
    uint8_t odi_cust_fu44_ind04_enabled;        /* id=977 off=183 type=1 ODI_CUST_FU44_IND04_ENABLED */
    uint8_t odi_cust_fu44_ind05_enabled;        /* id=978 off=184 type=1 ODI_CUST_FU44_IND05_ENABLED */
    uint8_t odi_cust_fu44_ind06_enabled;        /* id=979 off=185 type=1 ODI_CUST_FU44_IND06_ENABLED */
    uint8_t odi_cust_fu44_ind07_enabled;        /* id=980 off=186 type=1 ODI_CUST_FU44_IND07_ENABLED */
    uint8_t odi_cust_fu44_ind08_enabled;        /* id=981 off=187 type=1 ODI_CUST_FU44_IND08_ENABLED */
    uint8_t odi_cust_fu44_ind09_enabled;        /* id=982 off=188 type=1 ODI_CUST_FU44_IND09_ENABLED */
    uint8_t odi_cust_fu44_ind10_enabled;        /* id=983 off=189 type=1 ODI_CUST_FU44_IND10_ENABLED */
    uint8_t odi_cust_fu44_ind11_enabled;        /* id=984 off=190 type=1 ODI_CUST_FU44_IND11_ENABLED */
    uint8_t odi_cust_fu44_ind12_enabled;        /* id=985 off=191 type=1 ODI_CUST_FU44_IND12_ENABLED */
    uint8_t odi_cust_fu44_ind13_enabled;        /* id=986 off=192 type=1 ODI_CUST_FU44_IND13_ENABLED */
    uint8_t odi_cust_fu44_ind14_enabled;        /* id=987 off=193 type=1 ODI_CUST_FU44_IND14_ENABLED */
    uint8_t odi_cust_fu45_ind01_enabled;        /* id=988 off=194 type=1 ODI_CUST_FU45_IND01_ENABLED */
    uint8_t odi_cust_fu45_ind02_enabled;        /* id=989 off=195 type=1 ODI_CUST_FU45_IND02_ENABLED */
    uint8_t odi_cust_fu45_ind03_enabled;        /* id=990 off=196 type=1 ODI_CUST_FU45_IND03_ENABLED */
    uint8_t odi_cust_fu45_ind04_enabled;        /* id=991 off=197 type=1 ODI_CUST_FU45_IND04_ENABLED */
    uint8_t odi_cust_fu45_ind05_enabled;        /* id=992 off=198 type=1 ODI_CUST_FU45_IND05_ENABLED */
    uint8_t odi_cust_fu45_ind06_enabled;        /* id=993 off=199 type=1 ODI_CUST_FU45_IND06_ENABLED */
    uint8_t odi_cust_fu45_ind07_enabled;        /* id=994 off=200 type=1 ODI_CUST_FU45_IND07_ENABLED */
    uint8_t odi_cust_fu46_ind01_enabled;        /* id=995 off=201 type=1 ODI_CUST_FU46_IND01_ENABLED */
    uint8_t odi_cust_fu46_ind02_enabled;        /* id=996 off=202 type=1 ODI_CUST_FU46_IND02_ENABLED */
    uint8_t odi_cust_fu46_ind03_enabled;        /* id=997 off=203 type=1 ODI_CUST_FU46_IND03_ENABLED */
    uint8_t odi_cust_fu46_ind04_enabled;        /* id=998 off=204 type=1 ODI_CUST_FU46_IND04_ENABLED */
    uint8_t odi_cust_fu47_ind01_enabled;        /* id=999 off=205 type=1 ODI_CUST_FU47_IND01_ENABLED */
    uint8_t odi_cust_fu48_ind01_enabled;        /* id=1000 off=206 type=1 ODI_CUST_FU48_IND01_ENABLED */
    uint8_t odi_cust_fu48_ind02_enabled;        /* id=1001 off=207 type=1 ODI_CUST_FU48_IND02_ENABLED */
    uint8_t odi_cust_fu50_ind01_enabled;        /* id=1002 off=208 type=1 ODI_CUST_FU50_IND01_ENABLED */
    uint8_t odi_cust_fu51_ind01_enabled;        /* id=1003 off=209 type=1 ODI_CUST_FU51_IND01_ENABLED */
    uint8_t time_shift_enable;                  /* id=1004 off=210 type=1 TIME_SHIFT_ENABLE */
    uint8_t time_shift_buffer;                  /* id=1005 off=211 type=1 TIME_SHIFT_BUFFER */
    uint8_t vin_relearn_en;                     /* id=1006 off=212 type=1 VIN_RELEARN_EN */
    uint8_t dtc__mask_byte1;                    /* id=1007 off=213 type=1 DTC__MASK_BYTE1 */
    uint8_t dtc__mask_byte2;                    /* id=1008 off=214 type=1 DTC__MASK_BYTE2 */
    uint8_t dtc__mask_byte3;                    /* id=1009 off=215 type=1 DTC__MASK_BYTE3 */
    uint8_t dtc__mask_byte4;                    /* id=1010 off=216 type=1 DTC__MASK_BYTE4 */
    uint8_t dtc__mask_byte5;                    /* id=1011 off=217 type=1 DTC__MASK_BYTE5 */
    uint8_t dtc__mask_byte6;                    /* id=1012 off=218 type=1 DTC__MASK_BYTE6 */
    uint8_t dtc__mask_byte7;                    /* id=1013 off=219 type=1 DTC__MASK_BYTE7 */
    uint8_t dtc__mask_byte8;                    /* id=1014 off=220 type=1 DTC__MASK_BYTE8 */
    uint8_t dtc__mask_byte9;                    /* id=1015 off=221 type=1 DTC__MASK_BYTE9 */
    uint8_t dtc__mask_byte10;                   /* id=1016 off=222 type=1 DTC__MASK_BYTE10 */
    uint8_t dtc__mask_byte11;                   /* id=1017 off=223 type=1 DTC__MASK_BYTE11 */
    uint8_t dtc__mask_byte12;                   /* id=1018 off=224 type=1 DTC__MASK_BYTE12 */
    uint8_t dtc__mask_byte13;                   /* id=1019 off=225 type=1 DTC__MASK_BYTE13 */
    uint8_t dtc__mask_byte14;                   /* id=1020 off=226 type=1 DTC__MASK_BYTE14 */
    uint8_t dtc__mask_byte15;                   /* id=1021 off=227 type=1 DTC__MASK_BYTE15 */
    uint8_t dynamic_data_retry_count;           /* id=1022 off=228 type=1 DYNAMIC_DATA_RETRY_COUNT */
    uint8_t xm_rip_enable;                      /* id=1023 off=229 type=1 XM_RIP_ENABLE */
    uint8_t cgi_version_type;                   /* id=1024 off=230 type=1 CGI_VERSION_TYPE */
    uint8_t hvac_odi_event_timeout;             /* id=1025 off=231 type=1 HVAC_ODI_EVENT_TIMEOUT */
    uint8_t dynamic_data_retry_timeout;         /* id=1026 off=232 type=1 DYNAMIC_DATA_RETRY_TIMEOUT */
    uint8_t moved_to_tuner_cal__dab_fm_linking_fm_quality_avg_factor;/* id=1027 off=233 type=1 MOVED_TO_TUNER_CAL__DAB_FM_LINKING_FM_QUALITY_AVG_FACTOR */
    uint8_t moved_to_tuner_cal__dab_fm_linking_fm_quality_threshold;/* id=1028 off=234 type=1 MOVED_TO_TUNER_CAL__DAB_FM_LINKING_FM_QUALITY_THRESHOLD */
    uint8_t moved_to_tuner_cal__dab_fm_linking_fm_quality_hysteresis;/* id=1029 off=235 type=1 MOVED_TO_TUNER_CAL__DAB_FM_LINKING_FM_QUALITY_HYSTERESIS */
    uint8_t enhanced_fan_handling_on_off;       /* id=1030 off=236 type=1 ENHANCED_FAN_HANDLING_ON_OFF */
    uint8_t bus_off_dtc_failure_count_ls;       /* id=1031 off=237 type=1 BUS_OFF_DTC_FAILURE_COUNT_LS */
    uint8_t bus_off_dtc_failure_count_ms;       /* id=1032 off=238 type=1 BUS_OFF_DTC_FAILURE_COUNT_MS */
    uint8_t bus_off_dtc_failure_timer_ls;       /* id=1033 off=239 type=1 BUS_OFF_DTC_FAILURE_TIMER_LS */
    uint8_t bus_off_dtc_failure_timer_ms;       /* id=1034 off=240 type=1 BUS_OFF_DTC_FAILURE_TIMER_MS */
    uint8_t net_list_movement_threshold;        /* id=1035 off=241 type=1 NET_LIST_MOVEMENT_THRESHOLD */
    uint8_t list_movement_time_window[2];       /* id=1036 off=242 type=1 LIST_MOVEMENT_TIME_WINDOW */
    uint8_t aa_rotary_end_threshold[4];         /* id=1037 off=244 type=1 AA_ROTARY_END_THRESHOLD */
    uint8_t system_sw_version[4];               /* id=1038 off=248 type=1 SYSTEM_SW_VERSION */
    uint8_t oat_display_enable;                 /* id=1039 off=252 type=1 OAT_DISPLAY_ENABLE */
    uint8_t list_repeat_time_threshold;         /* id=1040 off=253 type=1 LIST_REPEAT_TIME_THRESHOLD */
    uint8_t page_repeat_time_threshold;         /* id=1041 off=254 type=1 PAGE_REPEAT_TIME_THRESHOLD */
    uint8_t aa_pushbutton_end_threshold;        /* id=1042 off=255 type=1 AA_PUSHBUTTON_END_THRESHOLD */
    uint8_t aa_touchscreen_end_threshold;       /* id=1043 off=256 type=1 AA_TOUCHSCREEN_END_THRESHOLD */
    uint8_t alpha_acceleration_repeat_period;   /* id=1044 off=257 type=1 ALPHA_ACCELERATION_REPEAT_PERIOD */
    uint8_t alpha_acceleration_repeat_hold_time;/* id=1045 off=258 type=1 ALPHA_ACCELERATION_REPEAT_HOLD_TIME */
    uint8_t confirmation_beep_audio_feedback_customization_menu;/* id=1046 off=259 type=1 CONFIRMATION_BEEP_AUDIO_FEEDBACK_CUSTOMIZATION_MENU */
    uint8_t confirmation_beep_audio_feedback_status;/* id=1047 off=260 type=1 CONFIRMATION_BEEP_AUDIO_FEEDBACK_STATUS */
    uint8_t crank_handling;                     /* id=1048 off=261 type=1 CRANK_HANDLING */
    uint8_t fan_control;                        /* id=1049 off=262 type=1 FAN_CONTROL */
    uint8_t man_mode;                           /* id=1050 off=263 type=1 MAN_MODE */
    uint8_t touch_hvac_controls_active[21];     /* id=1051 off=264 type=21 TOUCH_HVAC_CONTROLS_ACTIVE */
    uint8_t touch_hvac_controls_function[21];   /* id=1052 off=285 type=21 TOUCH_HVAC_CONTROLS_FUNCTION */
    uint8_t hvac_controls_frame_leftbank[4];    /* id=1053 off=306 type=4 HVAC_CONTROLS_FRAME_LEFTBANK */
    uint8_t hvac_controls_frame_rightbank[4];   /* id=1054 off=310 type=4 HVAC_CONTROLS_FRAME_RIGHTBANK */
    uint8_t climatescreen_in_infobuttonqueue;   /* id=1055 off=314 type=1 CLIMATESCREEN_IN_INFOBUTTONQUEUE */
    uint8_t animation_startup_delay_timer;      /* id=1056 off=315 type=1 ANIMATION_STARTUP_DELAY_TIMER */
    uint8_t animation_last_frame_timer;         /* id=1057 off=316 type=1 ANIMATION_LAST_FRAME_TIMER */
    uint8_t welcome_animation_available;        /* id=1058 off=317 type=1 WELCOME_ANIMATION_AVAILABLE */
    uint8_t welcomeactive_audio_cue;            /* id=1059 off=318 type=1 WELCOMEACTIVE_AUDIO_CUE */
    uint8_t crankactive_audio_cue;              /* id=1060 off=319 type=1 CRANKACTIVE_AUDIO_CUE */
    uint8_t runactive_audio_cue;                /* id=1061 off=320 type=1 RUNACTIVE_AUDIO_CUE */
    uint8_t goodbyeactive_audio_cue;            /* id=1062 off=321 type=1 GOODBYEACTIVE_AUDIO_CUE */
    uint8_t audio_cue_mix_enable;               /* id=1063 off=322 type=1 AUDIO_CUE_MIX_ENABLE */
    uint8_t audio_cue_options_menu;             /* id=1064 off=323 type=1 AUDIO_CUE_OPTIONS_MENU */
    uint8_t audio_cue_delta_mix;                /* id=1065 off=324 type=1 AUDIO_CUE_DELTA_MIX */
    uint8_t schedule_update_timeout_timer;      /* id=1066 off=325 type=1 SCHEDULE_UPDATE_TIMEOUT_TIMER */
    uint8_t invalid_data_popup_timer;           /* id=1067 off=326 type=1 INVALID_DATA_POPUP_TIMER */
    uint8_t temp_overide_popup_timer;           /* id=1068 off=327 type=1 TEMP_OVERIDE_POPUP_TIMER */
    uint8_t todc_voltage_display;               /* id=1069 off=328 type=1 TODC_VOLTAGE_DISPLAY */
    uint8_t todc_feature_enable;                /* id=1070 off=329 type=1 TODC_FEATURE_ENABLE */
    uint8_t temp_overide_options_menu;          /* id=1071 off=330 type=1 TEMP_OVERIDE_OPTIONS_MENU */
    uint8_t mm_screen_popup_timer;              /* id=1072 off=331 type=1 MM_SCREEN_POPUP_TIMER */
    uint8_t powerflow_feature_enable;           /* id=1073 off=332 type=1 POWERFLOW_FEATURE_ENABLE */
    uint8_t energy_summary_popup_request_wait_timer;/* id=1074 off=333 type=1 ENERGY_SUMMARY_POPUP_REQUEST_WAIT_TIMER */
    uint8_t energy_summary_popup_display_timer; /* id=1075 off=334 type=1 ENERGY_SUMMARY_POPUP_DISPLAY_TIMER */
    uint8_t energy_summary_exit_popup_options_menu;/* id=1076 off=335 type=1 ENERGY_SUMMARY_EXIT_POPUP_OPTIONS_MENU */
    uint8_t energy_info_feature_enable[2];      /* id=1077 off=336 type=1 ENERGY_INFO_FEATURE_ENABLE */
    uint8_t max_allowed_fuel_economy_display[2];/* id=1078 off=338 type=1 MAX_ALLOWED_FUEL_ECONOMY_DISPLAY */
    uint8_t fuel_used_digits_displayed;         /* id=1079 off=340 type=1 FUEL_USED_DIGITS_DISPLAYED */
    uint8_t dynamic_data_retry_response_timer;  /* id=1080 off=341 type=1 DYNAMIC_DATA_RETRY_RESPONSE_TIMER */
    uint8_t critical_state_of_charge_enable;    /* id=1081 off=342 type=1 CRITICAL_STATE_OF_CHARGE_ENABLE */
    uint8_t xm_weather_enable;                  /* id=1082 off=343 type=1 XM_WEATHER_ENABLE */
    uint8_t k_weatherlink_enable;               /* id=1083 off=344 type=1 K_WEATHERLINK_ENABLE */
    uint8_t real_time_traffic_enable;           /* id=1084 off=345 type=1 REAL_TIME_TRAFFIC_ENABLE */
    uint8_t startup_animation_last_frame_hold_timer;/* id=1085 off=346 type=1 STARTUP_ANIMATION_LAST_FRAME_HOLD_TIMER */
    uint8_t vehicle_fuel_type;                  /* id=1086 off=347 type=1 VEHICLE_FUEL_TYPE */
    uint8_t traffic_event_distance_threshold;   /* id=1087 off=348 type=1 TRAFFIC_EVENT_DISTANCE_THRESHOLD */
    uint8_t drg_reroute_time_threshold;         /* id=1088 off=349 type=1 DRG_REROUTE_TIME_THRESHOLD */
    /*
     * ROTARY_TOUCH_HMI -- SS_TSI's "Screen type cal" (read via cal id
     * 0x441). 0 -> SS_TSI concludes there is no touchscreen (state 0x11:
     * display link GPIO183 held high, never polls the P17 for touch);
     * nonzero -> state 0x12 (wakes the link, starts the poll timer).
     * Without this field the file used to be only 100 bytes, so the read
     * at offset 350 returned 0 and touch could never work. The value's
     * meaning beyond zero/nonzero is NOT known; 1 is a guess satisfying
     * SS_TSI's own nonzero test (HMI_AL also forwards this cal to
     * SS_TSI: "Message sent to TSI module on Rotary Touch cal value").
     */

    uint8_t rotary_touch_hmi;                   /* id=1089 off=350 type=1 ROTARY_TOUCH_HMI */
    uint8_t k_hybrid_display_enable;            /* id=1090 off=351 type=1 K_HYBRID_DISPLAY_ENABLE */
    uint8_t hybrid_logo_screen_timer;           /* id=1091 off=352 type=1 HYBRID_LOGO_SCREEN_TIMER */
    uint8_t animation_frame_rate;               /* id=1092 off=353 type=1 ANIMATION_FRAME_RATE */
    uint8_t k_vehicle_config_fwd_rwd;           /* id=1093 off=354 type=1 K_VEHICLE_CONFIG_FWD_RWD */
    uint8_t k_vehicle_config_4wd_2wd;           /* id=1094 off=355 type=1 K_VEHICLE_CONFIG_4WD_2WD */
    uint8_t k_engine_bitmap;                    /* id=1095 off=356 type=1 K_ENGINE_BITMAP */
    uint8_t k_media_transfer_enable;            /* id=1096 off=357 type=1 K_MEDIA_TRANSFER_ENABLE */
    uint8_t bluetooth_audio;                    /* id=1097 off=358 type=1 BLUETOOTH_AUDIO */
    uint8_t discrete_eou_timeout;               /* id=1098 off=359 type=1 DISCRETE_EOU_TIMEOUT */
    uint8_t continous_eou_timeout;              /* id=1099 off=360 type=1 CONTINOUS_EOU_TIMEOUT */
    uint8_t maximum_user_speech_time;           /* id=1100 off=361 type=1 MAXIMUM_USER_SPEECH_TIME */
    uint8_t discrete_digits_recognition_eou_timeout;/* id=1101 off=362 type=1 DISCRETE_DIGITS_RECOGNITION_EOU_TIMEOUT */
    uint8_t continous_digits_recognition_eou_timeout;/* id=1102 off=363 type=1 CONTINOUS_DIGITS_RECOGNITION_EOU_TIMEOUT */
    uint8_t inter_digit_pause;                  /* id=1103 off=364 type=1 INTER_DIGIT_PAUSE */
    uint8_t digit_3_4_pause;                    /* id=1104 off=365 type=1 DIGIT_3_4_PAUSE */
    uint8_t digit_6_7_pause;                    /* id=1105 off=366 type=1 DIGIT_6_7_PAUSE */
    uint8_t digit_1_2_pause;                    /* id=1106 off=367 type=1 DIGIT_1_2_PAUSE */
    uint8_t inter_prompt_pause;                 /* id=1107 off=368 type=1 INTER_PROMPT_PAUSE */
    uint8_t bt_phone_voice_rec_enable;          /* id=1108 off=369 type=1 BT_PHONE_VOICE_REC_ENABLE */
    uint8_t disambiguation_threshold;           /* id=1109 off=370 type=1 DISAMBIGUATION_THRESHOLD */
    uint8_t high_confidence_threshold;          /* id=1110 off=371 type=1 HIGH_CONFIDENCE_THRESHOLD */
    uint8_t low_confidence_threshold;           /* id=1111 off=372 type=1 LOW_CONFIDENCE_THRESHOLD */
    uint8_t no_speech_time_out;                 /* id=1112 off=373 type=1 NO_SPEECH_TIME_OUT */
    uint8_t main_menu_firstno_speech_timeout;   /* id=1113 off=374 type=1 MAIN_MENU_FIRSTNO_SPEECH_TIMEOUT */
    uint8_t bluetooth_hfp;                      /* id=1114 off=375 type=1 BLUETOOTH_HFP */
    uint8_t gracenote_region;                   /* id=1115 off=376 type=1 GRACENOTE_REGION */
    uint8_t gracenote_newdevice_en;             /* id=1116 off=377 type=1 GRACENOTE_NEWDEVICE_EN */
    uint8_t gracenote_deviceupdatedetect_en;    /* id=1117 off=378 type=1 GRACENOTE_DEVICEUPDATEDETECT_EN */
    uint8_t gracenote_devupdatecomplete_en;     /* id=1118 off=379 type=1 GRACENOTE_DEVUPDATECOMPLETE_EN */
    uint8_t radio_type;                         /* id=1119 off=380 type=1 RADIO_TYPE */
    uint8_t odi_cust_fu40_ind09_enabled;        /* id=1120 off=381 type=1 ODI_CUST_FU40_IND09_ENABLED */
    uint8_t odi_cust_fu40_ind10_enabled;        /* id=1121 off=382 type=1 ODI_CUST_FU40_IND10_ENABLED */
    uint8_t odi_cust_fu40_ind11_enabled;        /* id=1122 off=383 type=1 ODI_CUST_FU40_IND11_ENABLED */
    uint8_t odi_cust_fu40_ind12_enabled;        /* id=1123 off=384 type=1 ODI_CUST_FU40_IND12_ENABLED */
    uint8_t odi_cust_fu41_ind08_enabled;        /* id=1124 off=385 type=1 ODI_CUST_FU41_IND08_ENABLED */
    uint8_t odi_cust_fu41_ind09_enabled;        /* id=1125 off=386 type=1 ODI_CUST_FU41_IND09_ENABLED */
    uint8_t odi_cust_fu41_ind10_enabled;        /* id=1126 off=387 type=1 ODI_CUST_FU41_IND10_ENABLED */
    uint8_t vr_verbose_mode_enable[2];          /* id=1127 off=388 type=1 VR_VERBOSE_MODE_ENABLE */
    uint8_t tire_cal_tuning[2];                 /* id=1128 off=390 type=1 TIRE_CAL_TUNING */
    uint8_t data_channel_sid;                   /* id=1129 off=392 type=1 DATA_CHANNEL_SID */
    uint8_t data_channel_appid;                 /* id=1130 off=393 type=1 DATA_CHANNEL_APPID */
    uint8_t popup_timeout;                      /* id=1131 off=394 type=1 POPUP_TIMEOUT */
    uint8_t rse_vsm_config;                     /* id=1132 off=395 type=1 RSE_VSM_CONFIG */
    uint8_t min_vr_vg_traf_vol_lvl;             /* id=1133 off=396 type=1 MIN_VR_VG_TRAF_VOL_LVL */
    uint8_t climate_raptransition_textenabled;  /* id=1134 off=397 type=1 CLIMATE_RAPTRANSITION_TEXTENABLED */
    uint8_t hvac_cartruck_isosymbol;            /* id=1135 off=398 type=1 HVAC_CARTRUCK_ISOSYMBOL */
    uint8_t hmi_skins_options_menu;             /* id=1136 off=399 type=1 HMI_SKINS_OPTIONS_MENU */
    uint8_t hmi_skins_menu_listnumber;          /* id=1137 off=400 type=1 HMI_SKINS_MENU_LISTNUMBER */
    uint8_t system_placeholder_1;               /* id=1138 off=401 type=1 SYSTEM_PLACEHOLDER_1 */
    uint8_t system_placeholder_2;               /* id=1139 off=402 type=1 SYSTEM_PLACEHOLDER_2 */
    uint8_t system_placeholder_3;               /* id=1140 off=403 type=1 SYSTEM_PLACEHOLDER_3 */
    uint8_t system_placeholder_4;               /* id=1141 off=404 type=1 SYSTEM_PLACEHOLDER_4 */
    uint8_t system_placeholder_5;               /* id=1142 off=405 type=1 SYSTEM_PLACEHOLDER_5 */
    uint8_t system_placeholder_6;               /* id=1143 off=406 type=1 SYSTEM_PLACEHOLDER_6 */
    uint8_t system_placeholder_7;               /* id=1144 off=407 type=1 SYSTEM_PLACEHOLDER_7 */
    uint8_t system_placeholder_8;               /* id=1145 off=408 type=1 SYSTEM_PLACEHOLDER_8 */
    uint8_t system_placeholder_9;               /* id=1146 off=409 type=1 SYSTEM_PLACEHOLDER_9 */
    uint8_t system_placeholder_10;              /* id=1147 off=410 type=1 SYSTEM_PLACEHOLDER_10 */
    uint8_t system_placeholder_11;              /* id=1148 off=411 type=1 SYSTEM_PLACEHOLDER_11 */
    uint8_t system_placeholder_12;              /* id=1149 off=412 type=1 SYSTEM_PLACEHOLDER_12 */
    uint8_t system_placeholder_13;              /* id=1150 off=413 type=1 SYSTEM_PLACEHOLDER_13 */
    uint8_t system_placeholder_14;              /* id=1151 off=414 type=1 SYSTEM_PLACEHOLDER_14 */
    uint8_t system_placeholder_15;              /* id=1152 off=415 type=1 SYSTEM_PLACEHOLDER_15 */
    uint8_t system_placeholder_16;              /* id=1153 off=416 type=1 SYSTEM_PLACEHOLDER_16 */
    uint8_t system_placeholder_17;              /* id=1154 off=417 type=1 SYSTEM_PLACEHOLDER_17 */
    uint8_t system_placeholder_18;              /* id=1155 off=418 type=1 SYSTEM_PLACEHOLDER_18 */
    uint8_t system_placeholder_19;              /* id=1156 off=419 type=1 SYSTEM_PLACEHOLDER_19 */
    uint8_t system_placeholder_20;              /* id=1157 off=420 type=1 SYSTEM_PLACEHOLDER_20 */
    uint8_t extended_local_power_mode_timer;    /* id=1158 off=421 type=1 EXTENDED_LOCAL_POWER_MODE_TIMER */
    uint8_t k_engine_bitmap_color_default_accessory;/* id=1159 off=422 type=1 K_ENGINE_BITMAP_COLOR_DEFAULT_ACCESSORY */
    uint8_t k_engine_bitmap_color_engine_idle;  /* id=1160 off=423 type=1 K_ENGINE_BITMAP_COLOR_ENGINE_IDLE */
    uint8_t k_engine_bitmap_color_auto_stop;    /* id=1161 off=424 type=1 K_ENGINE_BITMAP_COLOR_AUTO_STOP */
    uint8_t k_engine_bitmap_color_battery_power_2wd;/* id=1162 off=425 type=1 K_ENGINE_BITMAP_COLOR_BATTERY_POWER_2WD */
    uint8_t k_engine_bitmap_color_battery_power_4wd;/* id=1163 off=426 type=1 K_ENGINE_BITMAP_COLOR_BATTERY_POWER_4WD */
    uint8_t k_engine_bitmap_color_engine_power_2wd;/* id=1164 off=427 type=1 K_ENGINE_BITMAP_COLOR_ENGINE_POWER_2WD */
    uint8_t k_engine_bitmap_color_engine_power_4wd;/* id=1165 off=428 type=1 K_ENGINE_BITMAP_COLOR_ENGINE_POWER_4WD */
    uint8_t k_engine_bitmap_color_hybrid_power_2wd;/* id=1166 off=429 type=1 K_ENGINE_BITMAP_COLOR_HYBRID_POWER_2WD */
    uint8_t k_engine_bitmap_color_hybrid_power_4wd;/* id=1167 off=430 type=1 K_ENGINE_BITMAP_COLOR_HYBRID_POWER_4WD */
    uint8_t k_engine_bitmap_color_charging_2wd; /* id=1168 off=431 type=1 K_ENGINE_BITMAP_COLOR_CHARGING_2WD */
    uint8_t k_engine_bitmap_color_charging_4wd; /* id=1169 off=432 type=1 K_ENGINE_BITMAP_COLOR_CHARGING_4WD */
    uint8_t k_battery_bitmap_color_default_accessory;/* id=1170 off=433 type=1 K_BATTERY_BITMAP_COLOR_DEFAULT_ACCESSORY */
    uint8_t k_battery_bitmap_color_engine_idle; /* id=1171 off=434 type=1 K_BATTERY_BITMAP_COLOR_ENGINE_IDLE */
    uint8_t k_battery_bitmap_color_auto_stop;   /* id=1172 off=435 type=1 K_BATTERY_BITMAP_COLOR_AUTO_STOP */
    uint8_t k_battery_bitmap_color_battery_power_2wd;/* id=1173 off=436 type=1 K_BATTERY_BITMAP_COLOR_BATTERY_POWER_2WD */
    uint8_t k_battery_bitmap_color_battery_power_4wd;/* id=1174 off=437 type=1 K_BATTERY_BITMAP_COLOR_BATTERY_POWER_4WD */
    uint8_t k_battery_bitmap_color_engine_power_2wd;/* id=1175 off=438 type=1 K_BATTERY_BITMAP_COLOR_ENGINE_POWER_2WD */
    uint8_t k_battery_bitmap_color_engine_power_4wd;/* id=1176 off=439 type=1 K_BATTERY_BITMAP_COLOR_ENGINE_POWER_4WD */
    uint8_t k_battery_bitmap_color_hybrid_power_2wd;/* id=1177 off=440 type=1 K_BATTERY_BITMAP_COLOR_HYBRID_POWER_2WD */
    uint8_t k_battery_bitmap_color_hybrid_power_4wd;/* id=1178 off=441 type=1 K_BATTERY_BITMAP_COLOR_HYBRID_POWER_4WD */
    uint8_t k_battery_bitmap_color_charging_2wd;/* id=1179 off=442 type=1 K_BATTERY_BITMAP_COLOR_CHARGING_2WD */
    uint8_t k_battery_bitmap_color_charging_4wd;/* id=1180 off=443 type=1 K_BATTERY_BITMAP_COLOR_CHARGING_4WD */
    uint8_t k_motor_bitmap_color_default_accessory;/* id=1181 off=444 type=1 K_MOTOR_BITMAP_COLOR_DEFAULT_ACCESSORY */
    uint8_t k_motor_bitmap_color_engine_idle;   /* id=1182 off=445 type=1 K_MOTOR_BITMAP_COLOR_ENGINE_IDLE */
    uint8_t k_motor_bitmap_color_auto_stop;     /* id=1183 off=446 type=1 K_MOTOR_BITMAP_COLOR_AUTO_STOP */
    uint8_t k_motor_bitmap_color_battery_power_2wd;/* id=1184 off=447 type=1 K_MOTOR_BITMAP_COLOR_BATTERY_POWER_2WD */
    uint8_t k_motor_bitmap_color_battery_power_4wd;/* id=1185 off=448 type=1 K_MOTOR_BITMAP_COLOR_BATTERY_POWER_4WD */
    uint8_t k_motor_bitmap_color_engine_power_2wd;/* id=1186 off=449 type=1 K_MOTOR_BITMAP_COLOR_ENGINE_POWER_2WD */
    uint8_t k_motor_bitmap_color_engine_power_4wd;/* id=1187 off=450 type=1 K_MOTOR_BITMAP_COLOR_ENGINE_POWER_4WD */
    uint8_t k_motor_bitmap_color_hybrid_power_2wd;/* id=1188 off=451 type=1 K_MOTOR_BITMAP_COLOR_HYBRID_POWER_2WD */
    uint8_t k_motor_bitmap_color_hybrid_power_4wd;/* id=1189 off=452 type=1 K_MOTOR_BITMAP_COLOR_HYBRID_POWER_4WD */
    uint8_t k_motor_bitmap_color_charging_2wd;  /* id=1190 off=453 type=1 K_MOTOR_BITMAP_COLOR_CHARGING_2WD */
    uint8_t k_motor_bitmap_color_charging_4wd;  /* id=1191 off=454 type=1 K_MOTOR_BITMAP_COLOR_CHARGING_4WD */
    uint8_t k_usb_configuration;                /* id=1192 off=455 type=1 K_USB_CONFIGURATION */
    uint8_t k_media_transfer_low_voltage;       /* id=1193 off=456 type=1 K_MEDIA_TRANSFER_LOW_VOLTAGE */
    uint8_t k_mtp_error_timer;                  /* id=1194 off=457 type=1 K_MTP_ERROR_TIMER */
    uint8_t k_usb_error_timer;                  /* id=1195 off=458 type=1 K_USB_ERROR_TIMER */
    uint8_t odi_cust_fu52_ind01_enabled;        /* id=1196 off=459 type=1 ODI_CUST_FU52_IND01_ENABLED */
    uint8_t propulsion_mode_text_color_engine_idle;/* id=1197 off=460 type=1 PROPULSION_MODE_TEXT_COLOR_ENGINE_IDLE */
    uint8_t propulsion_mode_text_color_auto_stop;/* id=1198 off=461 type=1 PROPULSION_MODE_TEXT_COLOR_AUTO_STOP */
    uint8_t propulsion_mode_text_color_battery_power_2wd;/* id=1199 off=462 type=1 PROPULSION_MODE_TEXT_COLOR_BATTERY_POWER_2WD */
    uint8_t propulsion_mode_text_color_battery_power_4wd;/* id=1200 off=463 type=1 PROPULSION_MODE_TEXT_COLOR_BATTERY_POWER_4WD */
    uint8_t propulsion_mode_text_color_engine_power_2wd;/* id=1201 off=464 type=1 PROPULSION_MODE_TEXT_COLOR_ENGINE_POWER_2WD */
    uint8_t propulsion_mode_text_color_engine_power_4wd;/* id=1202 off=465 type=1 PROPULSION_MODE_TEXT_COLOR_ENGINE_POWER_4WD */
    uint8_t propulsion_mode_text_color_hybrid_power_2wd;/* id=1203 off=466 type=1 PROPULSION_MODE_TEXT_COLOR_HYBRID_POWER_2WD */
    uint8_t propulsion_mode_text_color_hybrid_power_4wd;/* id=1204 off=467 type=1 PROPULSION_MODE_TEXT_COLOR_HYBRID_POWER_4WD */
    uint8_t propulsion_mode_text_color_charging_2wd;/* id=1205 off=468 type=1 PROPULSION_MODE_TEXT_COLOR_CHARGING_2WD */
    uint8_t propulsion_mode_text_color_charging_4wd;/* id=1206 off=469 type=1 PROPULSION_MODE_TEXT_COLOR_CHARGING_4WD */
    uint8_t radio_not_programmed_message_display[2];/* id=1207 off=470 type=1 RADIO_NOT_PROGRAMMED_MESSAGE_DISPLAY */
    uint8_t vin_display_feature_enable[2];      /* id=1208 off=472 type=1 VIN_DISPLAY_FEATURE_ENABLE */
    uint8_t chargelevelpreference_feature_enable;/* id=1209 off=474 type=1 CHARGELEVELPREFERENCE_FEATURE_ENABLE */
    uint8_t enable_tx_gps_geographical_position;/* id=1210 off=475 type=1 ENABLE_TX_GPS_GEOGRAPHICAL_POSITION */
    uint8_t enable_tx_gps_elevation_heading;    /* id=1211 off=476 type=1 ENABLE_TX_GPS_ELEVATION_HEADING */
    uint8_t off_road_start_distance;            /* id=1212 off=477 type=1 OFF_ROAD_START_DISTANCE */
    uint8_t number_of_allowed_pages_during_lockout;/* id=1213 off=478 type=1 NUMBER_OF_ALLOWED_PAGES_DURING_LOCKOUT */
    uint8_t list_behavior_during_lockout;       /* id=1214 off=479 type=1 LIST_BEHAVIOR_DURING_LOCKOUT */
    uint8_t drg_reroute_distance_threshold;     /* id=1215 off=480 type=1 DRG_REROUTE_DISTANCE_THRESHOLD */
    uint8_t message_mask_byte_2_bit3;           /* id=1216 off=481 type=1 MESSAGE_MASK_BYTE_2_BIT3 */
    uint8_t wait_user_login;                    /* id=1217 off=482 type=1 WAIT_USER_LOGIN */
    uint8_t internet_apps_manager_mask_byte_1;  /* id=1218 off=483 type=1 INTERNET_APPS_MANAGER_MASK_BYTE_1 */
    uint8_t internet_objectname[80];            /* id=1219 off=484 type=40 INTERNET_OBJECTNAME */
    uint8_t javascriptapi_mask_byte_0;          /* id=1220 off=564 type=1 JAVASCRIPTAPI_MASK_BYTE_0 */
    uint8_t javascriptapi_mask_byte_1;          /* id=1221 off=565 type=1 JAVASCRIPTAPI_MASK_BYTE_1 */
    uint8_t javascriptapi_mask_byte_2;          /* id=1222 off=566 type=1 JAVASCRIPTAPI_MASK_BYTE_2 */
    uint8_t javascriptapi_mask_byte_3;          /* id=1223 off=567 type=1 JAVASCRIPTAPI_MASK_BYTE_3 */
    uint8_t internet_framework_monitoring_apps; /* id=1224 off=568 type=1 INTERNET_FRAMEWORK_MONITORING_APPS */
    uint8_t internet_framework_general_apps;    /* id=1225 off=569 type=1 INTERNET_FRAMEWORK_GENERAL_APPS */
    uint8_t gm_back_office_baseurl[80];         /* id=1226 off=570 type=40 GM_BACK_OFFICE_BASEURL */
    uint8_t max_icon_name_length;               /* id=1227 off=650 type=1 MAX_ICON_NAME_LENGTH */
    uint8_t max_cache_size;                     /* id=1228 off=651 type=1 MAX_CACHE_SIZE */
    uint8_t internetapplicationsychronization_periodicity;/* id=1229 off=652 type=1 INTERNETAPPLICATIONSYCHRONIZATION_PERIODICITY */
    uint8_t reserved_application_mask_byte_0;   /* id=1230 off=653 type=1 RESERVED_APPLICATION_MASK_BYTE_0 */
    uint8_t reserved_application_mask_byte_1;   /* id=1231 off=654 type=1 RESERVED_APPLICATION_MASK_BYTE_1 */
    uint8_t reserved_application_mask_byte_2;   /* id=1232 off=655 type=1 RESERVED_APPLICATION_MASK_BYTE_2 */
    uint8_t network_connection_management_mask_byte_1;/* id=1233 off=656 type=1 NETWORK_CONNECTION_MANAGEMENT_MASK_BYTE_1 */
    uint8_t spp_buffer_size;                    /* id=1234 off=657 type=1 SPP_BUFFER_SIZE */
    uint8_t max_spp_message_length;             /* id=1235 off=658 type=1 MAX_SPP_MESSAGE_LENGTH */
    uint8_t autostart_enabled;                  /* id=1236 off=659 type=1 AUTOSTART_ENABLED */
    uint8_t previously_running_apps_restart_enabled;/* id=1237 off=660 type=1 PREVIOUSLY_RUNNING_APPS_RESTART_ENABLED */
    uint8_t default_application_font;           /* id=1238 off=661 type=1 DEFAULT_APPLICATION_FONT */
    uint8_t gm_service_name[80];                /* id=1239 off=662 type=40 GM_SERVICE_NAME */
    uint8_t apps_speech_rec_timeout;            /* id=1240 off=742 type=1 APPS_SPEECH_REC_TIMEOUT */
    uint8_t apps_delete_ignitions;              /* id=1241 off=743 type=1 APPS_DELETE_IGNITIONS */
    uint8_t app_reorder_wait_time;              /* id=1242 off=744 type=1 APP_REORDER_WAIT_TIME */
    uint8_t rdwakedelay;                        /* id=1243 off=745 type=1 RDWAKEDELAY */
    uint8_t enable_rx_gps_geographical_position;/* id=1244 off=746 type=1 ENABLE_RX_GPS_GEOGRAPHICAL_POSITION */
    uint8_t enable_rx_gps_elevation_heading;    /* id=1245 off=747 type=1 ENABLE_RX_GPS_ELEVATION_HEADING */
    uint8_t hybridecon_buttonlabeltype;         /* id=1246 off=748 type=1 HYBRIDECON_BUTTONLABELTYPE */
    uint8_t k_traffic_filter_distance;          /* id=1247 off=749 type=1 K_TRAFFIC_FILTER_DISTANCE */
    uint8_t k_traffic_filter_distance_on_route; /* id=1248 off=750 type=1 K_TRAFFIC_FILTER_DISTANCE_ON_ROUTE */
    uint8_t navi_prompt_freq;                   /* id=1249 off=751 type=1 NAVI_PROMPT_FREQ */
    uint8_t navi_prompt_timing;                 /* id=1250 off=752 type=1 NAVI_PROMPT_TIMING */
    uint8_t pandora_enable;                     /* id=1251 off=753 type=1 PANDORA_ENABLE */
    uint8_t stitcher_enable;                    /* id=1252 off=754 type=1 STITCHER_ENABLE */
    uint8_t wifi_enable;                        /* id=1253 off=755 type=1 WIFI_ENABLE */
    uint8_t browser_enable;                     /* id=1254 off=756 type=1 BROWSER_ENABLE */
    uint8_t native_app_0_enable;                /* id=1255 off=757 type=1 NATIVE_APP_0_ENABLE */
    uint8_t native_app_1_enable;                /* id=1256 off=758 type=1 NATIVE_APP_1_ENABLE */
    uint8_t native_app_2_enable;                /* id=1257 off=759 type=1 NATIVE_APP_2_ENABLE */
    uint8_t native_app_3_enable;                /* id=1258 off=760 type=1 NATIVE_APP_3_ENABLE */
    uint8_t native_app_4_enable;                /* id=1259 off=761 type=1 NATIVE_APP_4_ENABLE */
    uint8_t native_app_5_enable;                /* id=1260 off=762 type=1 NATIVE_APP_5_ENABLE */
    uint8_t native_app_6_enable;                /* id=1261 off=763 type=1 NATIVE_APP_6_ENABLE */
    uint8_t native_app_7_enable;                /* id=1262 off=764 type=1 NATIVE_APP_7_ENABLE */
    uint8_t native_app_8_enable;                /* id=1263 off=765 type=1 NATIVE_APP_8_ENABLE */
    uint8_t native_app_9_enable;                /* id=1264 off=766 type=1 NATIVE_APP_9_ENABLE */
    uint8_t enable_nav_vr;                      /* id=1265 off=767 type=1 ENABLE_NAV_VR */
    uint8_t enable_non_nav_vr;                  /* id=1266 off=768 type=1 ENABLE_NON_NAV_VR */
    uint8_t deckless_radio;                     /* id=1267 off=769 type=1 DECKLESS_RADIO */
    uint8_t rear_park_assist_type;              /* id=1268 off=770 type=1 REAR_PARK_ASSIST_TYPE */
    uint8_t dtc__mask_byte16;                   /* id=1269 off=771 type=1 DTC__MASK_BYTE16 */
    uint8_t edi_enable;                         /* id=1270 off=772 type=1 EDI_ENABLE */
    uint8_t rear_speaker_disable;               /* id=1271 off=773 type=1 REAR_SPEAKER_DISABLE */
    uint8_t gracenotes_disable;                 /* id=1272 off=774 type=1 GRACENOTES_DISABLE */
    uint8_t rpa_config;                         /* id=1273 off=775 type=1 RPA_CONFIG */
    uint8_t media_device_ready_popup_timeout;   /* id=1274 off=776 type=1 MEDIA_DEVICE_READY_POPUP_TIMEOUT */
    uint8_t audio_source_popup_timeout;         /* id=1275 off=777 type=1 AUDIO_SOURCE_POPUP_TIMEOUT */
    uint8_t unavailable_p_and_s_timeout;        /* id=1276 off=778 type=1 UNAVAILABLE_P_AND_S_TIMEOUT */
    uint8_t radio_band_source_popup_timeout;    /* id=1277 off=779 type=1 RADIO_BAND_SOURCE_POPUP_TIMEOUT */
    uint8_t media_source_popup_timeout;         /* id=1278 off=780 type=1 MEDIA_SOURCE_POPUP_TIMEOUT */
    uint8_t enable_picture_viewer;              /* id=1279 off=781 type=1 ENABLE_PICTURE_VIEWER */
    uint8_t gallium_disable;                    /* id=1280 off=782 type=1 GALLIUM_DISABLE */
    uint8_t enable_xm_data_services;            /* id=1281 off=783 type=1 ENABLE_XM_DATA_SERVICES */
    uint8_t xm_fuel;                            /* id=1282 off=784 type=1 XM_FUEL */
    uint8_t xm_stocks;                          /* id=1283 off=785 type=1 XM_STOCKS */
    uint8_t xm_sports;                          /* id=1284 off=786 type=1 XM_SPORTS */
    uint8_t xm_sports_alerts;                   /* id=1285 off=787 type=1 XM_SPORTS_ALERTS */
    uint8_t xm_movies;                          /* id=1286 off=788 type=1 XM_MOVIES */
    uint8_t xm_tune_select_alert;               /* id=1287 off=789 type=1 XM_TUNE_SELECT_ALERT */
    uint8_t xm_itunes_song_tag;                 /* id=1288 off=790 type=1 XM_ITUNES_SONG_TAG */
    uint8_t xm_alert_popup_timer;               /* id=1289 off=791 type=1 XM_ALERT_POPUP_TIMER */
    uint8_t alpha_list_level_1;                 /* id=1290 off=792 type=1 ALPHA_LIST_LEVEL_1 */
    uint8_t alpha_list_level_2;                 /* id=1291 off=793 type=1 ALPHA_LIST_LEVEL_2 */
    uint8_t alpha_list_level_3;                 /* id=1292 off=794 type=1 ALPHA_LIST_LEVEL_3 */
    uint8_t alpha_list_level_4;                 /* id=1293 off=795 type=1 ALPHA_LIST_LEVEL_4 */
    uint8_t alpha_list_level_5;                 /* id=1294 off=796 type=1 ALPHA_LIST_LEVEL_5 */
    uint8_t distance_list_level_1;              /* id=1295 off=797 type=1 DISTANCE_LIST_LEVEL_1 */
    uint8_t distance_list_level_2;              /* id=1296 off=798 type=1 DISTANCE_LIST_LEVEL_2 */
    uint8_t distance_list_level_3;              /* id=1297 off=799 type=1 DISTANCE_LIST_LEVEL_3 */
    uint8_t distance_list_level_4;              /* id=1298 off=800 type=1 DISTANCE_LIST_LEVEL_4 */
    uint8_t distance_list_level_5;              /* id=1299 off=801 type=1 DISTANCE_LIST_LEVEL_5 */
    uint8_t date_list_level_1;                  /* id=1300 off=802 type=1 DATE_LIST_LEVEL_1 */
    uint8_t date_list_level_2;                  /* id=1301 off=803 type=1 DATE_LIST_LEVEL_2 */
    uint8_t date_list_level_3;                  /* id=1302 off=804 type=1 DATE_LIST_LEVEL_3 */
    uint8_t date_list_level_4;                  /* id=1303 off=805 type=1 DATE_LIST_LEVEL_4 */
    uint8_t date_list_level_5;                  /* id=1304 off=806 type=1 DATE_LIST_LEVEL_5 */
    uint8_t misc_a_list_level_1;                /* id=1305 off=807 type=1 MISC_A_LIST_LEVEL_1 */
    uint8_t misc_a_list_level_2;                /* id=1306 off=808 type=1 MISC_A_LIST_LEVEL_2 */
    uint8_t misc_a_list_level_3;                /* id=1307 off=809 type=1 MISC_A_LIST_LEVEL_3 */
    uint8_t misc_a_list_level_4;                /* id=1308 off=810 type=1 MISC_A_LIST_LEVEL_4 */
    uint8_t misc_a_list_level_5;                /* id=1309 off=811 type=1 MISC_A_LIST_LEVEL_5 */
    uint8_t misc_b_list_level_1;                /* id=1310 off=812 type=1 MISC_B_LIST_LEVEL_1 */
    uint8_t misc_b_list_level_2;                /* id=1311 off=813 type=1 MISC_B_LIST_LEVEL_2 */
    uint8_t misc_b_list_level_3;                /* id=1312 off=814 type=1 MISC_B_LIST_LEVEL_3 */
    uint8_t misc_b_list_level_4;                /* id=1313 off=815 type=1 MISC_B_LIST_LEVEL_4 */
    uint8_t misc_b_list_level_5;                /* id=1314 off=816 type=1 MISC_B_LIST_LEVEL_5 */
    uint8_t xm_weather_alerts;                  /* id=1315 off=817 type=1 XM_WEATHER_ALERTS */
};

/* category 5 (brand) -- 89 fields from SS_TSI's embedded schema (ids 1316-1404); 231 bytes */
struct V850FakeCalBrandData {
    uint8_t header[14];        /* offset 0-13, contents unconfirmed */
    uint8_t calibrate_vehicle[2];               /* id=1316 off=14 type=1 CALIBRATE_VEHICLE */
    uint8_t gm_vehicle_brand;                   /* id=1317 off=16 type=1 GM_VEHICLE_BRAND */
    uint8_t gm_audiocue_select;                 /* id=1318 off=17 type=1 GM_AUDIOCUE_SELECT */
    uint8_t timer_door_override;                /* id=1319 off=18 type=1 TIMER_DOOR_OVERRIDE */
    uint8_t timer_ign_key_override;             /* id=1320 off=19 type=1 TIMER_IGN_KEY_OVERRIDE */
    uint8_t rsa_source_override[4];             /* id=1321 off=20 type=1 RSA_SOURCE_OVERRIDE */
    uint8_t brand_sw_version[4];                /* id=1322 off=24 type=1 BRAND_SW_VERSION */
    uint8_t bt_discoverable_mode_timer;         /* id=1323 off=28 type=1 BT_DISCOVERABLE_MODE_TIMER */
    uint8_t bt_connection_request_timer;        /* id=1324 off=29 type=1 BT_CONNECTION_REQUEST_TIMER */
    uint8_t bt_in_band_rining;                  /* id=1325 off=30 type=1 BT_IN_BAND_RINING */
    uint8_t default_bt_update_inbox_polling_period;/* id=1326 off=31 type=1 DEFAULT_BT_UPDATE_INBOX_POLLING_PERIOD */
    uint8_t bluetooth_module_device_name_string[33];/* id=1327 off=32 type=33 BLUETOOTH_MODULE_DEVICE_NAME_STRING */
    uint8_t phone_call_ended_information_timeout;/* id=1328 off=65 type=1 PHONE_CALL_ENDED_INFORMATION_TIMEOUT */
    uint8_t enhanced_power_table[90];           /* id=1329 off=66 type=90 ENHANCED_POWER_TABLE */
    uint8_t home_page_source_1;                 /* id=1330 off=156 type=1 HOME_PAGE_SOURCE_1 */
    uint8_t home_page_source_2;                 /* id=1331 off=157 type=1 HOME_PAGE_SOURCE_2 */
    uint8_t home_page_source_3;                 /* id=1332 off=158 type=1 HOME_PAGE_SOURCE_3 */
    uint8_t home_page_source_4;                 /* id=1333 off=159 type=1 HOME_PAGE_SOURCE_4 */
    uint8_t home_page_source_5;                 /* id=1334 off=160 type=1 HOME_PAGE_SOURCE_5 */
    uint8_t home_page_source_6;                 /* id=1335 off=161 type=1 HOME_PAGE_SOURCE_6 */
    uint8_t home_page_source_7;                 /* id=1336 off=162 type=1 HOME_PAGE_SOURCE_7 */
    uint8_t home_page_source_8;                 /* id=1337 off=163 type=1 HOME_PAGE_SOURCE_8 */
    uint8_t home_page_source_9;                 /* id=1338 off=164 type=1 HOME_PAGE_SOURCE_9 */
    uint8_t home_page_source_10;                /* id=1339 off=165 type=1 HOME_PAGE_SOURCE_10 */
    uint8_t home_page_source_11;                /* id=1340 off=166 type=1 HOME_PAGE_SOURCE_11 */
    uint8_t home_page_source_12;                /* id=1341 off=167 type=1 HOME_PAGE_SOURCE_12 */
    uint8_t home_page_source_13;                /* id=1342 off=168 type=1 HOME_PAGE_SOURCE_13 */
    uint8_t home_page_source_14;                /* id=1343 off=169 type=1 HOME_PAGE_SOURCE_14 */
    uint8_t home_page_source_15;                /* id=1344 off=170 type=1 HOME_PAGE_SOURCE_15 */
    uint8_t home_page_source_16;                /* id=1345 off=171 type=1 HOME_PAGE_SOURCE_16 */
    uint8_t home_page_source_17;                /* id=1346 off=172 type=1 HOME_PAGE_SOURCE_17 */
    uint8_t home_page_source_18;                /* id=1347 off=173 type=1 HOME_PAGE_SOURCE_18 */
    uint8_t home_page_source_19;                /* id=1348 off=174 type=1 HOME_PAGE_SOURCE_19 */
    uint8_t home_page_source_20;                /* id=1349 off=175 type=1 HOME_PAGE_SOURCE_20 */
    uint8_t home_page_source_21;                /* id=1350 off=176 type=1 HOME_PAGE_SOURCE_21 */
    uint8_t home_page_source_22;                /* id=1351 off=177 type=1 HOME_PAGE_SOURCE_22 */
    uint8_t home_page_source_23;                /* id=1352 off=178 type=1 HOME_PAGE_SOURCE_23 */
    uint8_t home_page_source_24;                /* id=1353 off=179 type=1 HOME_PAGE_SOURCE_24 */
    uint8_t home_page_source_25;                /* id=1354 off=180 type=1 HOME_PAGE_SOURCE_25 */
    uint8_t home_page_source_26;                /* id=1355 off=181 type=1 HOME_PAGE_SOURCE_26 */
    uint8_t home_page_source_27;                /* id=1356 off=182 type=1 HOME_PAGE_SOURCE_27 */
    uint8_t home_page_source_28;                /* id=1357 off=183 type=1 HOME_PAGE_SOURCE_28 */
    uint8_t home_page_source_29;                /* id=1358 off=184 type=1 HOME_PAGE_SOURCE_29 */
    uint8_t home_page_source_30;                /* id=1359 off=185 type=1 HOME_PAGE_SOURCE_30 */
    uint8_t home_page_source_31;                /* id=1360 off=186 type=1 HOME_PAGE_SOURCE_31 */
    uint8_t home_page_source_32;                /* id=1361 off=187 type=1 HOME_PAGE_SOURCE_32 */
    uint8_t home_page_source_33;                /* id=1362 off=188 type=1 HOME_PAGE_SOURCE_33 */
    uint8_t home_page_source_34;                /* id=1363 off=189 type=1 HOME_PAGE_SOURCE_34 */
    uint8_t home_page_source_35;                /* id=1364 off=190 type=1 HOME_PAGE_SOURCE_35 */
    uint8_t home_page_source_36;                /* id=1365 off=191 type=1 HOME_PAGE_SOURCE_36 */
    uint8_t home_page_source_37;                /* id=1366 off=192 type=1 HOME_PAGE_SOURCE_37 */
    uint8_t home_page_source_38;                /* id=1367 off=193 type=1 HOME_PAGE_SOURCE_38 */
    uint8_t home_page_source_39;                /* id=1368 off=194 type=1 HOME_PAGE_SOURCE_39 */
    uint8_t home_page_source_40;                /* id=1369 off=195 type=1 HOME_PAGE_SOURCE_40 */
    uint8_t home_page_source_41;                /* id=1370 off=196 type=1 HOME_PAGE_SOURCE_41 */
    uint8_t home_page_source_42;                /* id=1371 off=197 type=1 HOME_PAGE_SOURCE_42 */
    uint8_t home_page_source_43;                /* id=1372 off=198 type=1 HOME_PAGE_SOURCE_43 */
    uint8_t home_page_source_44;                /* id=1373 off=199 type=1 HOME_PAGE_SOURCE_44 */
    uint8_t home_page_source_45;                /* id=1374 off=200 type=1 HOME_PAGE_SOURCE_45 */
    uint8_t home_page_source_46;                /* id=1375 off=201 type=1 HOME_PAGE_SOURCE_46 */
    uint8_t home_page_source_47;                /* id=1376 off=202 type=1 HOME_PAGE_SOURCE_47 */
    uint8_t home_page_source_48;                /* id=1377 off=203 type=1 HOME_PAGE_SOURCE_48 */
    uint8_t home_page_source_49;                /* id=1378 off=204 type=1 HOME_PAGE_SOURCE_49 */
    uint8_t home_page_source_50;                /* id=1379 off=205 type=1 HOME_PAGE_SOURCE_50 */
    uint8_t home_page_source_51;                /* id=1380 off=206 type=1 HOME_PAGE_SOURCE_51 */
    uint8_t home_page_source_52;                /* id=1381 off=207 type=1 HOME_PAGE_SOURCE_52 */
    uint8_t home_page_source_53;                /* id=1382 off=208 type=1 HOME_PAGE_SOURCE_53 */
    uint8_t home_page_source_54;                /* id=1383 off=209 type=1 HOME_PAGE_SOURCE_54 */
    uint8_t home_page_source_55;                /* id=1384 off=210 type=1 HOME_PAGE_SOURCE_55 */
    uint8_t home_page_source_56;                /* id=1385 off=211 type=1 HOME_PAGE_SOURCE_56 */
    uint8_t home_page_source_57;                /* id=1386 off=212 type=1 HOME_PAGE_SOURCE_57 */
    uint8_t home_page_source_58;                /* id=1387 off=213 type=1 HOME_PAGE_SOURCE_58 */
    uint8_t home_page_source_59;                /* id=1388 off=214 type=1 HOME_PAGE_SOURCE_59 */
    uint8_t home_page_source_60;                /* id=1389 off=215 type=1 HOME_PAGE_SOURCE_60 */
    uint8_t home_page_source_61;                /* id=1390 off=216 type=1 HOME_PAGE_SOURCE_61 */
    uint8_t home_page_source_62;                /* id=1391 off=217 type=1 HOME_PAGE_SOURCE_62 */
    uint8_t home_page_source_63;                /* id=1392 off=218 type=1 HOME_PAGE_SOURCE_63 */
    uint8_t brand_placeholder_1;                /* id=1393 off=219 type=1 BRAND_PLACEHOLDER_1 */
    uint8_t brand_placeholder_2;                /* id=1394 off=220 type=1 BRAND_PLACEHOLDER_2 */
    uint8_t brand_placeholder_3;                /* id=1395 off=221 type=1 BRAND_PLACEHOLDER_3 */
    uint8_t brand_placeholder_4;                /* id=1396 off=222 type=1 BRAND_PLACEHOLDER_4 */
    uint8_t brand_placeholder_5;                /* id=1397 off=223 type=1 BRAND_PLACEHOLDER_5 */
    uint8_t brand_placeholder_6;                /* id=1398 off=224 type=1 BRAND_PLACEHOLDER_6 */
    uint8_t brand_placeholder_7;                /* id=1399 off=225 type=1 BRAND_PLACEHOLDER_7 */
    uint8_t brand_placeholder_8;                /* id=1400 off=226 type=1 BRAND_PLACEHOLDER_8 */
    uint8_t brand_placeholder_9;                /* id=1401 off=227 type=1 BRAND_PLACEHOLDER_9 */
    uint8_t brand_placeholder_10;               /* id=1402 off=228 type=1 BRAND_PLACEHOLDER_10 */
    uint8_t online_manual_vehicle_model;        /* id=1403 off=229 type=1 ONLINE_MANUAL_VEHICLE_MODEL */
    uint8_t home_page_source_64;                /* id=1404 off=230 type=1 HOME_PAGE_SOURCE_64 */
};

/* category 6 (country) -- 109 fields from SS_TSI's embedded schema (ids 1405-1513); 159 bytes */
struct V850FakeCalCountryData {
    uint8_t header[14];        /* offset 0-13, contents unconfirmed */
    uint8_t calibrate_country[2];               /* id=1405 off=14 type=1 CALIBRATE_COUNTRY */
    uint8_t drive_side;                         /* id=1406 off=16 type=1 DRIVE_SIDE */
    uint8_t clock_format;                       /* id=1407 off=17 type=1 CLOCK_FORMAT */
    uint8_t clock_tod_display_enable;           /* id=1408 off=18 type=1 CLOCK_TOD_DISPLAY_ENABLE */
    uint8_t clock_date_display_enable;          /* id=1409 off=19 type=1 CLOCK_DATE_DISPLAY_ENABLE */
    uint8_t pi_code_configuration[2];           /* id=1410 off=20 type=1 PI_CODE_CONFIGURATION */
    uint8_t rds_clock_time_max_diff;            /* id=1411 off=22 type=1 RDS_CLOCK_TIME_MAX_DIFF */
    uint8_t automatictime_offset_user;          /* id=1412 off=23 type=1 AUTOMATICTIME_OFFSET_USER */
    uint8_t automatictime_offset_global;        /* id=1413 off=24 type=1 AUTOMATICTIME_OFFSET_GLOBAL */
    uint8_t automatic_time_correction;          /* id=1414 off=25 type=1 AUTOMATIC_TIME_CORRECTION */
    uint8_t rds_delay_time;                     /* id=1415 off=26 type=1 RDS_DELAY_TIME */
    uint8_t chauffeur_mode_enable;              /* id=1416 off=27 type=1 CHAUFFEUR_MODE_ENABLE */
    uint8_t language_default;                   /* id=1417 off=28 type=1 LANGUAGE_DEFAULT */
    uint8_t phone_lockout_speed_threshold;      /* id=1418 off=29 type=1 PHONE_LOCKOUT_SPEED_THRESHOLD */
    uint8_t phone_alpha_data_entry_screen;      /* id=1419 off=30 type=1 PHONE_ALPHA_DATA_ENTRY_SCREEN */
    uint8_t phone_button_to_alpha_data_entry_screen;/* id=1420 off=31 type=1 PHONE_BUTTON_TO_ALPHA_DATA_ENTRY_SCREEN */
    uint8_t phone_numeric_data_entry_screen;    /* id=1421 off=32 type=1 PHONE_NUMERIC_DATA_ENTRY_SCREEN */
    uint8_t phone_button_to_numeric_data_entry_screen;/* id=1422 off=33 type=1 PHONE_BUTTON_TO_NUMERIC_DATA_ENTRY_SCREEN */
    uint8_t scroll_lists_from_phone;            /* id=1423 off=34 type=1 SCROLL_LISTS_FROM_PHONE */
    uint8_t vehicle_customization_list_screens; /* id=1424 off=35 type=1 VEHICLE_CUSTOMIZATION_LIST_SCREENS */
    uint8_t distance_units;                     /* id=1425 off=36 type=1 DISTANCE_UNITS */
    uint8_t time_offset_minutes;                /* id=1426 off=37 type=1 TIME_OFFSET_MINUTES */
    uint8_t time_offset_hours[2];               /* id=1427 off=38 type=1 TIME_OFFSET_HOURS */
    uint8_t country_sw_version[4];              /* id=1428 off=40 type=1 COUNTRY_SW_VERSION */
    uint8_t clock_date_display_format;          /* id=1429 off=44 type=1 CLOCK_DATE_DISPLAY_FORMAT */
    uint8_t onstar_regional_branding_string[31];/* id=1430 off=45 type=31 ONSTAR_REGIONAL_BRANDING_STRING */
    uint8_t onstar_regional_brand_hmi_select;   /* id=1431 off=76 type=1 ONSTAR_REGIONAL_BRAND_HMI_SELECT */
    uint8_t route_preview_lockout_disable;      /* id=1432 off=77 type=1 ROUTE_PREVIEW_LOCKOUT_DISABLE */
    uint8_t country_placeholder_1;              /* id=1433 off=78 type=1 COUNTRY_PLACEHOLDER_1 */
    uint8_t country_placeholder_2;              /* id=1434 off=79 type=1 COUNTRY_PLACEHOLDER_2 */
    uint8_t country_placeholder_3;              /* id=1435 off=80 type=1 COUNTRY_PLACEHOLDER_3 */
    uint8_t country_placeholder_4;              /* id=1436 off=81 type=1 COUNTRY_PLACEHOLDER_4 */
    uint8_t country_placeholder_5;              /* id=1437 off=82 type=1 COUNTRY_PLACEHOLDER_5 */
    uint8_t country_placeholder_6;              /* id=1438 off=83 type=1 COUNTRY_PLACEHOLDER_6 */
    uint8_t country_placeholder_7;              /* id=1439 off=84 type=1 COUNTRY_PLACEHOLDER_7 */
    uint8_t country_placeholder_8;              /* id=1440 off=85 type=1 COUNTRY_PLACEHOLDER_8 */
    uint8_t country_placeholder_9;              /* id=1441 off=86 type=1 COUNTRY_PLACEHOLDER_9 */
    uint8_t country_placeholder_10;             /* id=1442 off=87 type=1 COUNTRY_PLACEHOLDER_10 */
    uint8_t us_english_enabled;                 /* id=1443 off=88 type=1 US_ENGLISH_ENABLED */
    uint8_t german_enabled;                     /* id=1444 off=89 type=1 GERMAN_ENABLED */
    uint8_t italian_enabled;                    /* id=1445 off=90 type=1 ITALIAN_ENABLED */
    uint8_t swedish_enabled;                    /* id=1446 off=91 type=1 SWEDISH_ENABLED */
    uint8_t french_enabled;                     /* id=1447 off=92 type=1 FRENCH_ENABLED */
    uint8_t spanish_enabled;                    /* id=1448 off=93 type=1 SPANISH_ENABLED */
    uint8_t dutch_enabled;                      /* id=1449 off=94 type=1 DUTCH_ENABLED */
    uint8_t portuguese_enabled;                 /* id=1450 off=95 type=1 PORTUGUESE_ENABLED */
    uint8_t norwegian_enabled;                  /* id=1451 off=96 type=1 NORWEGIAN_ENABLED */
    uint8_t finnish_enabled;                    /* id=1452 off=97 type=1 FINNISH_ENABLED */
    uint8_t danish_enabled;                     /* id=1453 off=98 type=1 DANISH_ENABLED */
    uint8_t arabic_enabled;                     /* id=1454 off=99 type=1 ARABIC_ENABLED */
    uint8_t chinese_enabled;                    /* id=1455 off=100 type=1 CHINESE_ENABLED */
    uint8_t polish_enabled;                     /* id=1456 off=101 type=1 POLISH_ENABLED */
    uint8_t turkish_enabled;                    /* id=1457 off=102 type=1 TURKISH_ENABLED */
    uint8_t korean_enabled;                     /* id=1458 off=103 type=1 KOREAN_ENABLED */
    uint8_t uk_english_enabled;                 /* id=1459 off=104 type=1 UK_ENGLISH_ENABLED */
    uint8_t russian_enabled;                    /* id=1460 off=105 type=1 RUSSIAN_ENABLED */
    uint8_t lockout_speed_threshold;            /* id=1461 off=106 type=1 LOCKOUT_SPEED_THRESHOLD */
    uint8_t alpha_data_entry_screen_group_1b;   /* id=1462 off=107 type=1 ALPHA_DATA_ENTRY_SCREEN_GROUP_1B */
    uint8_t button_to_alpha_data_entry_screen_group_3;/* id=1463 off=108 type=1 BUTTON_TO_ALPHA_DATA_ENTRY_SCREEN_GROUP_3 */
    uint8_t numeric_data_entry_screen_group_1a; /* id=1464 off=109 type=1 NUMERIC_DATA_ENTRY_SCREEN_GROUP_1A */
    uint8_t button_to_numeric_data_entry_screen_group_2;/* id=1465 off=110 type=1 BUTTON_TO_NUMERIC_DATA_ENTRY_SCREEN_GROUP_2 */
    uint8_t scroll_lists_am_fm_group_5;         /* id=1466 off=111 type=1 SCROLL_LISTS_AM_FM_GROUP_5 */
    uint8_t scroll_lists_xm_cd_mp3_disc_hdd_group_6;/* id=1467 off=112 type=1 SCROLL_LISTS_XM_CD_MP3_DISC_HDD_GROUP_6 */
    uint8_t scroll_lists_nav_search_data_group_4;/* id=1468 off=113 type=1 SCROLL_LISTS_NAV_SEARCH_DATA_GROUP_4 */
    uint8_t button_to_audio_list_screen_group_9;/* id=1469 off=114 type=1 BUTTON_TO_AUDIO_LIST_SCREEN_GROUP_9 */
    uint8_t button_to_nav_list_screen_group_8;  /* id=1470 off=115 type=1 BUTTON_TO_NAV_LIST_SCREEN_GROUP_8 */
    uint8_t audio_scale_adjust_buttons_group_10;/* id=1471 off=116 type=1 AUDIO_SCALE_ADJUST_BUTTONS_GROUP_10 */
    uint8_t scroll_lists_vr_destination_entry_group_7;/* id=1472 off=117 type=1 SCROLL_LISTS_VR_DESTINATION_ENTRY_GROUP_7 */
    uint8_t video_image_display_out_of_park_group_11;/* id=1473 off=118 type=1 VIDEO_IMAGE_DISPLAY_OUT_OF_PARK_GROUP_11 */
    uint8_t warning_screen_frequency;           /* id=1474 off=119 type=1 WARNING_SCREEN_FREQUENCY */
    uint8_t maneuver_point_indication;          /* id=1475 off=120 type=1 MANEUVER_POINT_INDICATION */
    uint8_t greek_enabled;                      /* id=1476 off=121 type=1 GREEK_ENABLED */
    uint8_t japanese_enabled;                   /* id=1477 off=122 type=1 JAPANESE_ENABLED */
    uint8_t traditional_chinese_enabled;        /* id=1478 off=123 type=1 TRADITIONAL_CHINESE_ENABLED */
    uint8_t hungarian_enabled;                  /* id=1479 off=124 type=1 HUNGARIAN_ENABLED */
    uint8_t czech_enabled;                      /* id=1480 off=125 type=1 CZECH_ENABLED */
    uint8_t slovak_enabled;                     /* id=1481 off=126 type=1 SLOVAK_ENABLED */
    uint8_t brazilian_portuguese_enabled;       /* id=1482 off=127 type=1 BRAZILIAN_PORTUGUESE_ENABLED */
    uint8_t thai_enabled;                       /* id=1483 off=128 type=1 THAI_ENABLED */
    uint8_t bulgarian_enabled;                  /* id=1484 off=129 type=1 BULGARIAN_ENABLED */
    uint8_t romanian_enabled;                   /* id=1485 off=130 type=1 ROMANIAN_ENABLED */
    uint8_t slovenian_enabled;                  /* id=1486 off=131 type=1 SLOVENIAN_ENABLED */
    uint8_t croatian_enabled;                   /* id=1487 off=132 type=1 CROATIAN_ENABLED */
    uint8_t ukrainian_enabled;                  /* id=1488 off=133 type=1 UKRAINIAN_ENABLED */
    uint8_t na_french_enabled;                  /* id=1489 off=134 type=1 NA_FRENCH_ENABLED */
    uint8_t na_spanish_enabled;                 /* id=1490 off=135 type=1 NA_SPANISH_ENABLED */
    uint8_t cantonese_enabled;                  /* id=1491 off=136 type=1 CANTONESE_ENABLED */
    uint8_t estonian_enabled;                   /* id=1492 off=137 type=1 ESTONIAN_ENABLED */
    uint8_t au_english_enabled;                 /* id=1493 off=138 type=1 AU_ENGLISH_ENABLED */
    uint8_t maltese_enabled;                    /* id=1494 off=139 type=1 MALTESE_ENABLED */
    uint8_t lithuanian_enabled;                 /* id=1495 off=140 type=1 LITHUANIAN_ENABLED */
    uint8_t latvian_enabled;                    /* id=1496 off=141 type=1 LATVIAN_ENABLED */
    uint8_t irish_enabled;                      /* id=1497 off=142 type=1 IRISH_ENABLED */
    uint8_t country_placeholder_11;             /* id=1498 off=143 type=1 COUNTRY_PLACEHOLDER_11 */
    uint8_t country_placeholder_12;             /* id=1499 off=144 type=1 COUNTRY_PLACEHOLDER_12 */
    uint8_t country_placeholder_13;             /* id=1500 off=145 type=1 COUNTRY_PLACEHOLDER_13 */
    uint8_t country_placeholder_14;             /* id=1501 off=146 type=1 COUNTRY_PLACEHOLDER_14 */
    uint8_t country_placeholder_15;             /* id=1502 off=147 type=1 COUNTRY_PLACEHOLDER_15 */
    uint8_t country_placeholder_16;             /* id=1503 off=148 type=1 COUNTRY_PLACEHOLDER_16 */
    uint8_t country_placeholder_17;             /* id=1504 off=149 type=1 COUNTRY_PLACEHOLDER_17 */
    uint8_t country_placeholder_18;             /* id=1505 off=150 type=1 COUNTRY_PLACEHOLDER_18 */
    uint8_t country_placeholder_19;             /* id=1506 off=151 type=1 COUNTRY_PLACEHOLDER_19 */
    uint8_t country_placeholder_20;             /* id=1507 off=152 type=1 COUNTRY_PLACEHOLDER_20 */
    uint8_t language_region_select;             /* id=1508 off=153 type=1 LANGUAGE_REGION_SELECT */
    uint8_t composite_type;                     /* id=1509 off=154 type=1 COMPOSITE_TYPE */
    uint8_t enable_low_battery_display;         /* id=1510 off=155 type=1 ENABLE_LOW_BATTERY_DISPLAY */
    uint8_t track_name_source;                  /* id=1511 off=156 type=1 TRACK_NAME_SOURCE */
    uint8_t no_text_mp3_info;                   /* id=1512 off=157 type=1 NO_TEXT_MP3_INFO */
    uint8_t bmt_limiting;                       /* id=1513 off=158 type=1 BMT_LIMITING */
};

/* category 7 (button) -- 4 fields from SS_TSI's embedded schema (ids 1514-1517); 73 bytes */
struct V850FakeCalButtonData {
    uint8_t header[14];        /* offset 0-13, contents unconfirmed */
    uint8_t calibrate_button[2];                /* id=1514 off=14 type=1 CALIBRATE_BUTTON */
    uint8_t infotainment_switch_settings[48];   /* id=1515 off=16 type=48 INFOTAINMENT_SWITCH_SETTINGS */
    uint8_t infotainment_encoder_settings[8];   /* id=1516 off=64 type=6 INFOTAINMENT_ENCODER_SETTINGS */
    uint8_t button_sw_version;                  /* id=1517 off=72 type=1 BUTTON_SW_VERSION */
};

/* category 8 (rvc) -- 65 fields from SS_TSI's embedded schema (ids 1518-1582); 94 bytes */
struct V850FakeCalRvcData {
    uint8_t header[14];        /* offset 0-13, contents unconfirmed */
    uint8_t calibrate_rvc[2];                   /* id=1518 off=14 type=1 CALIBRATE_RVC */
    uint8_t rvs_on_hysteresis;                  /* id=1519 off=16 type=1 RVS_ON_HYSTERESIS */
    uint8_t rvs_off_hysteresis;                 /* id=1520 off=17 type=1 RVS_OFF_HYSTERESIS */
    uint8_t rvs_disable_hysteresis_speed;       /* id=1521 off=18 type=1 RVS_DISABLE_HYSTERESIS_SPEED */
    uint8_t rvs_feature_avail_video;            /* id=1522 off=19 type=1 RVS_FEATURE_AVAIL_VIDEO */
    uint8_t rvs_feature_avail_guidelines;       /* id=1523 off=20 type=1 RVS_FEATURE_AVAIL_GUIDELINES */
    uint8_t rvs_feature_avail_upa_symbols;      /* id=1524 off=21 type=1 RVS_FEATURE_AVAIL_UPA_SYMBOLS */
    uint8_t rvs_text_location;                  /* id=1525 off=22 type=1 RVS_TEXT_LOCATION */
    uint8_t rvs_steering_wheel_delta;           /* id=1526 off=23 type=1 RVS_STEERING_WHEEL_DELTA */
    uint8_t rvs_camera_rotation_x[2];           /* id=1527 off=24 type=1 RVS_CAMERA_ROTATION_X */
    uint8_t rvs_camera_rotation_y[2];           /* id=1528 off=26 type=1 RVS_CAMERA_ROTATION_Y */
    uint8_t rvs_camera_rotation_z[2];           /* id=1529 off=28 type=1 RVS_CAMERA_ROTATION_Z */
    uint8_t rvs_camera_offset_x[2];             /* id=1530 off=30 type=1 RVS_CAMERA_OFFSET_X */
    uint8_t rvs_camera_offset_y[2];             /* id=1531 off=32 type=1 RVS_CAMERA_OFFSET_Y */
    uint8_t rvs_camera_offset_z[2];             /* id=1532 off=34 type=1 RVS_CAMERA_OFFSET_Z */
    uint8_t rvs_camera_focal_length_u[2];       /* id=1533 off=36 type=1 RVS_CAMERA_FOCAL_LENGTH_U */
    uint8_t rvs_camera_focal_length_v[2];       /* id=1534 off=38 type=1 RVS_CAMERA_FOCAL_LENGTH_V */
    uint8_t rvs_camera_distort_coef_1[2];       /* id=1535 off=40 type=1 RVS_CAMERA_DISTORT_COEF_1 */
    uint8_t rvs_camera_distort_coef_2[2];       /* id=1536 off=42 type=1 RVS_CAMERA_DISTORT_COEF_2 */
    uint8_t rvs_camera_optical_offset_u;        /* id=1537 off=44 type=1 RVS_CAMERA_OPTICAL_OFFSET_U */
    uint8_t rvs_camera_optical_offset_v;        /* id=1538 off=45 type=1 RVS_CAMERA_OPTICAL_OFFSET_V */
    uint8_t rvs_camera_delta_pitch;             /* id=1539 off=46 type=1 RVS_CAMERA_DELTA_PITCH */
    uint8_t rvs_camera_delta_roll;              /* id=1540 off=47 type=1 RVS_CAMERA_DELTA_ROLL */
    uint8_t rvs_camera_delta_yaw;               /* id=1541 off=48 type=1 RVS_CAMERA_DELTA_YAW */
    uint8_t rvs_ovlay_track_width;              /* id=1542 off=49 type=1 RVS_OVLAY_TRACK_WIDTH */
    uint8_t rvs_ovlay_delta_dist_marks;         /* id=1543 off=50 type=1 RVS_OVLAY_DELTA_DIST_MARKS */
    uint8_t rvs_ovlay_num_dist_marks;           /* id=1544 off=51 type=1 RVS_OVLAY_NUM_DIST_MARKS */
    uint8_t rvs_steer_rear_axle_offset[2];      /* id=1545 off=52 type=1 RVS_STEER_REAR_AXLE_OFFSET */
    uint8_t rvs_steer_inverse_front_ratio[2];   /* id=1546 off=54 type=1 RVS_STEER_INVERSE_FRONT_RATIO */
    uint8_t rvs_steer_inverse_rear_ratio[2];    /* id=1547 off=56 type=1 RVS_STEER_INVERSE_REAR_RATIO */
    uint8_t rvs_steer_wheelbase[2];             /* id=1548 off=58 type=1 RVS_STEER_WHEELBASE */
    uint8_t rvs_steer_saturation_angle;         /* id=1549 off=60 type=1 RVS_STEER_SATURATION_ANGLE */
    uint8_t rvs_upa_center_u_pixel_1;           /* id=1550 off=61 type=1 RVS_UPA_CENTER_U_PIXEL_1 */
    uint8_t rvs_upa_center_u_pixel_2;           /* id=1551 off=62 type=1 RVS_UPA_CENTER_U_PIXEL_2 */
    uint8_t rvs_upa_center_u_pixel_3;           /* id=1552 off=63 type=1 RVS_UPA_CENTER_U_PIXEL_3 */
    uint8_t rvs_upa_center_u_pixel_4;           /* id=1553 off=64 type=1 RVS_UPA_CENTER_U_PIXEL_4 */
    uint8_t rvs_upa_center_u_pixel_5;           /* id=1554 off=65 type=1 RVS_UPA_CENTER_U_PIXEL_5 */
    uint8_t rvs_upa_center_u_pixel_6;           /* id=1555 off=66 type=1 RVS_UPA_CENTER_U_PIXEL_6 */
    uint8_t rvs_upa_center_u_pixel_7;           /* id=1556 off=67 type=1 RVS_UPA_CENTER_U_PIXEL_7 */
    uint8_t rvs_upa_center_u_pixel_8;           /* id=1557 off=68 type=1 RVS_UPA_CENTER_U_PIXEL_8 */
    uint8_t rvs_upa_center_u_pixel_9;           /* id=1558 off=69 type=1 RVS_UPA_CENTER_U_PIXEL_9 */
    uint8_t rvs_upa_center_u_pixel_10;          /* id=1559 off=70 type=1 RVS_UPA_CENTER_U_PIXEL_10 */
    uint8_t rvs_upa_center_u_pixel_11;          /* id=1560 off=71 type=1 RVS_UPA_CENTER_U_PIXEL_11 */
    uint8_t rvs_upa_center_u_pixel_12;          /* id=1561 off=72 type=1 RVS_UPA_CENTER_U_PIXEL_12 */
    uint8_t rvs_upa_center_v_pixel_1;           /* id=1562 off=73 type=1 RVS_UPA_CENTER_V_PIXEL_1 */
    uint8_t rvs_upa_center_v_pixel_2;           /* id=1563 off=74 type=1 RVS_UPA_CENTER_V_PIXEL_2 */
    uint8_t rvs_upa_center_v_pixel_3;           /* id=1564 off=75 type=1 RVS_UPA_CENTER_V_PIXEL_3 */
    uint8_t rvs_upa_center_v_pixel_4;           /* id=1565 off=76 type=1 RVS_UPA_CENTER_V_PIXEL_4 */
    uint8_t rvs_upa_center_v_pixel_5;           /* id=1566 off=77 type=1 RVS_UPA_CENTER_V_PIXEL_5 */
    uint8_t rvs_upa_center_v_pixel_6;           /* id=1567 off=78 type=1 RVS_UPA_CENTER_V_PIXEL_6 */
    uint8_t rvs_upa_center_v_pixel_7;           /* id=1568 off=79 type=1 RVS_UPA_CENTER_V_PIXEL_7 */
    uint8_t rvs_upa_center_v_pixel_8;           /* id=1569 off=80 type=1 RVS_UPA_CENTER_V_PIXEL_8 */
    uint8_t rvs_upa_center_v_pixel_9;           /* id=1570 off=81 type=1 RVS_UPA_CENTER_V_PIXEL_9 */
    uint8_t rvs_upa_center_v_pixel_10;          /* id=1571 off=82 type=1 RVS_UPA_CENTER_V_PIXEL_10 */
    uint8_t rvs_upa_center_v_pixel_11;          /* id=1572 off=83 type=1 RVS_UPA_CENTER_V_PIXEL_11 */
    uint8_t rvs_upa_center_v_pixel_12;          /* id=1573 off=84 type=1 RVS_UPA_CENTER_V_PIXEL_12 */
    uint8_t k_upa_type;                         /* id=1574 off=85 type=1 K_UPA_TYPE */
    uint8_t rvs_base_image_resolution;          /* id=1575 off=86 type=1 RVS_BASE_IMAGE_RESOLUTION */
    uint8_t rvs_display_image_size;             /* id=1576 off=87 type=1 RVS_DISPLAY_IMAGE_SIZE */
    uint8_t rvs_camera_disp_border_width;       /* id=1577 off=88 type=1 RVS_CAMERA_DISP_BORDER_WIDTH */
    uint8_t rvs_rcta_center_u_pixel_1;          /* id=1578 off=89 type=1 RVS_RCTA_CENTER_U_PIXEL_1 */
    uint8_t rvs_rcta_center_v_pixel_1;          /* id=1579 off=90 type=1 RVS_RCTA_CENTER_V_PIXEL_1 */
    uint8_t rvs_rcta_center_u_pixel_2;          /* id=1580 off=91 type=1 RVS_RCTA_CENTER_U_PIXEL_2 */
    uint8_t rvs_rcta_center_v_pixel_2;          /* id=1581 off=92 type=1 RVS_RCTA_CENTER_V_PIXEL_2 */
    uint8_t rvc_option_disable;                 /* id=1582 off=93 type=1 RVC_OPTION_DISABLE */
};

/*
 * Real instantiated data for each category -- see the comment above
 * for what "real" means here (byte-accurate layout and size, mostly
 * zero-valued content). `calibrate_<x>` is 2 bytes per
 * cal_properties.md; `{1, 0}` is this device's own guess at its
 * value, not a confirmed real one.
 */
static const struct V850FakeCalTunerData v850fake_cal_tuner_data = {
    .calibrate_tuner = {1, 0},
};

static const struct V850FakeCalAudioData v850fake_cal_audio_data = {
    .num_volume_steps = 40,
    .calibrate_audio = {1, 0},
};

static const struct V850FakeCalEqData v850fake_cal_eq_data = {
    .calibrate_eq = {1, 0},
};

static const struct V850FakeCalLightingData v850fake_cal_lighting_data = {
    .calibrate_lighting = {1, 0},
};

/* Layout checks against SS_TSI's schema table (last field offset + size). */
QEMU_BUILD_BUG_ON(sizeof(struct V850FakeCalTunerData) != 1611);
QEMU_BUILD_BUG_ON(sizeof(struct V850FakeCalAudioData) != 420);
QEMU_BUILD_BUG_ON(sizeof(struct V850FakeCalEqData) != 1073);
QEMU_BUILD_BUG_ON(sizeof(struct V850FakeCalLightingData) != 270);
QEMU_BUILD_BUG_ON(sizeof(struct V850FakeCalSystemData) != 818);
QEMU_BUILD_BUG_ON(sizeof(struct V850FakeCalBrandData) != 231);
QEMU_BUILD_BUG_ON(sizeof(struct V850FakeCalCountryData) != 159);
QEMU_BUILD_BUG_ON(sizeof(struct V850FakeCalButtonData) != 73);
QEMU_BUILD_BUG_ON(sizeof(struct V850FakeCalRvcData) != 94);
QEMU_BUILD_BUG_ON(offsetof(struct V850FakeCalSystemData, rotary_touch_hmi) != 350);

static const struct V850FakeCalSystemData v850fake_cal_system_data = {
    .welcome_animation_available = 1,   /* the car-on welcome animation exists */
    .calibrate_systems = {1, 0},
    .rotary_touch_hmi = 1,
    /* 2013 US Chevrolet Volt feature set (values chosen from the property
     * names; "1" = enabled).  Semantics of each were confirmed only as far
     * as HMI_AL's Update_*_Cals consumers treat them as on/off flags. */
    .enable_tx_time_of_day = 1,
    .hvac_radio_display_enable = 1,
    .phone_support = 1,
    .oat_display_enable = 1,
    .confirmation_beep_audio_feedback_customization_menu = 1,
    .bluetooth_hfp = 1,
    .chargelevelpreference_feature_enable = 1, /* Volt charge-level preference */
    .enable_picture_viewer = 1,
    .gracenotes_disable = 1,                   /* no Gracenote DB in the emulation */
    .enable_tx_gps_geographical_position = 1,
    .enable_tx_gps_elevation_heading = 1,
    /* HMI_AL's Update_HMIProxy_Cals forwards both of these to DP with the
     * real calibration value:
     *   FUN_0011e3b0(0x501=ENABLE_XM_DATA_SERVICES, &v) -> WriteDPValue(0x1c0001e8, v)
     *   FUN_0011e3b0(0x506=XM_MOVIES,               &v) -> WriteDPValue(0x52000035, v)
     * Unlike the sibling XM_STOCKS (0x503) / XM_SPORTS (0x504) calls in the
     * same function, which discard the value actually read and always write
     * a hardcoded DP of 0 -- those two can never be turned on via CAL,
     * regardless of value; XM_MOVIES has no such override. */
    .enable_xm_data_services = 1,
    .xm_movies = 1,
    /* XM_FUEL (0x502): like XM_MOVIES (and unlike XM_STOCKS/XM_SPORTS
     * above), Update_HMIProxy_Cals forwards its real read value to DP
     * (WriteDPValue(0x5200002a, v)) rather than a hardcoded 0. */
    .xm_fuel = 1,
};

static const struct V850FakeCalBrandData v850fake_cal_brand_data = {
    .calibrate_vehicle = {1, 0},
    .bluetooth_module_device_name_string = "Chevy Volt",
};
static const struct V850FakeCalCountryData v850fake_cal_country_data = {
    .calibrate_country = {1, 0},
    /* US 2013 Volt: left-hand drive (0), 12/24h unknown, clock + date shown. */
    .drive_side = 0,
    .clock_tod_display_enable = 1,
    .clock_date_display_enable = 1,
    /* Languages: US English, North-American French and Spanish.  The
     * HMI_AL language list is built from the *_ENABLED flags (valid
     * values 1..3, anything else = unavailable); LANGUAGE_DEFAULT indexes
     * its language-id table (index 0 -> language id 0, US English). */
    .us_english_enabled = 1,
    .na_french_enabled = 1,
    .na_spanish_enabled = 1,
    .language_default = 0,
    /* .language_region_select deliberately left 0: value 1 (the likely
     * North-America selection) makes the guest's ser1 tty wedge after the
     * first echoed char (LOG 2026-12-08); 2 and 3 do not. Cause unknown. */
};
static const struct V850FakeCalButtonData v850fake_cal_button_data = {
    .calibrate_button = {1, 0},
};
static const struct V850FakeCalRvcData v850fake_cal_rvc_data = {
    .calibrate_rvc = {1, 0},
};

struct V850FakeCalCategory {
    const char *name;      /* short name, used only in this device's
                             * own logging */
    const char *filename;  /* the real $CALDATA_ROOT/.cal_<x>.bin name,
                             * for reference only -- this device never
                             * touches a filesystem itself */
    const uint8_t *data;   /* real struct instance's bytes, sent in
                             * V850FAKE_CAL_CHUNK_MAX_DATA-byte slices
                             * -- see v850fake_build_cal_chunk_reply() */
    uint16_t size;          /* sizeof() of that same instance */
};

/*
 * These nine categories now send real, byte-accurate-layout struct
 * data (see "Per-category layout structs" above) rather than short
 * placeholder strings -- SS_V850_Proxy itself only moves these bytes
 * around opaquely (see this file's header comment), it never parses
 * them, so it won't tell us whether the *values* (mostly zero -- see
 * above) are right, only whether the *shape* (size, chunking) is.
 *
 * **On-disk format solved 2026-12-06** (see `investigations/
 * qnx-panasonic-emulation/LOG.md`'s "Solved: the real
 * `.cal_<category>.bin` on-disk format..." and "Found the real name
 * of `elf_0x207d8400`..." entries): `fs0_extracted/elf_0x207d8400` is
 * **`SS_CalReader_Utility`** (real name, confirmed via
 * `startup_ccr.sh.extracted`'s `GET_CALS` shell function -- retracts
 * the earlier "SS_SystemManager" guess, a different real binary). It
 * `open()`s/`mmap()`s each category's file directly (confirmed via
 * its real `open`/`lseek`x3/`mmap` calls) and, given a property name
 * on argv, resolves it through a compiled-in 9-category schema
 * (72-byte records: `name[64]`/`id`(u32)/`type_code`(u16)/
 * `byte_offset`(u16)) to a `{offset, width, count}` slice of that
 * mmap'd blob, printing `NAME=decimal_value` to stdout -- widths are
 * u8/u16/u32/u64 LE only (the other 4 switch cases are unimplemented).
 * So each `.cal_<x>.bin` is just a flat byte blob, a short (~13-byte,
 * contents still unconfirmed) header, then packed fixed-offset
 * fields -- no container format. Confirmed directly: `CALIBRATE_TUNER`
 * = property id 0, type_code 1, **byte offset 14** in
 * `.cal_tuner.bin`. Three other sampled properties (`CALIBRATE_EQ`/
 * `LIGHTING`/`SYSTEMS`) land exactly on this schema's own
 * category-boundary ids (556/778/809), confirming these 9 schema
 * categories are the same 9 as this table, in the same order.
 *
 * **Consumer side also mapped**: `GET_CALS` shells out to
 * `SS_CalReader_Utility`, captures its `NAME=value` stdout, and
 * `export`s it -- every real `startup_ccr.sh` call site treats the
 * result as a **plain decimal integer**, compared as a boolean
 * (`"0"`/`"1"`) or a small enum (region/language codes in a `case`),
 * never as a raw byte/bitmask. `CALIBRATE_TUNER` itself isn't called
 * from that script; its schema record is byte-for-byte duplicated
 * into a second binary, `elf_0x205e2c00` (likely `NS_NPService`,
 * `sys_manager.conf.extracted` queue `NS_NPS`) -- a persistent
 * runtime server exposing the same mechanism over IPC instead of a
 * one-shot CLI. `SS_TSI` (real, tuner-related binary) contains both
 * `"CALIBRATE_TUNER"` and `"NS_NPS"` as literals with no shell-out
 * strings, implying it queries `NS_NPService` for this property at
 * runtime -- but the exact call site resisted both Ghidra's auto-xrefs
 * and a raw-pointer scan (PIC code, likely a `MOVW`/`MOVT` immediate
 * pair rather than a stored pointer -- not yet chased down).
 *
 * **Full name->{file,offset,type} table extracted 2026-12-06/07,
 * final**: `investigations/qnx-panasonic-emulation/reference/
 * cal_properties.md` (+ raw dump `cal_properties_raw.txt` in the same
 * dir) lists every property this schema knows about, mechanically
 * read out of the file's own static tables (not guessed). tuner/
 * audio/equalization/lighting (ids 0-808, 809 properties) are fully
 * solid -- real parameter names, each with a concrete byte offset.
 * system (809-1315) is solid for only ~162 of its 507 declared ids --
 * root cause confirmed, not just suspected: the lookup arithmetic is
 * exactly right, the real backing data on disk is just shorter than
 * the declared capacity, so past it the formula walks into other
 * static data (e.g. id 901 reads back `.cal_equalization.bin`'s own
 * filename bytes from an unrelated table). brand/country/button/rvc
 * (1316-1582) are unresolved, garbage for every id -- a different,
 * deeper cause (two relocation constants that never resolve to valid
 * data, possibly because this binary was memory-snapshot-recovered
 * rather than read from disk -- see this file's own header comment)
 * -- left as a real, acknowledged gap rather than guessed at further.
 *
 * **Still open**: confirming `SS_TSI` treats `CALIBRATE_TUNER`'s byte
 * the same decimal-compare way as everything else found so far;
 * `type_code`'s exact meaning -- the per-category structs just below
 * use an *empirical* field size (the real on-disk gap to the next
 * known field) rather than trusting `type_code` directly, because
 * that empirical data contradicts the `FUN_00109a30` 8-entry
 * width-table theory for `type_code=1` (see this file's LOG.md entry
 * "Added per-file layout structs..." 2026-12-07); the ~13-byte
 * per-file header's own contents; the brand/country/button/rvc
 * portion of the property table above. rvc is separately already
 * known to belong to SS_RVC (modeled elsewhere in this project),
 * independent of this table.
 */
#define V850FAKE_CAL_ENTRY(cat, file, var) \
    { cat, file, (const uint8_t *)&(var), (uint16_t)sizeof(var) }

static const struct V850FakeCalCategory v850fake_cal_categories[9] = {
    V850FAKE_CAL_ENTRY("tuner",        ".cal_tuner.bin",
                        v850fake_cal_tuner_data),
    V850FAKE_CAL_ENTRY("audio",        ".cal_audio.bin",
                        v850fake_cal_audio_data),
    V850FAKE_CAL_ENTRY("equalization", ".cal_equalization.bin",
                        v850fake_cal_eq_data),
    V850FAKE_CAL_ENTRY("lighting",     ".cal_lighting.bin",
                        v850fake_cal_lighting_data),
    V850FAKE_CAL_ENTRY("system",       ".cal_system.bin",
                        v850fake_cal_system_data),
    V850FAKE_CAL_ENTRY("brand",        ".cal_brand.bin",
                        v850fake_cal_brand_data),
    V850FAKE_CAL_ENTRY("country",      ".cal_country.bin",
                        v850fake_cal_country_data),
    V850FAKE_CAL_ENTRY("button",       ".cal_button.bin",
                        v850fake_cal_button_data),
    V850FAKE_CAL_ENTRY("rvc",          ".cal_rvc.bin",
                        v850fake_cal_rvc_data),
};
#undef V850FAKE_CAL_ENTRY

/* Real checksum algorithm, FUN_0010496c (confirmed 2026-12-06, user's
 * own independent decompile): the arithmetic negation (two's
 * complement) of the sum of the buffer's own bytes read as
 * little-endian uint32 words, over exactly `len & ~3` bytes -- any
 * trailing 1-3 bytes are not included. Only consulted by
 * SS_V850_Proxy against an already-existing file, which this
 * device's force flag (see V850FAKE_CAL_ACK_FORCE_OFF) makes it never
 * do -- computed correctly anyway, for when/if that stops being
 * true. */
static uint32_t v850fake_cal_file_checksum(const uint8_t *data, uint16_t len)
{
    uint32_t sum = 0;
    uint16_t aligned = len & ~3;
    uint16_t i;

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
 * 0x62 section for the exact field layout. Each category's chunk
 * count is now the real `ceil(size / V850FAKE_CAL_CHUNK_MAX_DATA)`,
 * matching however many chunks v850fake_build_cal_chunk_reply() will
 * actually need to send that category's real struct data -- a
 * mismatch here (this device's earlier bug, back when every category
 * was a single short placeholder) leaves that category's transfer
 * permanently incomplete.
 */
static void v850fake_build_cal_wakeup_ack(uint8_t out[V850FAKE_CAL_ACK_LEN])
{
    size_t i;

    memset(out, 0, V850FAKE_CAL_ACK_LEN);
    out[0] = V850FAKE_CAL_SUBOP_WAKEUP;
    out[V850FAKE_CAL_ACK_FORCE_OFF] = 1;
    out[V850FAKE_CAL_ACK_WINDOW_OFF] = V850FAKE_CAL_ACK_WINDOW_SIZE;
    for (i = 0; i < ARRAY_SIZE(v850fake_cal_categories); i++) {
        const uint8_t *d = v850fake_cal_categories[i].data;
        uint16_t len = v850fake_cal_categories[i].size;
        uint8_t chunks = (uint8_t)((len + V850FAKE_CAL_CHUNK_MAX_DATA - 1) /
                                    V850FAKE_CAL_CHUNK_MAX_DATA);

        wr_be16(out + V850FAKE_CAL_ACK_SIZES_OFF + i * 2, len);
        wr_be32(out + V850FAKE_CAL_ACK_CKSUM_OFF + i * 4,
                v850fake_cal_file_checksum(d, len));
        out[V850FAKE_CAL_ACK_COUNTS_OFF + i] = chunks;
    }
}

/*
 * Builds one chunk (`chunk_idx`) of a CAL-group reply (msg 0x62
 * data[0]=GROUP) for category `category_idx` (0-8, decoded by the
 * caller from the request's data[1] tag, *not* its data[2] -- see
 * this file's header comment). `echo_tag` is that same data[1],
 * echoed back unchanged on every chunk. `chunk_idx` addresses byte
 * range [chunk_idx * V850FAKE_CAL_CHUNK_MAX_DATA,
 * + V850FAKE_CAL_CHUNK_MAX_DATA) of that category's real struct data
 * (truncated at the category's real size for its last chunk).
 * Called in a loop by cal_on_msg(), once per chunk in the whole
 * outstanding window, not once per request -- see that call site's
 * comment. Returns the reply length (V850FAKE_CAL_CHUNK_HDR_LEN +
 * payload length), or 0 if category_idx is out of range or
 * `chunk_idx` is past the category's last real chunk (the loop's
 * termination condition).
 */
static uint8_t v850fake_build_cal_chunk_reply(
    uint8_t category_idx, uint8_t echo_tag, uint8_t chunk_idx,
    uint8_t out[V850FAKE_CAL_CHUNK_MAX_LEN])
{
    const uint8_t *d;
    uint16_t size;
    uint32_t off;
    uint16_t len;

    if (category_idx >= ARRAY_SIZE(v850fake_cal_categories)) {
        return 0;
    }
    d = v850fake_cal_categories[category_idx].data;
    size = v850fake_cal_categories[category_idx].size;
    off = (uint32_t)chunk_idx * V850FAKE_CAL_CHUNK_MAX_DATA;
    if (off >= size) {
        return 0;
    }
    len = (uint16_t)MIN(V850FAKE_CAL_CHUNK_MAX_DATA, size - off);

    out[0] = V850FAKE_CAL_SUBOP_GROUP;
    out[1] = echo_tag;
    out[2] = chunk_idx;
    memcpy(out + V850FAKE_CAL_CHUNK_HDR_LEN, d + off, len);
    return V850FAKE_CAL_CHUNK_HDR_LEN + (uint8_t)len;
}


static bool cal_on_msg(struct V850FakeState *s, const V850FakeModule *self,
                       const V850Msg *m)
{
    uint8_t sub_op;

    /*
     * Other senders to key 0xa0 (found 2026-12-08; none waits for a reply):
     *  - MMP_DIAG (src 0xaa; elf_0x206f8400, FUN_0010500c) sends 0xeb,
     *    0x52 and 0x5e. Seen: 0xeb [0x10, a, b] (FUN_001052ac) and
     *    0xeb [0x11, a] (FUN_00105228). Send failures are only logged.
     *  - SUM (src 0x0c) sends 0x99 [1] (FUN_00111178(0xa0,0x99,1,..)); its
     *    dispatcher also answers a V850 0x9a request with it.
     */
    if (m->id == 0xeb && m->data_len >= 3 && m->data[0] == 0x10) {
        /*
         * MMP_DIAG's mic manager (SS_Mic_Man_Module / MICM, FUN_0010945c):
         * reads the mic line voltage through the TPS ADC, classifies it
         * (FUN_001065b4: 1=short-to-battery, 2=short-to-ground, 3=open,
         * 4=normal) and reports three flags, one per fault kind:
         * data[1] = fault 1/2/3 (battery/ground/open), data[2] = 2 if that
         * fault is present, 3 if not. A healthy line is (1,3)(2,3)(3,3).
         * Seeing (1,2) means MICM read the mic line as shorted to battery
         * -- the emulated TPS ADC has no real input -- and it also logs
         * DTC B2625 "short to battery" ("sent to v850").
         */
        static const char *const fault[] = { "?", "short-to-battery",
                                             "short-to-ground", "open" };
        uint8_t f = m->data[1];

        v850fake_log(self, m, "MICM mic-line diag: %s fault %s, no reply "
                     "expected", f >= 1 && f <= 3 ? fault[f] : fault[0],
                     m->data[2] == 2 ? "PRESENT" : m->data[2] == 3 ?
                     "clear" : "(unknown level)");
        return true;
    }
    if (m->id == 0xeb && m->data_len >= 2 && m->data[0] == 0x0f) {
        /* SS_TSI FUN_00102fc4: classification (1..4) of a P17 0xa0 reading */
        v850fake_log(self, m, "TSI P17 sensor class %u (from a P17 0xa0 "
                     "reading), no reply expected", m->data[1]);
        return true;
    }
    if (m->id == 0xeb || m->id == 0x52 || m->id == 0x5e) {
        v850fake_log(self, m, "diag command 0x%02x, data %02x %02x %02x "
                     "(sender MMP_DIAG/TSI; meaning not decoded), no reply "
                     "expected", m->id, m->data[0], m->data[1], m->data[2]);
        return true;
    }
    if (m->id == 0x99) {
        v850fake_log(self, m, "SUM notify (data[0]=%u), no reply expected",
                     m->data[0]);
        return true;
    }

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
        uint8_t chunk;
        uint8_t sent = 0;

        /*
         * Push every not-yet-queued chunk of this category's real
         * struct data -- not just the one at window_start -- resuming
         * from a per-category cursor (s->cal_next_chunk[], reset at
         * device reset) rather than restarting from window_start each
         * time. v850fake_reply() just queues (v850fake_txq_push());
         * each queued chunk goes out on a later idle tick via
         * v850fake_arm_next_frame(), one per tick, same as it always
         * has -- see v850fake.c's V850FAKE_TXQ_LEN comment.
         *
         * Found by boot test (2026-12-07): the real SS_V850_Proxy
         * sends a GROUP request per category and retries it (same
         * window_start=0 every time -- it never actually advances)
         * a couple of times before giving up on a category, but each
         * retry *does* buy more drain time, roughly enough for a few
         * more chunks each. Blasting the whole window on the first
         * request overflowed the tx queue (first attempt at this
         * fix); only ever answering the first request and ignoring
         * repeats (second attempt) left multi-chunk categories
         * (14/4/9/2 chunks) stuck at however many ticks drained
         * before the proxy's first give-up window closed. Resuming
         * the cursor on every repeat spends those otherwise-wasted
         * retry windows on the rest of the data instead.
         */
        if (category_idx < ARRAY_SIZE(v850fake_cal_categories)) {
            uint8_t last_category = v850fake_cal_last_category(s);
            uint8_t next_chunk = v850fake_cal_next_chunk(s, category_idx);

            /*
             * The proxy only asks for a new category once it's done
             * with the last one (whether that one finished or it
             * gave up) -- so any of *our* still-queued chunks for
             * that old category are now stale: the proxy's receive
             * state has moved on and will just reject them, and
             * worse, draining them first delays every chunk behind
             * them, including this new category's. Found by boot
             * test (2026-12-07): without this, a new category's
             * first "TX(next)" right after its request log line
             * turned out to still be an old, already-abandoned
             * category's leftover chunk (confirmed by its tag/chunk-
             * index bytes), not the new category's own reply.
             */
            if (last_category != 0xff && last_category != category_idx) {
                v850fake_cal_flush_stale(
                    s, (uint8_t)(last_category + V850FAKE_CAL_TAG_BIAS));
            }
            v850fake_cal_set_last_category(s, category_idx);

            for (chunk = next_chunk; ; chunk++) {
                uint8_t reply[V850FAKE_CAL_CHUNK_MAX_LEN];
                uint8_t reply_len = v850fake_build_cal_chunk_reply(
                    category_idx, echo_tag, chunk, reply);

                if (!reply_len) {
                    break;
                }
                v850fake_reply(s, self, m, m->id + 1, reply, reply_len);
                sent++;
            }
            v850fake_cal_set_next_chunk(s, category_idx,
                                        (uint8_t)(next_chunk + sent));
        }

        if (sent) {
            v850fake_log(self, m,
                         "CAL-group %u request (window_start=%u), replying "
                         "0x%02x with %u real struct chunk(s) (%s)",
                         category_idx, window_start, m->id + 1, sent,
                         v850fake_cal_categories[category_idx].name);
        } else if (category_idx >= ARRAY_SIZE(v850fake_cal_categories)) {
            v850fake_log(self, m,
                         "CAL-group request, category_idx=%u/window_start=%u "
                         "out of range, no reply sent",
                         category_idx, window_start);
        } else {
            v850fake_log(self, m,
                         "CAL-group %u request (window_start=%u), already "
                         "fully delivered (%s), nothing left to send",
                         category_idx, window_start,
                         v850fake_cal_categories[category_idx].name);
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
