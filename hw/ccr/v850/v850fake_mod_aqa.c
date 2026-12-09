/*
 * v850fake module: audio-path arbitration seen by AQA (the audio-cue / welcome animation
 * manager, QNX queue AQA_MID = ladr 0x40). Peer key 0x12 (V850 module 0x08).
 *
 * Protocol recovered from AQA's FUN_001044b8 (cue state machine) and its V850-reply handler
 * FUN_00106220 (replies with src 0x12): AQA asks for the audio path with op 0x42 (state 1 -> 2
 * "waiting CONNECT_ACK") and the V850 answers op 0x20 (CONNECT_ACK); later requests 0x22, 0x44,
 * 0x2a get answered with 0x23/0x28 style acks (AQA log strings: CONNECT_ACK, UNMUTE_ACK,
 * PLAY_ACK, STOP_ACK, DISCONNECT_ACK, MUTE_ACK). Without the acks AQA times out after 0.5 s.
 *
 * The AQA configuration frame (src 0x41, op 0x7e) and the cue request (op 0x77) are pushed from
 * v850fake_mod_hmi.c's init script.
 */
#include "qemu/osdep.h"
#include "v850fake_priv.h"
#include "v850fake_vocab.h"

static bool aqa_on_msg(struct V850FakeState *s, const V850FakeModule *self, const V850Msg *m)
{
    static const uint8_t zero[4];

    switch (m->id) {
    case 0x42:
        v850fake_log(self, m, "AQA audio-path CONNECT request, replying 0x20 (CONNECT_ACK)");
        v850fake_send(s, self, 0x12, V850FAKE_QNX_AQA, 0x20, zero, 2);
        return true;
    default:
        v850fake_log(self, m, "AQA request op 0x%02x, len=%u -- not modeled", m->id, m->data_len);
        return true;
    }
}

const V850FakeModule v850fake_mod_aqa = {
    .name = "AQA-audio",
    .dst_key = 0x12,
    .module_id = 0x08,
    .on_msg = aqa_on_msg,
};

/*
 * Peer key 0x11 (V850 module 0x07, the audio output/codec side): AQA sends op 0x02 (play,
 * data[0] = 0x32) after the connect ack and waits for src 0x11 op 0x03 (PLAY_ACK, FUN_00105d04
 * state 3 -> 4, which makes AQA hand the wav to the AQ player). Stop requests are answered with
 * src 0x11 op 0x01 (STOP_ACK, state 8).
 */
static bool aqa_play_on_msg(struct V850FakeState *s, const V850FakeModule *self, const V850Msg *m)
{
    static const uint8_t zero[4];

    switch (m->id) {
    case 0x02:
        v850fake_log(self, m, "AQA play request (0x%02x), replying 0x03 (PLAY_ACK)",
                     m->data_len ? m->data[0] : 0);
        v850fake_send(s, self, 0x11, V850FAKE_QNX_AQA, 0x03, zero, 2);
        return true;
    default:
        v850fake_log(self, m, "AQA audio op 0x%02x, len=%u -- not modeled", m->id, m->data_len);
        return true;
    }
}

const V850FakeModule v850fake_mod_aqa_play = {
    .name = "AQA-play",
    .dst_key = 0x11,
    .module_id = 0x07,
    .on_msg = aqa_play_on_msg,
};
