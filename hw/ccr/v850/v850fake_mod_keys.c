/*
 * v850fake module: hard keys, rotary encoders and steering-wheel keys (V850 -> HMI_AL).
 *
 * Turns control-panel events (v850fake_input.c) into the real frames
 *    51 52 8a 04 [1] [dev] [code] [state]     key (HMI_AL idx 5, handler 0x196bc8)
 *    51 52 8b 02 [encoder] [offset]           rotary (HMI_AL idx 11, handler 0x196d78)
 * and mimics the V850's own key state machine (press -> DOWN, hold threshold -> HOLD, release
 * -> UP / UP_AFTER_HOLD).  All layouts and their evidence (function addresses in the V850
 * firmware and in HMI_AL) are in the block at the end of v850fake_vocab.h.
 *
 * Frames are queued in a small FIFO here and paced one per 15 ms of virtual time into
 * v850fake_send(), whose own TX queue is only 16 entries deep.
 *
 * TIMING: every time after the press (hold levels, repeats, the release, the stuck-key cut-off)
 * is measured from the key command on QEMU_CLOCK_VIRTUAL; see the "Timing" comment above the
 * key slots below for why that is load-dependent as seen from the guest.  Hold thresholds are in
 * V850 key-timer ticks (V850FAKE_KEY_TICK_MS = 10 ms, INFERRED).
 */
#include "qemu/osdep.h"
#include "v850fake.h"
#include "v850fake_keys.h"
#include "v850fake_vocab.h"
#include "qemu/log.h"
#include "qemu/timer.h"

/* Not in v850fake_modules[]: never receives messages, only the P[3] convention is used. */
static const V850FakeModule v850fake_mod_keys = {
    .name = "keys",
    .dst_key = 0,
    .module_id = 0x09,
    .p3_is_total = false,
};

#define K(n, c, d, cf, ds) { n, c, V850FAKE_KEYDEV_FACEPLATE, V850FAKE_KEYCONF_##cf, ds }
#define S(n, c, ds) { n, c, V850FAKE_KEYDEV_STEERING, V850FAKE_KEYCONF_FIRM, ds }

/*
 * Names.  conf: FIRM = the code -> GUI id is decoded, INFERRED = the faceplate button that emits
 * the code is deduced but not proven (the car's button cal block is not read), GUESS = placeholder.
 * Removed 2026-12-14 (audit): ECO (now LEAF), SWC0..SWC4 (were rear-panel codes under the wrong
 * dev id; SWC_VOL_UP / SWC_VOL_DOWN now mean the wheel's 0x39 / 0x3a).
 */
const V850KeyDef v850fake_key_defs[] = {
    /* radio faceplate */
    K("HOME", V850FAKE_KEY_HOME, 0, INFERRED, "home page"),
    K("BACK", V850FAKE_KEY_BACK, 0, INFERRED, "back"),
    K("SOURCE", V850FAKE_KEY_SOURCE, 0, INFERRED, "audio source"),
    K("CONFIG", V850FAKE_KEY_CONFIG, 0, INFERRED, "config / settings"),
    K("TUNE_PUSH", V850FAKE_KEY_TUNE_PUSH, 0, INFERRED, "TUNE/MENU knob push"),
    K("POWER", V850FAKE_KEY_POWER, 0, INFERRED, "VOL/PWR knob push (TogglePower)"),
    K("EJECT", V850FAKE_KEY_EJECT, 0, INFERRED, "CD eject"),
    K("SEEK_DOWN", V850FAKE_KEY_SEEK_DOWN, 0, INFERRED, "seek back"),
    K("SEEK_UP", V850FAKE_KEY_SEEK_UP, 0, INFERRED, "seek forward"),
    K("FAV", V850FAKE_KEY_FAV, 0, INFERRED, "favorites"),
    K("MUTE", V850FAKE_KEY_MUTE, 0, INFERRED, "mute"),
    K("AS", V850FAKE_KEY_AS, 0, INFERRED, "AS 1-2 (autostore)"),
    K("INFO", V850FAKE_KEY_INFO, 0, INFERRED, "info"),
    K("PLAY_PAUSE", V850FAKE_KEY_PLAY_PAUSE, 0, INFERRED, "play/pause"),
    K("TP", V850FAKE_KEY_TP, 0, INFERRED, "Time Program: clock / Time and Date"),
    K("TONE", V850FAKE_KEY_TONE, 0, INFERRED, "tone"),
    K("PHONE", V850FAKE_KEY_PHONE, 0, INFERRED, "phone"),
    /* not a button: POWER+TONE pressed together make the V850 emit this code (combo table
     * 0x10fccc).  Code and GUI function are decoded and verified (FIRM). */
    K("DIAG", V850FAKE_KEY_DIAG, 0, FIRM, "POWER+TONE combo result: Diagnostics Mode Main Menu"),
    K("LEAF", V850FAKE_KEY_LEAF, 0, GUESS, "Leaf button (energy screens)"),
    /* climate: no GUI key id, the keys send the inert code 0x0c (HMI_AL ignores it) */
    K("CLIMATE", V850FAKE_KEY_CLIMATE, 0, GUESS, "climate screen (inert)"),
    K("AUTO", V850FAKE_KEY_AUTO, 0, GUESS, "auto climate (inert)"),
    K("DEFROST_FRONT", V850FAKE_KEY_DEFROST_FRONT, 0, GUESS, "front defrost (inert)"),
    K("DEFROST_REAR", V850FAKE_KEY_DEFROST_REAR, 0, GUESS, "rear defrost (inert)"),
    K("TEMP_L_UP", V850FAKE_KEY_TEMP_L_UP, 0, GUESS, "driver temp up (inert)"),
    K("TEMP_L_DOWN", V850FAKE_KEY_TEMP_L_DOWN, 0, GUESS, "driver temp down (inert)"),
    K("TEMP_R_UP", V850FAKE_KEY_TEMP_R_UP, 0, GUESS, "passenger temp up (inert)"),
    K("TEMP_R_DOWN", V850FAKE_KEY_TEMP_R_DOWN, 0, GUESS, "passenger temp down (inert)"),
    K("FAN_UP", V850FAKE_KEY_FAN_UP, 0, GUESS, "fan up (inert)"),
    K("FAN_DOWN", V850FAKE_KEY_FAN_DOWN, 0, GUESS, "fan down (inert)"),
    K("SEAT_L", V850FAKE_KEY_SEAT_L, 0, GUESS, "driver seat heat (inert)"),
    K("SEAT_R", V850FAKE_KEY_SEAT_R, 0, GUESS, "passenger seat heat (inert)"),
    /* codes the GUI has a preset function for; no such buttons on the Volt faceplate (manual) */
    K("PRESET_1", V850FAKE_KEY_PRESET_1_GUESS, 0, GUESS, "preset 1 (GUI 29)"),
    K("PRESET_2", V850FAKE_KEY_PRESET_2_GUESS, 0, GUESS, "preset 2 (GUI 30)"),
    K("PRESET_3", V850FAKE_KEY_PRESET_3_GUESS, 0, GUESS, "preset 3 (GUI 31)"),
    K("PRESET_4", V850FAKE_KEY_PRESET_4_GUESS, 0, GUESS, "preset 4 (GUI 32)"),
    K("PRESET_5", V850FAKE_KEY_PRESET_5_GUESS, 0, GUESS, "preset 5 (GUI 33)"),
    K("PRESET_6", V850FAKE_KEY_PRESET_6_GUESS, 0, GUESS, "preset 6 (GUI 34)"),
    /* steering wheel (dev 2): codes from V850 FUN_0011792c + SYSTEM cal STEERING_WHEEL_CONTROL_MAP_*;
     * the cal's own names tell which key emits the code */
    S("SWC_PTT", V850FAKE_KEY_SWC_PTT, "push to talk / answer"),
    S("SWC_MUTE_END", V850FAKE_KEY_SWC_MUTE_END, "mute / end / reject call"),
    S("SWC_SRC", V850FAKE_KEY_SWC_SRC, "SRC press"),
    S("SWC_NEXT", V850FAKE_KEY_SWC_NEXT, "SRC wheel up: next favourite/track"),
    S("SWC_PREV", V850FAKE_KEY_SWC_PREV, "SRC wheel down: previous favourite/track"),
    S("SWC_VOL_UP", V850FAKE_KEY_SWC_VOL_UP, "volume +"),
    S("SWC_VOL_DOWN", V850FAKE_KEY_SWC_VOL_DOWN, "volume -"),
};
const unsigned v850fake_key_def_count = ARRAY_SIZE(v850fake_key_defs);

const V850KnobDef v850fake_knob_defs[] = {
    { "VOL", V850FAKE_ENC_1, V850FAKE_KEYCONF_GUESS, "volume knob (encoder 1 -> GUI rotary 3)" },
    { "TUNE", V850FAKE_ENC_3, V850FAKE_KEYCONF_GUESS, "tune/menu knob (encoder 3 -> GUI rotary 4)" },
};
const unsigned v850fake_knob_def_count = ARRAY_SIZE(v850fake_knob_defs);

/* HMI_AL code -> GUI key id, table at 0x1ed978 (FUN_00196884); index = code - 4. */
static const uint8_t hmi_key_to_gui[0x66] = {
    29, 30, 31, 32, 33, 34, 20, 23,  0,  0, 13, 12,
     9,  8,  7, 10,  6, 11,  0, 19, 15, 16, 14,  0,
     0, 21, 17, 18,  0,  0, 44, 43, 26,  0,  0, 62,
     0, 48,  0, 47,  0,  0,  0,  0,  0,  0,  0,  0,
     0,  0,  0,  0,  0, 46, 45,  0,  0, 25,  0,  0,
     0,  0,  0,  0, 49, 50,  0,  0,  0,  0,  0,  0,
     0,  2,  1, 28,  0, 35, 39, 37, 41,  0,  0,  0,
     0,  0,  0, 51, 22, 27,  0,  0, 24, 42, 38, 40,
    36,  0,  0, 54, 61, 60,
};

/*
 * The V850's hold behaviour, in key-timer TICKS (V850FAKE_KEY_TICK_MS, 10 ms INFERRED; the old
 * table treated them as ms).  `level[]` is in ascending order here; the ROM lists the words last
 * level first and a word fires when the key's tick count reaches it, see the vocab.h block.
 *  - dev 1, ROM table 0x10fcf4 (19 rows of {code, w1..w4}); the 19th row (code 200 = the internal
 *    POWER+BACK combo, 300) is not a key code and not listed.  0x42 / 0x43 / 0x26 are real
 *    faceplate keys without a GUI function.
 *  - dev 2, ROM table 0x11226c (steering wheel).  Repeats: FUN_0011780e / FUN_00117766 /
 *    FUN_001177c0: (ticks - first level) % period == 0 while in state 3.
 * HMI_AL drops state 3 and treats 4 like 1: the GUI never sees any of these frames, only a trace
 * of the link (HMI_AL's "Status = -1" lines, the fake's `keys:` log lines) does.
 */
static const V850KeyHold hold_defs[] = {
    { V850FAKE_KEYDEV_FACEPLATE, 0x0e, { 200, 400 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x0f, { 200, 400 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x3d, { 150 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x24, { 500 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x26, { 500 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x04, { 150 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x05, { 150 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x06, { 150 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x07, { 150 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x08, { 150 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x09, { 150 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x0a, { 700 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x5c, { 150 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x15, { 150 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x4e, { 150 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x1d, { 150 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x42, { 150 }, 0 },
    { V850FAKE_KEYDEV_FACEPLATE, 0x43, { 150 }, 0 },
    { V850FAKE_KEYDEV_STEERING, 0x29, { 150 }, 0 },
    { V850FAKE_KEYDEV_STEERING, 0x2b, { 150 }, 0 },
    { V850FAKE_KEYDEV_STEERING, 0x39, { 25 }, V850FAKE_SWC_VOL_REPEAT_TICKS },
    { V850FAKE_KEYDEV_STEERING, 0x3a, { 25 }, V850FAKE_SWC_VOL_REPEAT_TICKS },
    { V850FAKE_KEYDEV_STEERING, 0x22, { 75 }, 25 },
    { V850FAKE_KEYDEV_STEERING, 0x23, { 75 }, 25 },
};

unsigned v850fake_key_gui_id(uint8_t code)
{
    return (code >= 4 && code < 4 + sizeof(hmi_key_to_gui)) ? hmi_key_to_gui[code - 4] : 0;
}

unsigned v850fake_enc_gui_id(uint8_t encoder)
{
    static const uint8_t t[7] = { 0, 3, 5, 4, 0, 0, 4 };   /* table 0x1ed968 */
    return encoder < 7 ? t[encoder] : 0;
}

const V850KeyHold *v850fake_key_hold(uint8_t dev, uint8_t code)
{
    unsigned i;

    for (i = 0; i < ARRAY_SIZE(hold_defs); i++) {
        if (hold_defs[i].dev == dev && hold_defs[i].code == code) {
            return &hold_defs[i];
        }
    }
    return NULL;
}

unsigned v850fake_key_hold_ms(uint8_t dev, uint8_t code)
{
    const V850KeyHold *h = v850fake_key_hold(dev, code);

    return h ? h->level[0] * V850FAKE_KEY_TICK_MS : 0;
}

const V850KeyDef *v850fake_key_lookup(const char *s, V850KeyDef *scratch)
{
    unsigned i;
    char *end;
    unsigned long v;

    for (i = 0; i < v850fake_key_def_count; i++) {
        if (!g_ascii_strcasecmp(s, v850fake_key_defs[i].name)) {
            return &v850fake_key_defs[i];
        }
    }
    v = strtoul(s, &end, 0);
    if (*s && !*end && v >= 4 && v <= 0x69) {
        scratch->name = "RAW";
        scratch->code = v;
        scratch->dev = V850FAKE_KEYDEV_FACEPLATE;
        scratch->conf = V850FAKE_KEYCONF_FIRM;
        scratch->desc = "raw code";
        return scratch;
    }
    return NULL;
}

const V850KnobDef *v850fake_knob_lookup(const char *s, V850KnobDef *scratch)
{
    unsigned i;
    char *end;
    unsigned long v;

    for (i = 0; i < v850fake_knob_def_count; i++) {
        if (!g_ascii_strcasecmp(s, v850fake_knob_defs[i].name)) {
            return &v850fake_knob_defs[i];
        }
    }
    v = strtoul(s, &end, 0);
    if (*s && !*end && v < 7 && v850fake_enc_gui_id(v)) {
        scratch->name = "RAW";
        scratch->encoder = v;
        scratch->conf = V850FAKE_KEYCONF_FIRM;
        scratch->desc = "raw encoder id";
        return scratch;
    }
    return NULL;
}

/* ---- paced output FIFO ------------------------------------------------------------- */

#define OUTQ_LEN 64
#define OUT_PERIOD_MS 15
#define SLOTS 32

typedef struct OutFrame {
    uint8_t op, len;
    uint8_t d[4];
} OutFrame;

/*
 * Timing.  Everything runs on QEMU_CLOCK_VIRTUAL and is measured from the command that pressed the
 * key (hold levels, repeats, the release of `tap N` / of a down-up pair, the stuck-key cut-off).
 * HMI_AL's trace stamps and the GUI's hold timers run on the GUEST clock instead, and an idle
 * guest's clock runs far slower than virtual time (measured 2026-12-14: 1/18 to 1/45), so a hold
 * of N virtual ms reaches the HMI as N / (that factor): `tap 3000` can look like a 150 ms press.
 * Hold tests are therefore load-dependent; keep the guest busy (a spin loop in the ser1 shell
 * makes the two clocks agree within 1%) and judge the hold by the guest's own trace stamps.
 */
typedef struct KeySlot {
    bool used, held, releasing;
    uint8_t dev, code;
    unsigned next_ticks;          /* next hold frame, ticks after the press (0 = none) */
    unsigned stuck_ticks;         /* cut-off, ticks after the press */
    int64_t t_cmd;                /* virtual ms of the down command */
    int64_t up_after;             /* release due this many ms after t_cmd (valid when releasing) */
    QEMUTimer *poll_timer;        /* next due event of this key */
} KeySlot;

static struct V850FakeState *keys_s;
static OutFrame outq[OUTQ_LEN];
static unsigned outq_head, outq_count;
static QEMUTimer *out_timer;
static KeySlot slots[SLOTS];

static inline int64_t now_ms(void)          /* virtual ms */
{
    return qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);
}

static void out_arm(void)
{
    if (!timer_pending(out_timer)) {
        timer_mod(out_timer, now_ms() + OUT_PERIOD_MS);
    }
}

static bool out_push(uint8_t op, const void *d, uint8_t len)
{
    OutFrame *f;

    if (outq_count == OUTQ_LEN) {
        qemu_log_mask(LOG_UNIMP, "v850fake: keys: output FIFO full, dropped frame\n");
        return false;
    }
    f = &outq[(outq_head + outq_count++) % OUTQ_LEN];
    f->op = op;
    f->len = len;
    memcpy(f->d, d, len);
    out_arm();
    return true;
}

static void out_tick(void *opaque)
{
    if (outq_count) {
        OutFrame *f = &outq[outq_head];

        v850fake_send(keys_s, &v850fake_mod_keys, V850FAKE_MOD_HMI, V850FAKE_QNX_HMI_A,
                      f->op, f->d, f->len);
        outq_head = (outq_head + 1) % OUTQ_LEN;
        outq_count--;
    }
    if (outq_count) {
        out_arm();
    }
}

static bool push_key(uint8_t dev, uint8_t code, uint8_t state)
{
    struct V850FakeInKeyStatus k = { .report = 1, .dev = dev, .code = code, .state = state };

    qemu_log_mask(LOG_UNIMP, "v850fake: keys: dev %u code 0x%02x (GUI %u) state %u\n",
                  dev, code, v850fake_key_gui_id(code), state);
    if (code == V850FAKE_KEY_POWER && state == V850FAKE_KEYSTATE_DOWN) {
        v850fake_hmi_power_key();   /* HMI_AL sends no TogglePower while the radio is off */
    }
    return out_push(V850FAKE_IN_HMI_KEY_STATUS, &k, sizeof(k));
}

static KeySlot *slot_find(uint8_t dev, uint8_t code)
{
    unsigned i;

    for (i = 0; i < SLOTS; i++) {
        if (slots[i].used && slots[i].dev == dev && slots[i].code == code) {
            return &slots[i];
        }
    }
    return NULL;
}

static void slot_free(KeySlot *sl)
{
    timer_del(sl->poll_timer);
    sl->used = false;
}

/* Next hold frame after the one `last` ticks after the press (0 = none); see hold_defs[]. */
static unsigned next_hold_ticks(const V850KeyHold *h, unsigned last)
{
    unsigned i;

    for (i = 0; i < ARRAY_SIZE(h->level); i++) {
        if (h->level[i] && h->level[i] > last) {
            return h->level[i];
        }
    }
    return (h->repeat_ticks && last >= h->level[0]) ? last + h->repeat_ticks : 0;
}

/* Send the state-3 frame due at sl->next_ticks and advance to the following one. */
static void hold_send(KeySlot *sl)
{
    const V850KeyHold *h = v850fake_key_hold(sl->dev, sl->code);
    unsigned t = sl->next_ticks;

    sl->held = true;
    sl->next_ticks = h ? next_hold_ticks(h, t) : 0;
    push_key(sl->dev, sl->code, V850FAKE_KEYSTATE_HOLD);
}

/* The V850 cuts a key off after STUCK ticks: faceplate FUN_000a690e (state 3: frame state 4, state 2:
 * cleared without a frame), steering wheel FUN_00117702 / FUN_001176aa (frame state 4 or 1). */
static void stuck_fire(KeySlot *sl)
{
    qemu_log_mask(LOG_UNIMP, "v850fake: keys: dev %u code 0x%02x down too long, cut off like the V850\n",
                  sl->dev, sl->code);
    if (sl->held) {
        push_key(sl->dev, sl->code, V850FAKE_KEYSTATE_UP_AFTER_HOLD);
    } else if (sl->dev != V850FAKE_KEYDEV_FACEPLATE) {
        push_key(sl->dev, sl->code, V850FAKE_KEYSTATE_UP);
    }
    slot_free(sl);
}

/* Fire everything of a slot that is due, in order; arm the poll timer for the rest. */
static void slot_poll(KeySlot *sl)
{
    unsigned guard = 0;

    while (sl->used && guard++ < 128) {
        int64_t hd = sl->next_ticks ? sl->t_cmd + (int64_t)sl->next_ticks * V850FAKE_KEY_TICK_MS : INT64_MAX;
        int64_t ud = sl->releasing ? sl->t_cmd + sl->up_after : INT64_MAX;
        int64_t sd = sl->t_cmd + (int64_t)(sl->stuck_ticks + 1) * V850FAKE_KEY_TICK_MS;
        int64_t due = MIN(hd, MIN(ud, sd));

        if (due > now_ms()) {
            timer_mod(sl->poll_timer, due);
            return;
        }
        if (due == hd) {                    /* hold frames due at or before the release go first */
            hold_send(sl);
        } else if (due == ud) {
            push_key(sl->dev, sl->code, sl->held ? V850FAKE_KEYSTATE_UP_AFTER_HOLD : V850FAKE_KEYSTATE_UP);
            slot_free(sl);
        } else {
            stuck_fire(sl);
        }
    }
}

static void poll_fire(void *opaque)
{
    slot_poll(opaque);
}

void v850fake_keys_init(struct V850FakeState *s)
{
    unsigned i;

    keys_s = s;
    out_timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, out_tick, NULL);
    for (i = 0; i < SLOTS; i++) {
        slots[i].poll_timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, poll_fire, &slots[i]);
    }
}

const char *v850fake_key_event(const V850KeyDef *k, bool down)
{
    KeySlot *sl = slot_find(k->dev, k->code);
    const V850KeyHold *h = v850fake_key_hold(k->dev, k->code);
    unsigned i;

    if (down) {
        if (sl) {
            return sl->releasing ? "err key is still being released" : "ok already down";
        }
        for (i = 0; i < SLOTS && slots[i].used; i++) {
        }
        if (i == SLOTS) {
            return "err too many keys down";
        }
        sl = &slots[i];
        sl->used = true;
        sl->held = sl->releasing = false;
        sl->dev = k->dev;
        sl->code = k->code;
        sl->t_cmd = now_ms();
        sl->next_ticks = h ? h->level[0] : 0;
        sl->stuck_ticks = k->dev == V850FAKE_KEYDEV_FACEPLATE ? V850FAKE_KEY_STUCK_TICKS_FACEPLATE
                                                              : V850FAKE_KEY_STUCK_TICKS_STEERING;
        if (!push_key(k->dev, k->code, V850FAKE_KEYSTATE_DOWN)) {
            sl->used = false;
            return "err queue full";
        }
        slot_poll(sl);
        return v850fake_key_gui_id(k->code) ? "ok down" : "ok down (HMI_AL ignores this code)";
    }
    if (!sl) {
        return "ok not down";
    }
    sl->up_after = now_ms() - sl->t_cmd;
    sl->releasing = true;
    slot_poll(sl);
    return "ok up";
}

const char *v850fake_key_tap(const V850KeyDef *k, unsigned ms)
{
    const char *r = v850fake_key_event(k, true);
    KeySlot *sl = slot_find(k->dev, k->code);

    if (sl && !strncmp(r, "ok down", 7)) {
        sl->up_after = ms;
        sl->releasing = true;
        slot_poll(sl);
    }
    return r;
}

const char *v850fake_knob_turn(const V850KnobDef *k, int steps)
{
    int n = steps < 0 ? -steps : steps;
    struct V850FakeInRotary r = { .encoder = k->encoder, .offset = steps < 0 ? -1 : 1 };
    int i;

    if (n == 0 || n > 32) {
        return "err steps must be 1..32";
    }
    for (i = 0; i < n; i++) {
        if (!out_push(V850FAKE_IN_HMI_OP8B, &r, sizeof(r))) {
            return "err queue full";
        }
    }
    return "ok";
}

/* Debug: send an arbitrary frame to QNX (socket command `frame SRC DST OP [hex data...]`). */
const char *v850fake_raw_frame(uint8_t src, uint8_t dst, uint8_t op, const uint8_t *d, uint8_t len)
{
    if (!keys_s) {
        return "err V850 link not up yet";
    }
    v850fake_send(keys_s, &v850fake_mod_keys, src, dst, op, d, len);
    return "ok sent";
}
