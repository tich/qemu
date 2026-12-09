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
#include "v850fake_priv.h"
#include "v850fake_vocab.h"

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
        static bool pushed;

        v850fake_log(self, m, "HMI init blob, %u byte(s): %02x %02x %02x %02x"
                     " %02x %02x..., no reply expected", m->data_len,
                     m->data[0], m->data[1], m->data[2], m->data[3],
                     m->data[4], m->data[5]);
        /*
         * The real V850 pushes display/vehicle state to HMI_AL on its own (HMI_AL's
         * inbound table is in v850fake_vocab.h). Push a first, decoded set once,
         * right after HMI_AL announces itself: security unlocked (otherwise the HMI
         * shows a "Locked" screen), battery connected, a tuner station, day mode.
         */
        if (!pushed) {
            static const struct V850FakeInSecurityStatus sec = {
                .state = V850FAKE_SECURITY_UNLOCKED,
            };
            static const struct V850FakeInCalibrationStatus cal = {
                .type = V850FAKE_CAL_TYPE_BATTERY,
                .battery_disconnected = 0,
            };
            static const struct V850FakeInTunerStatus tuner = {
                .mode = 0, .freq_bcd_hi = 0x10, .freq_bcd_lo = 0x11, /* FM 101.1 */
                .station_name = "CCR FM  ",
            };
            static const struct V850FakeInNavDimming day = { .night = 0 };

            pushed = true;
            v850fake_log(self, m, "pushing SECURITY_STATUS (unlocked), "
                         "CALIBRATION_STATUS (battery connected), TUNER_FREQ "
                         "(FM 101.1), NAV_DIMMING (day)");
            v850fake_send(s, self, V850FAKE_MOD_SECURITY, V850FAKE_QNX_HMI_A,
                          V850FAKE_IN_SECURITY_STATUS,
                          (const uint8_t *)&sec, sizeof(sec));
            v850fake_send(s, self, V850FAKE_MOD_HMI, V850FAKE_QNX_HMI_A,
                          V850FAKE_IN_HMI_CALIBRATION_STATUS,
                          (const uint8_t *)&cal, sizeof(cal));
            v850fake_send(s, self, V850FAKE_MOD_TUNER, V850FAKE_QNX_HMI_A,
                          V850FAKE_IN_TUNER_TUNER_FREQ,
                          (const uint8_t *)&tuner, sizeof(tuner));
            v850fake_send(s, self, V850FAKE_MOD_HMI, V850FAKE_QNX_HMI_A,
                          V850FAKE_IN_HMI_NAV_DIMMING,
                          (const uint8_t *)&day, sizeof(day));
        }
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
};
