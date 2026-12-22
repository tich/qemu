/*
 * v850fake module: display/HMI status pushes -- module 0x09, dst key 0x51.
 *
 * Recovered 2026-12-08 by hooking the IPC send primitive in every QNX
 * process and decompiling the senders (see LOG.md). Three different QNX
 * processes push state to this key; every one of them is fire-and-forget
 * (the send helpers only return a transmit status, nothing waits for an
 * answer), so this module only decodes and logs -- no reply is sent:
 *
 *   src 0x33 TSI_MID       op 0xe0  SS_TSI forwards a message it received
 *                                    (FUN_00108308 -> FUN_00112da4 with
 *                                    internal message 0x2423); payload
 *                                    seen: 02 02 10 00 / 02 03 00 00
 *   src 0x52 HMI_MID       op 0xfe  HMI_AL init blob (39 bytes, FUN_0016b5d0
 *                                    wire path -- local named-queue path is
 *                                    used instead for non-remote dsts)
 *   src 0xd0 MediaService  op 0xa3  frame d0 51 a3 06 <n> 00: n = 0,2,3,4,5,5..
 */

#include "qemu/osdep.h"
#include <time.h>
#include "v850fake_priv.h"
#include "v850fake_vocab.h"
#include "qemu/log.h"
#include "qemu/timer.h"

/*
 * Paced script of pushes: v850fake's outgoing queue holds only a few frames, so a burst
 * silently drops the tail (found 2026-12-08: the last four of ~20 were lost). The script is
 * queued here and drained one message per idle link slot by hmi_on_idle().
 */
#define HMI_SCRIPT_MAX 64
static struct HmiScriptEntry {
    uint8_t src, dst, op, len;
    uint32_t at_ms;             /* earliest send time after the first script entry went out */
    uint8_t data[0x68];
} hmi_script[HMI_SCRIPT_MAX];
static unsigned hmi_script_len, hmi_script_pos;
static int64_t hmi_script_t0;
static uint32_t hmi_script_next_at;   /* at_ms for the entry added next (see hmi_script_add) */

static void hmi_script_add(uint8_t src, uint8_t dst, uint8_t op,
                           const void *data, uint8_t len)
{
    struct HmiScriptEntry *e;

    if (hmi_script_len == HMI_SCRIPT_MAX || len > sizeof(e->data)) {
        return;
    }
    e = &hmi_script[hmi_script_len++];
    e->src = src;
    e->dst = dst;
    e->op = op;
    e->len = len;
    e->at_ms = hmi_script_next_at;
    if (data) {
        memcpy(e->data, data, len);
    }
}

static void hmi_on_idle(struct V850FakeState *s, const V850FakeModule *self)
{
    if (hmi_script_pos < hmi_script_len) {
        const struct HmiScriptEntry *e = &hmi_script[hmi_script_pos];
        int64_t now = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);

        if (!hmi_script_t0) {
            hmi_script_t0 = now;
        }
        if (e->at_ms && now - hmi_script_t0 < e->at_ms) {
            return;
        }
        hmi_script_pos++;

        v850fake_send(s, self, e->src, e->dst, e->op, e->data, e->len);
    }
}

/*
 * Power key (VOL/PWR push = GUI key 2 = TogglePower).  HMI_AL answers a short press with the
 * 0xfe blob `00 [class] 01` (data[2] = function code 1 = TogglePower) but only while an audio
 * source is active (with DP 0x1c0000f0 == 0x15 "none" it sends nothing).  The real V850 turns
 * that into a mode-manager audio-mode frame `12 52 55 02 [mode][state]`: mode 0 = off -> DP
 * 0x1c0000f0 = 0x15, which makes the GUI show the "radio off" view (Volt background, date and
 * time); mode 2 = FM -> back to the radio.  So: OFF is triggered by the blob, ON by the key
 * itself (v850fake_hmi_power_key, called from the key injector on the power key's press).
 */
static bool hmi_powered = true;

static void hmi_queue_mode(uint8_t mode, uint8_t state)
{
    const uint8_t d[2] = { mode, state };

    hmi_script_add(V850FAKE_MOD_UNK12, V850FAKE_QNX_HMI_A, 0x55, d, sizeof(d));
}

void v850fake_hmi_power_key(void)
{
    if (!hmi_powered) {
        hmi_powered = true;
        qemu_log("v850fake: power key while off: audio mode FM (radio on)\n");
        hmi_queue_mode(2, 2);
    }
}

static void hmi_queue_l2_aqa(void)
{
    /* Mode-manager audio state (HMI_AL HandleModeMessage 0x198ee0 -> ChangeAudioSource ->
     * DP 0x1c0000f0 = TranslateAS(mode); mode 0 = 0x15 "no source"). The GUI leaves the welcome
     * view only if DP 0x1c0000f0 != 0x15 when AQA reports the animation stopped, so send a
     * source before the animation request. Layout [mode][sub]; mode ids undecoded, 2 ->
     * HMI source 1. */
    /* HMI_AL's dwBufSize = data_len + 4 (security frames show 5 for 1 data byte), and
     * FUN_00198ee0 requires 6, so the payload is 2 bytes: [mode][sub]. */
    static const uint8_t mode_msg[2] = { 2, 0 };

    hmi_script_add(V850FAKE_MOD_UNK12, V850FAKE_QNX_HMI_A, 0x55, mode_msg, sizeof(mode_msg));
        /*
         * AQA config frame (V850 FUN_0007a428: src ladr 0x41, dst 0x40, opcode 0x7e), relayed by
         * SS_SCM_IPC as message 0x2410 to AQA_MID and handled by HandleAqaConfigNtf
         * (FUN_001027fc). data[i] = msg[4 + i]: data[13] = V850FakeVehicleBrand (selects the welcome clip), msg[0xb]/[0xc]/[0xd] the
         * animation flags (all 1 = welcome animation will play -> AQA/Play/State 7),
         * the rest are the CAL constants read from the V850 image.
         */
        {
            static const uint8_t aqa_cfg[17] = {
                0x00, 0x87, 0x0e, 0x00, 0x88, 0x00, 0x14, 0x01,
                0x01, 0x01, 0x00, 0xa2, 0x42, V850FAKE_BRAND_VOLT_LHD, 0x00, 0x00, 0x00,
            };

            /* audio-cue request (opcode 0x77): data[0] = cue id (2 welcome, 3 crank, 4 run,
             * 5 goodbye, 7 green), data[1] = 1 (play request) */
            static const uint8_t aqa_cue[4] = { 2, 1, 0, 0 };
            static const uint8_t aqa_anim[5] = { 1, 1, 0, 0, 0 };

            hmi_script_add(0x41, V850FAKE_QNX_AQA, 0x7e, aqa_cfg, sizeof(aqa_cfg));
            hmi_script_add(0x41, V850FAKE_QNX_AQA, 0x77, aqa_cue, sizeof(aqa_cue));
            /* animation request (opcode 0x7c, FUN_001055a0): data[1] = 1 start, 2/3 stop/done */
            hmi_script_add(0x41, V850FAKE_QNX_AQA, 0x7c, aqa_anim, sizeof(aqa_anim));
        }
}

static void hmi_queue_l3_burst(void)
{
        static const struct V850FakeInTunerStatus tuner = {
            .mode = 0, .freq_bcd_hi = 0x10, .freq_bcd_lo = 0x11, /* FM 101.1 */
            .station_name = "CCR FM  ",
        };
        static const struct V850FakeInNavDimming day = { .night = 0 };
        static const struct V850FakeInSecurityStatus sec = {
            .state = V850FAKE_SECURITY_NORMAL,
        };
        /* FUN_0009bb88 id 0x23 (FUN_000b9bce): (0xe2,0x07) types 1, 4, 3, 6 (data lengths). */
        static const struct { uint8_t type, body, len; } recs[] = {
            { 1, 0x48, 0x54 }, { 4, 0x5c, 0x68 }, { 3, 8, 0x14 }, { 6, 0xc, 0x18 },
        };
        /* ids 7, 8, 0x1e, 0x1d, 0x36, 0x20 (XM id 0xe skipped, 0x10 not decoded), zero bodies. */
        static const struct { uint8_t src, op, len; } more[] = {
            { V850FAKE_MOD_AUDIO, 0x05, 0x23 }, { V850FAKE_MOD_HMI, 0xe7, 1 },
            { V850FAKE_MOD_HMI, 0xb7, 3 }, { V850FAKE_MOD_HMI, 0x6b, 3 },
            { V850FAKE_MOD_HMI, 0xb7, 3 }, { V850FAKE_MOD_HMI, 0x65, 2 },
        };
        /* tail of the sequence: five 0x51/0xec status records (data[0] = type), zero bodies. */
        static const struct { uint8_t type, len; } ec[] = {
            { 0x0b, 4 }, { 9, 0xc }, { 0x0a, 0x4e }, { 8, 0x1b }, { 0x14, 6 },
        };
        uint8_t r[0x68];
        uint8_t rtc[17];
        time_t now = time(NULL);
        struct tm tm;
        int i;

        /* Date/time (V850 FUN_000a28c0, first entry of the module-9 refresh list): 07 -> SysMgr
         * op 0xb9 len 0x11. [0..1] year BE, month, day, hour, min, sec, 0 = the V850's clock
         * ("LocalTime"); [8..14] the same minus the tz offset (log only); [15],[16] tz offset
         * h/min. Host local time is used, tz offset 0 (the HMI shows the first group). */
        localtime_r(&now, &tm);
        memset(rtc, 0, sizeof(rtc));
        rtc[0] = (tm.tm_year + 1900) >> 8;
        rtc[1] = (tm.tm_year + 1900) & 0xff;
        rtc[2] = tm.tm_mon + 1;
        rtc[3] = tm.tm_mday;
        rtc[4] = tm.tm_hour;
        rtc[5] = tm.tm_min;
        rtc[6] = tm.tm_sec;
        memcpy(rtc + 8, rtc, 7);
        hmi_script_add(V850FAKE_MOD_UNK07, V850FAKE_QNX_SYSMGR, 0xb9, rtc, sizeof(rtc));

        qemu_log("v850fake: PM L3 reached: queueing the V850 state burst (paced, one per idle slot)\n");
        hmi_script_add(V850FAKE_MOD_TUNER, V850FAKE_QNX_HMI_A, V850FAKE_IN_TUNER_TUNER_FREQ,
                       &tuner, sizeof(tuner));
        hmi_script_add(V850FAKE_MOD_HMI, V850FAKE_QNX_HMI_A, V850FAKE_IN_HMI_NAV_DIMMING,
                       &day, sizeof(day));
        for (i = 0; i < 4; i++) {
            memset(r, 0, sizeof(r));
            r[0] = 1;
            r[3] = recs[i].type;
            r[4] = recs[i].body;
            if (recs[i].type == 1) {
                /*
                 * f1b[1] (v850fake_vocab.h's HandleConfigStatusMessage
                 * comment: "DP 0x1c00013b") gates the XM-data-services home
                 * tiles (Movies/Fuel/...). Every other byte here is memset
                 * to 0 above; set this one so HMI_AL sees it. offsetof(),
                 * not a hand-counted byte index, to avoid an off-by-N error.
                 */
                r[3 + offsetof(struct V850FakeInConfigRecord1, f1b) + 1] = 1;
            }
            hmi_script_add(V850FAKE_MOD_UNKE2, V850FAKE_QNX_HMI_A, V850FAKE_IN_UNKE2_OP07,
                           r, recs[i].len);
        }
        hmi_script_add(V850FAKE_MOD_SECURITY, V850FAKE_QNX_HMI_A,
                       V850FAKE_IN_SECURITY_STATUS, &sec, sizeof(sec));
        for (i = 0; i < 6; i++) {
            memset(r, 0, sizeof(r));
            if (more[i].op == 0xe7) {
                /* HMI/0xe7 = ignition state (FUN_0009c060): 0 off, 1 off-sequence done,
                 * 2 accessory, 3 run, 4 crank. HMI_AL FUN_00117520 -> DP 0x1c0000ad. A zero
                 * body means "off" and overwrites HMI_AL's default of 3 (run). */
                r[0] = V850FAKE_IGN_RUN;
            } else if (more[i].op == 0xb7) {
                /* HMI/0xb7 (HMI_OPB7, FUN_0019d8ec): (id, value) pairs. Zero bodies are no-ops;
                 * id 10 -> SendHMIEvent(0x102 if val==0 else 0x101), id 11 -> DP 0x1c00013e. */
                r[0] = 1;
                r[1] = (i == 2) ? 0x0a : 0x0b;
                r[2] = 0;
            }
            hmi_script_add(more[i].src, V850FAKE_QNX_HMI_A, more[i].op, r, more[i].len);
        }
        /* The same ignition byte also goes to APP_SUM (USBUPDT_MID queue): type 1 = ACC/ignition
         * state (g_u8SUMVehcACCStatus), type 2 = vehicle movement (0 = parked). */
        {
            static const uint8_t sum_ign[2] = { 1, V850FAKE_IGN_RUN };
            static const uint8_t sum_move[2] = { 2, 0 };

            hmi_script_add(V850FAKE_MOD_HMI, V850FAKE_QNX_USBUPDT, 0xe7, sum_ign, 2);
            hmi_script_add(V850FAKE_MOD_HMI, V850FAKE_QNX_USBUPDT, 0xe7, sum_move, 2);
        }
        memset(r, 0, sizeof(r));
        /* FUN_0009a068 also sends the type-0x0b record to MediaService; FUN_0009bdb2 an empty 0xae to USBUPDT. */
        r[0] = 0x0b;
        hmi_script_add(V850FAKE_MOD_HMI, V850FAKE_QNX_MEDIA_SERVICE,
                       V850FAKE_IN_HMI_CALIBRATION_STATUS, r, 4);
        hmi_script_add(V850FAKE_MOD_HMI, V850FAKE_QNX_USBUPDT, 0xae, NULL, 0);
        for (i = 0; i < 5; i++) {
            memset(r, 0, sizeof(r));
            r[0] = ec[i].type;
            hmi_script_add(V850FAKE_MOD_HMI, V850FAKE_QNX_HMI_A,
                           V850FAKE_IN_HMI_CALIBRATION_STATUS, r, ec[i].len);
        }
    
}

/*
 * PowerManager level notifications (a1 [level], handled in v850fake_mod_pm.c). The real V850
 * (FUN_00049eac/49f02) sets power state level+1 and then: level 2 -> broadcasts 0x2511 data 2
 * (AQA module 0x35 sends its 0x7e/0x77/0x7c frames, FUN_00079f64); level 3 -> broadcasts 0x2510,
 * which activates HMI module 9 so it pushes the whole vehicle-state burst (FUN_0009bb88).
 */
void v850fake_hmi_pm_level(unsigned level)
{
    static bool l2_done, l3_done;

    if (level == 2) {
        /* The AQA frames are NOT sent here: queued at PM L2 the welcome animation never starts
         * (HMI_AL gets no AnimPlayReq); they go out after HMI_AL's 0xfe init blob (see below). */
        (void)l2_done;
    } else if (level == 3 && !l3_done) {
        l3_done = true;
        hmi_queue_l3_burst();
    }
}

static bool hmi_on_msg(struct V850FakeState *s, const V850FakeModule *self,
                       const V850Msg *m)
{
    switch (m->id) {
    case 0xe0:
        /*
         * SS_TSI FUN_00103034(0x51, item, value): data[0]=item, data[1]=value
         * (the following bytes are stale stack). item 2 is TSI's own state
         * (value 2 sent by FUN_001039f4 when it enters its active state and
         * sets a flag; value 3 sent from state 1 when the next P17 reply
         * arrives while that flag is set, then clears it -- so every cycle
         * alternates 2,3). Items 3/4/5 are two-level flags derived from
         * P17 type-5 readings (<0x1e0, !=0, <0x121 -> 3 else 2).
         */
        if (m->data_len >= 2 && m->data[0] == 2) {
            v850fake_log(self, m, "TSI status: %s, no reply expected",
                         m->data[1] == 2 ? "wake/active sequence started" :
                         m->data[1] == 3 ? "first P17 reply accepted" :
                         "state ?");
        } else {
            v850fake_log(self, m, "TSI item %u = %u, no reply expected",
                         m->data[0], m->data[1]);
        }
        return true;
    case 0xfe: {

        v850fake_log(self, m, "HMI init blob, %u byte(s): %02x %02x %02x %02x"
                     " %02x %02x..., no reply expected", m->data_len,
                     m->data[0], m->data[1], m->data[2], m->data[3],
                     m->data[4], m->data[5]);
        if (m->data[2] == 0x01 && hmi_powered) {          /* TogglePower while on */
            hmi_powered = false;
            qemu_log("v850fake: TogglePower: audio mode off (radio off view)\n");
            hmi_queue_mode(0, 0);
        }
        {
            static bool aqa_queued;

            if (!aqa_queued) {
                aqa_queued = true;
                hmi_queue_l2_aqa();
            }
        }
        /*
         * The real V850 pushes display/vehicle state to HMI_AL on its own (HMI_AL's
         * inbound table is in v850fake_vocab.h). Push a first, decoded set once,
         * right after HMI_AL announces itself: battery connected, a tuner station,
         * day mode. (Not the security message: any state of it draws a lock page.)
         */
        return true;
    }
    case 0xa3:
        v850fake_log(self, m, "MediaService state %u (raw; enum not decoded),"
                     " no reply expected", m->data[0]);
        return true;
    default:
        return false;
    }
}

const V850FakeModule v850fake_mod_hmi = {
    .name = "HMI-status",
    .dst_key = 0x51,
    .module_id = 0x09,
    .on_msg = hmi_on_msg,
    .on_idle = hmi_on_idle,
};
