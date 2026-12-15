/*
 * ccr-audio host side: each guest stream is one QEMU audio voice
 * (audio_be_open_out) fed from a per-stream ring buffer. The guest fills the
 * ring through CCR_AUDIO_OP_WRITE (ccr_audio_dev.c, synchronous MMIO); the
 * voice's callback, run by QEMU's audio timer in real time, drains it into
 * audio_be_write. Both run under the BQL, so no locking. QEMU's mixing engine
 * converts each stream's rate/format to the backend's and mixes streams.
 *
 * Per-stream counters (bytes in/out, underruns, peak, zero crossings of
 * channel 0) are logged on CLOSE: a backend-independent check that real
 * samples reached audio_be_write (see README.md).
 *
 * A voice is ACTIVE only while its stream has queued data (LOG (120)). QEMU's
 * mixing engine advances a hardware voice only as far as its least-filled
 * active software voice (audio_pcm_hw_find_min_out), so an open stream with
 * an empty queue -- just opened, between writes, drained, or left behind by
 * a guest process that died without CLOSE -- would hold back every other
 * stream. Like a real mixer input, an empty stream now contributes nothing:
 * the callback switches its voice off when the queue runs dry, WRITE
 * switches it back on.
 *
 * Orphans: the device cannot see guest processes die, so a stream whose
 * queue is empty and that has had no guest command for
 * CCR_AUDIO_IDLE_RECLAIM_MS (guest virtual time) is closed by the device
 * itself ("reclaimed"). Commands for a stream are only accepted from the
 * client (guest pid) that opened it, so a reclaimed id handed to a new
 * client cannot be driven by its previous owner; a live owner that was
 * merely idle that long gets EXEC_FAIL and opens a new stream (the
 * libasound shim does this transparently).
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qapi/error.h"
#include "qemu/bswap.h"
#include "qemu/timer.h"
#include "ccr_audio_host.h"

typedef struct CcrAudioStream {
    bool used;
    uint32_t client;
    AudioBackend *be;
    SWVoiceOut *voice;
    uint32_t rate, channels, fmt, frame;   /* frame = bytes per frame */
    uint8_t *ring;
    uint32_t cap, rd, len;                 /* ring capacity / read pos / queued */
    bool started;                          /* first data seen (for underruns) */
    bool starved;                          /* ran dry after data (underrun if more comes) */
    bool active;                           /* voice switched on (has data) */
    int64_t last_cmd_ms;                   /* last guest command, virtual ms */
    /* diagnostics */
    uint64_t bytes_in, bytes_out, underruns, callbacks;
    uint32_t peak;
    uint64_t zc;                           /* channel-0 sign changes (S16 only) */
    int last_sign;
} CcrAudioStream;

static CcrAudioStream streams[CCR_AUDIO_MAX_STREAMS];
static QEMUTimer *reap_timer;

/* empty queue + no guest command for this long (guest time) = orphaned */
#define CCR_AUDIO_IDLE_RECLAIM_MS 30000
#define CCR_AUDIO_REAP_PERIOD_MS  1000

static void voice_active(CcrAudioStream *st, bool on)
{
    if (st->voice && st->active != on) {
        audio_be_set_active_out(st->be, st->voice, on);
        st->active = on;
    }
}

static uint32_t fmt_bytes(uint32_t fmt, AudioFormat *af)
{
    switch (fmt) {
    case CCR_AUDIO_FMT_S16LE:
        *af = AUDIO_FORMAT_S16;
        return 2;
    case CCR_AUDIO_FMT_U8:
        *af = AUDIO_FORMAT_U8;
        return 1;
    case CCR_AUDIO_FMT_S32LE:
        *af = AUDIO_FORMAT_S32;
        return 4;
    default:
        return 0;
    }
}

static void note_samples(CcrAudioStream *st, const uint8_t *p, size_t n)
{
    if (st->fmt != CCR_AUDIO_FMT_S16LE) {
        return;
    }
    for (size_t i = 0; i + st->frame <= n; i += st->frame) {
        int16_t v = (int16_t)lduw_le_p(p + i);
        uint32_t a = v < 0 ? -(int32_t)v : v;
        int sign = v > 0 ? 1 : (v < 0 ? -1 : 0);

        if (a > st->peak) {
            st->peak = a;
        }
        if (sign && st->last_sign && sign != st->last_sign) {
            st->zc++;
        }
        if (sign) {
            st->last_sign = sign;
        }
    }
}

static void ccr_audio_out_cb(void *opaque, int avail)
{
    CcrAudioStream *st = opaque;
    size_t want;

    st->callbacks++;
    if (!st->len) {
        if (st->started && avail > 0) {
            st->starved = true;
        }
        /* nothing queued: stop holding back the other streams (see top) */
        voice_active(st, false);
        return;
    }
    want = MIN((uint32_t)avail, st->len);
    want -= want % st->frame;
    while (want) {
        uint32_t chunk = MIN(want, st->cap - st->rd);
        size_t done;

        done = audio_be_write(st->be, st->voice, st->ring + st->rd, chunk);
        if (!done) {
            break;
        }
        note_samples(st, st->ring + st->rd, done);
        st->rd = (st->rd + done) % st->cap;
        st->len -= done;
        st->bytes_out += done;
        want -= done;
        if (done < chunk) {
            break;
        }
    }
}

static CcrAudioStream *get_stream(uint32_t id)
{
    if (id < 1 || id > CCR_AUDIO_MAX_STREAMS || !streams[id - 1].used) {
        return NULL;
    }
    return &streams[id - 1];
}

static void stream_close(CcrAudioStream *st, uint32_t id, const char *how)
{
    double secs = st->rate && st->frame ?
        (double)st->bytes_out / st->frame / st->rate : 0;

    qemu_log("ccr-audio: stream %u (client %u) %s: guest wrote %" PRIu64
             " B, backend took %" PRIu64 " B (%.2f s), dropped %u B, "
             "underruns %" PRIu64 ", callbacks %" PRIu64 ", peak %u, ch0 ~%.1f Hz\n",
             id, st->client, how, st->bytes_in, st->bytes_out, secs, st->len,
             st->underruns, st->callbacks, st->peak,
             secs > 0 ? st->zc / 2.0 / secs : 0.0);
    if (st->voice) {
        voice_active(st, false);
        audio_be_close_out(st->be, st->voice);
    }
    g_free(st->ring);
    memset(st, 0, sizeof(*st));
}

/* Close streams whose guest owner has evidently gone away (see top). */
static void reap_tick(void *opaque)
{
    int64_t now = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);
    bool any = false;

    for (uint32_t id = 1; id <= CCR_AUDIO_MAX_STREAMS; id++) {
        CcrAudioStream *st = &streams[id - 1];

        if (!st->used) {
            continue;
        }
        if (!st->len && now - st->last_cmd_ms >= CCR_AUDIO_IDLE_RECLAIM_MS) {
            qemu_log("ccr-audio: stream %u (client %u): queue empty and no guest "
                     "command for %" PRId64 " ms, reclaiming it (owner gone "
                     "without CLOSE?)\n", id, st->client, now - st->last_cmd_ms);
            stream_close(st, id, "reclaimed");
            continue;
        }
        any = true;
    }
    if (any) {
        timer_mod(reap_timer, now + CCR_AUDIO_REAP_PERIOD_MS);
    }
}

static uint32_t op_open(AudioBackend **be, const CcrAudioCmd *cmd, uint32_t *ret)
{
    uint32_t rate = cmd->args[0], ch = cmd->args[1];
    struct audsettings as = { 0 };
    CcrAudioStream *st = NULL;
    Error *err = NULL;
    uint32_t id, bps;
    char name[32];

    bps = fmt_bytes(cmd->args[2], &as.fmt);
    if (!bps || ch < 1 || ch > 8 || rate < 4000 || rate > 192000) {
        qemu_log_mask(LOG_GUEST_ERROR, "ccr-audio: bad OPEN rate %u ch %u fmt %u\n",
                      rate, ch, cmd->args[2]);
        return CCR_AUDIO_ST_EXEC_FAIL;
    }
    if (!*be && !audio_be_check(be, &err)) {
        error_report_err(err);
        return CCR_AUDIO_ST_EXEC_FAIL;
    }
    for (id = 1; id <= CCR_AUDIO_MAX_STREAMS; id++) {
        if (!streams[id - 1].used) {
            st = &streams[id - 1];
            break;
        }
    }
    if (!st) {
        qemu_log("ccr-audio: OPEN: all %d streams in use\n", CCR_AUDIO_MAX_STREAMS);
        return CCR_AUDIO_ST_EXEC_FAIL;
    }
    st->used = true;
    st->client = cmd->client;
    st->last_cmd_ms = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);
    st->be = *be;
    st->rate = rate;
    st->channels = ch;
    st->fmt = cmd->args[2];
    st->frame = bps * ch;
    st->cap = (uint32_t)((uint64_t)rate * CCR_AUDIO_QUEUE_MS / 1000) * st->frame;
    st->ring = g_malloc(st->cap);
    as.freq = rate;
    as.nchannels = ch;
    as.big_endian = false;
    snprintf(name, sizeof(name), "ccr-audio.%u", id);
    st->voice = audio_be_open_out(*be, NULL, name, st, ccr_audio_out_cb, &as);
    if (!st->voice) {
        qemu_log("ccr-audio: audio_be_open_out(%u Hz, %u ch, fmt %u) failed\n",
                 rate, ch, st->fmt);
        g_free(st->ring);
        memset(st, 0, sizeof(*st));
        return CCR_AUDIO_ST_EXEC_FAIL;
    }
    audio_be_set_volume_out_lr(*be, st->voice, false, 255, 255);
    /* the voice stays off until the first WRITE brings data (see top) */
    if (!reap_timer) {
        reap_timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, reap_tick, NULL);
    }
    if (!timer_pending(reap_timer)) {
        timer_mod(reap_timer, st->last_cmd_ms + CCR_AUDIO_REAP_PERIOD_MS);
    }
    qemu_log("ccr-audio: stream %u (client %u) open: %u Hz, %u ch, fmt %u, "
             "queue %u B\n", id, st->client, rate, ch, st->fmt, st->cap);
    *ret = id;
    return CCR_AUDIO_ST_OK;
}

static uint32_t op_write(CcrAudioStream *st, const uint8_t *data, uint32_t len,
                         uint32_t *ret)
{
    uint32_t n = MIN(len, st->cap - st->len), wr, first;

    n -= n % st->frame;
    wr = (st->rd + st->len) % st->cap;
    first = MIN(n, st->cap - wr);
    memcpy(st->ring + wr, data, first);
    memcpy(st->ring, data + first, n - first);
    st->len += n;
    st->bytes_in += n;
    if (n) {
        if (st->starved) {      /* a gap in mid-stream, not just the end */
            st->underruns++;
            st->starved = false;
        }
        st->started = true;
        voice_active(st, true);
    }
    *ret = n;
    return CCR_AUDIO_ST_OK;
}

uint32_t ccr_audio_host_exec(AudioBackend **be, const CcrAudioCmd *cmd,
                             const uint8_t *data, uint32_t *ret)
{
    CcrAudioStream *st;

    *ret = 0;
    switch (cmd->op) {
    case CCR_AUDIO_OP_NOP:
        return CCR_AUDIO_ST_OK;
    case CCR_AUDIO_OP_OPEN:
        return op_open(be, cmd, ret);
    default:
        break;
    }
    st = get_stream(cmd->stream);
    if (!st) {
        qemu_log_mask(LOG_GUEST_ERROR, "ccr-audio: op %u on bad stream %u\n",
                      cmd->op, cmd->stream);
        return CCR_AUDIO_ST_EXEC_FAIL;
    }
    if (cmd->client != st->client) {
        /* e.g. an id reclaimed and reopened by someone else (see top) */
        qemu_log("ccr-audio: op %u on stream %u from client %u refused: "
                 "the stream belongs to client %u\n",
                 cmd->op, cmd->stream, cmd->client, st->client);
        return CCR_AUDIO_ST_EXEC_FAIL;
    }
    st->last_cmd_ms = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);
    switch (cmd->op) {
    case CCR_AUDIO_OP_WRITE:
        return op_write(st, data, cmd->data_len, ret);
    case CCR_AUDIO_OP_DRAIN:
        *ret = st->len;
        if (!st->len) {
            st->started = false;   /* idle after a drain is not an underrun */
            st->starved = false;
        }
        return CCR_AUDIO_ST_OK;
    case CCR_AUDIO_OP_FLUSH:
        st->rd = st->len = 0;
        st->started = st->starved = false;
        voice_active(st, false);
        return CCR_AUDIO_ST_OK;
    case CCR_AUDIO_OP_CLOSE:
        stream_close(st, cmd->stream, "closed");
        return CCR_AUDIO_ST_OK;
    default:
        return CCR_AUDIO_ST_BAD_CMD;
    }
}
