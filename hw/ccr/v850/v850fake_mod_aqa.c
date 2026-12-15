/*
 * v850fake modules: the V850's audio-source protocol as used by the QNX side for
 * QNX-played audio on McBSP2 (pcmC1D1p): the audio cues of AQA (the audio-cue /
 * welcome-animation manager, QNX queue AQA_MID = ladr 0x40) and anything else that
 * sends the same frames (the App Manager SDK's appmgr_audio.c sends them as ladr 0x40
 * for sub-app sound, LOG (118)).
 *
 * Two V850 modules are involved (routing table in v850fake.c, both TYPED):
 *   key 0x12 = module 0x08, the mode manager (source arbitration);
 *   key 0x11 = module 0x07, the audio manager (per-source routing/mute towards the DSP).
 *
 * The protocol, from AQA (APP_AudioCueMgr: cue state machine FUN_001044b8, frame
 * builder FUN_001034b0, reply handlers FUN_00106220 (src 0x12) / FUN_00105d04
 * (src 0x11)) and the V850 firmware itself (whose own internal sources use the very
 * same internal messages 0x822..0x828 / 0x700..0x704, e.g. FUN_00089e28,
 * FUN_0003cbae; LOG (118)):
 *
 *   QNX -> 0x12 0x42 CONNECT     data [mode 0x45, 1, type, 0]  -> 0x12 0x20 CONNECT_ACK
 *   QNX -> 0x12 0x22 UNMUTE      data [0x45, 1, type, 0]       (no ack AQA waits for)
 *   QNX -> 0x11 0x02 PLAY        data [0x32 = AQA source play] -> 0x11 0x03 PLAY_ACK
 *        ... PCM on pcmC1D1p ...
 *   QNX -> 0x11 0x00 STOP        data [0x31 = AQA source stop] -> 0x11 0x01 STOP_ACK
 *   QNX -> 0x12 0x44 DISCONNECT  data [0x45, 1, type, 0]       -> 0x12 0x28 DISCONNECT_ACK
 *   QNX -> 0x12 0x2a MUTE        data [0x45, 1, type, 0]       (no ack waited for)
 *
 * AQA waits 0.5 s for each ack ("ERROR DID NOT GET CONNECT_ACK/PLAY_ACK/STOP_ACK/
 * DISCONNECT_ACK"); without STOP_ACK and DISCONNECT_ACK it never gets back to idle
 * after a cue. Replies go back to whoever asked (the request's src ladr).
 *
 * What the real V850 does with these (decompiled, LOG (118)): CONNECT/DISCONNECT are
 * arbitrated by the mode manager; PLAY 0x32 / STOP 0x31 clear/set the AQA source's
 * stop flag (source table @0x10209c: mode 0x16, channel 0x99, play 0x32, stop 0x31)
 * in the audio manager, which only unmutes a routed channel whose flag says
 * "playing" and sends its routing as commands to the audio DSP. This fake only keeps
 * and logs that state; it does not gate the emulator's audio (ccr-audio plays every
 * stream).
 *
 * The AQA configuration frame (src 0x41, op 0x7e) and the cue request (op 0x77) are
 * pushed from v850fake_mod_hmi.c's init script.
 */
#include "qemu/osdep.h"
#include "v850fake_priv.h"
#include "v850fake_vocab.h"

/* The audio path's state as the V850 would see it (one path: the AQA mode). */
static struct {
    bool connected, unmuted, playing;
    uint8_t owner;          /* ladr of the last CONNECT */
} cue_path;

static void cue_path_log(const V850FakeModule *self, const V850Msg *m, const char *what)
{
    v850fake_log(self, m, "%s [%02x %02x %02x %02x] -- cue path now: %s, %s, %s (owner 0x%02x)",
                 what, m->data[0], m->data[1], m->data[2], m->data[3],
                 cue_path.connected ? "connected" : "disconnected",
                 cue_path.unmuted ? "unmuted" : "muted",
                 cue_path.playing ? "playing" : "stopped", cue_path.owner);
}

static bool aqa_on_msg(struct V850FakeState *s, const V850FakeModule *self, const V850Msg *m)
{
    static const uint8_t zero[4];

    switch (m->id) {
    case 0x42:
        cue_path.connected = true;
        cue_path.owner = m->src;
        cue_path_log(self, m, "audio-path CONNECT, replying 0x20 (CONNECT_ACK)");
        v850fake_reply(s, self, m, 0x20, zero, 2);
        return true;
    case 0x22:
        cue_path.unmuted = true;
        cue_path_log(self, m, "audio-path UNMUTE (no reply)");
        return true;
    case 0x44:
        cue_path.connected = false;
        cue_path_log(self, m, "audio-path DISCONNECT, replying 0x28 (DISCONNECT_ACK)");
        v850fake_reply(s, self, m, 0x28, zero, 2);
        return true;
    case 0x2a:
        cue_path.unmuted = false;
        cue_path_log(self, m, "audio-path MUTE (no reply)");
        return true;
    default:
        v850fake_log(self, m, "audio-path request op 0x%02x, len=%u -- not modeled", m->id, m->data_len);
        return true;
    }
}

const V850FakeModule v850fake_mod_aqa = {
    .name = "AQA-audio",
    .dst_key = 0x12,
    .module_id = 0x08,
    .on_msg = aqa_on_msg,
};

static bool aqa_play_on_msg(struct V850FakeState *s, const V850FakeModule *self, const V850Msg *m)
{
    static const uint8_t zero[4];

    switch (m->id) {
    case 0x02:
        if (m->data[0] == 0x32) {
            cue_path.playing = true;
        }
        cue_path_log(self, m, "source PLAY, replying 0x03 (PLAY_ACK)");
        v850fake_reply(s, self, m, 0x03, zero, 2);
        return true;
    case 0x00:
        if (m->data[0] == 0x31) {
            cue_path.playing = false;
        }
        cue_path_log(self, m, "source STOP, replying 0x01 (STOP_ACK)");
        v850fake_reply(s, self, m, 0x01, zero, 2);
        return true;
    default:
        v850fake_log(self, m, "audio op 0x%02x, len=%u -- not modeled", m->id, m->data_len);
        return true;
    }
}

const V850FakeModule v850fake_mod_aqa_play = {
    .name = "AQA-play",
    .dst_key = 0x11,
    .module_id = 0x07,
    .on_msg = aqa_play_on_msg,
};
