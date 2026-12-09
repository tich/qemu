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
 */
#include "qemu/osdep.h"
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

const V850KeyDef v850fake_key_defs[] = {
    /* radio faceplate -- names are placeholders for valid codes */
    K("HOME", V850FAKE_KEY_HOME, 0, FIRM, "home page"),
    K("BACK", V850FAKE_KEY_BACK, 0, FIRM, "back"),
    K("SOURCE", V850FAKE_KEY_SOURCE, 0, FIRM, "audio source"),
    K("CONFIG", V850FAKE_KEY_CONFIG, 0, FIRM, "config / settings"),
    K("TUNE_PUSH", V850FAKE_KEY_TUNE_PUSH, 0, FIRM, "TUNE/MENU knob push"),
    K("POWER", V850FAKE_KEY_POWER, 0, FIRM, "VOL/PWR knob push (TogglePower)"),
    K("EJECT", V850FAKE_KEY_EJECT, 0, FIRM, "CD eject (not on the panel)"),
    K("SEEK_DOWN", V850FAKE_KEY_SEEK_DOWN, 0, FIRM, "seek back"),
    K("SEEK_UP", V850FAKE_KEY_SEEK_UP, 0, FIRM, "seek forward"),
    K("FAV", V850FAKE_KEY_FAV, 0, FIRM, "favorites"),
    K("MUTE", V850FAKE_KEY_MUTE, 0, FIRM, "mute"),
    K("AS", V850FAKE_KEY_AS, 0, FIRM, "AS 1-2 (autostore)"),
    K("INFO", V850FAKE_KEY_INFO, 0, FIRM, "info"),
    K("PLAY_PAUSE", V850FAKE_KEY_PLAY_PAUSE, 0, FIRM, "play/pause"),
    K("TP", V850FAKE_KEY_TP, 0, FIRM, "traffic program"),
    K("TONE", V850FAKE_KEY_TONE, 0, FIRM, "tone"),
    K("PHONE", V850FAKE_KEY_PHONE, 0, FIRM, "phone"),
    K("DIAG", V850FAKE_KEY_DIAG, 0, FIRM, "Diagnostics Mode Main Menu (verified)"),
    /* climate (route to the GUI unconfirmed; see README) */
    K("CLIMATE", V850FAKE_KEY_CLIMATE, 0, GUESS, "climate screen"),
    K("AUTO", V850FAKE_KEY_AUTO, 0, GUESS, "auto climate"),
    K("DEFROST_FRONT", V850FAKE_KEY_DEFROST_FRONT, 0, GUESS, "front defrost"),
    K("DEFROST_REAR", V850FAKE_KEY_DEFROST_REAR, 0, GUESS, "rear defrost"),
    K("TEMP_L_UP", V850FAKE_KEY_TEMP_L_UP, 0, GUESS, "driver temp up"),
    K("TEMP_L_DOWN", V850FAKE_KEY_TEMP_L_DOWN, 0, GUESS, "driver temp down"),
    K("TEMP_R_UP", V850FAKE_KEY_TEMP_R_UP, 0, GUESS, "passenger temp up"),
    K("TEMP_R_DOWN", V850FAKE_KEY_TEMP_R_DOWN, 0, GUESS, "passenger temp down"),
    K("FAN_UP", V850FAKE_KEY_FAN_UP, 0, GUESS, "fan up"),
    K("FAN_DOWN", V850FAKE_KEY_FAN_DOWN, 0, GUESS, "fan down"),
    K("SEAT_L", V850FAKE_KEY_SEAT_L, 0, GUESS, "driver seat heat"),
    K("SEAT_R", V850FAKE_KEY_SEAT_R, 0, GUESS, "passenger seat heat"),
    K("ECO", V850FAKE_KEY_ECO, 0, FIRM, "eco leaf"),
    /* steering wheel (dev 3): codes from V850 FUN_000d88c0 */
    S("SWC0", V850FAKE_KEY_SWC_SEEK_A, "SWC idx0 (media only)"),
    S("SWC1", V850FAKE_KEY_SWC_SEEK_B, "SWC idx1 (media only)"),
    S("SWC2", V850FAKE_KEY_SWC_2, "SWC idx2"),
    S("SWC3", V850FAKE_KEY_SWC_3, "SWC idx3"),
    S("SWC4", V850FAKE_KEY_SWC_4, "SWC idx4"),
    S("SWC_VOL_UP", V850FAKE_KEY_SWC_VOL_UP_GUESS, "SWC idx5"),
    S("SWC_VOL_DOWN", V850FAKE_KEY_SWC_VOL_DOWN_GUESS, "SWC idx6"),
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

/* V850 ROM table 0x10fcf4 (file 0xf8af4): key -> first hold threshold in ms. */
static const struct { uint8_t code; uint16_t ms; } hold_ms[] = {
    { 14, 400 }, { 15, 400 }, { 61, 150 }, { 36, 500 }, { 38, 500 },
    { 4, 150 }, { 5, 150 }, { 6, 150 }, { 7, 150 }, { 8, 150 }, { 9, 150 },
    { 10, 700 }, { 92, 150 }, { 21, 150 }, { 78, 150 }, { 29, 150 },
    { 66, 150 }, { 67, 150 }, { 200, 300 },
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

unsigned v850fake_key_hold_ms(uint8_t code)
{
    unsigned i;

    for (i = 0; i < ARRAY_SIZE(hold_ms); i++) {
        if (hold_ms[i].code == code) {
            return hold_ms[i].ms;
        }
    }
    return 0;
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
#define SLOTS 8

typedef struct OutFrame {
    uint8_t op, len;
    uint8_t d[4];
} OutFrame;

typedef struct KeySlot {
    bool used, held;
    uint8_t dev, code;
    QEMUTimer *hold_timer;
    QEMUTimer *tap_timer;
} KeySlot;

static struct V850FakeState *keys_s;
static OutFrame outq[OUTQ_LEN];
static unsigned outq_head, outq_count;
static QEMUTimer *out_timer;
static KeySlot slots[SLOTS];

static void out_arm(void)
{
    if (!timer_pending(out_timer)) {
        timer_mod(out_timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + OUT_PERIOD_MS);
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

static void hold_fire(void *opaque)
{
    KeySlot *sl = opaque;

    sl->held = true;
    push_key(sl->dev, sl->code, V850FAKE_KEYSTATE_HOLD);
}

static void tap_fire(void *opaque)
{
    KeySlot *sl = opaque;
    V850KeyDef k = { .code = sl->code, .dev = sl->dev };

    v850fake_key_event(&k, false);
}

void v850fake_keys_init(struct V850FakeState *s)
{
    unsigned i;

    keys_s = s;
    out_timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, out_tick, NULL);
    for (i = 0; i < SLOTS; i++) {
        slots[i].hold_timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, hold_fire, &slots[i]);
        slots[i].tap_timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, tap_fire, &slots[i]);
    }
}

const char *v850fake_key_event(const V850KeyDef *k, bool down)
{
    KeySlot *sl = slot_find(k->dev, k->code);
    unsigned hold = v850fake_key_hold_ms(k->code);
    unsigned i;

    if (down) {
        if (sl) {
            return "ok already down";
        }
        for (i = 0; i < SLOTS && slots[i].used; i++) {
        }
        if (i == SLOTS) {
            return "err too many keys down";
        }
        sl = &slots[i];
        sl->used = true;
        sl->held = false;
        sl->dev = k->dev;
        sl->code = k->code;
        if (!push_key(k->dev, k->code, V850FAKE_KEYSTATE_DOWN)) {
            sl->used = false;
            return "err queue full";
        }
        if (hold) {
            timer_mod(sl->hold_timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + hold);
        }
        return v850fake_key_gui_id(k->code) ? "ok down" : "ok down (HMI_AL ignores this code)";
    }
    if (!sl) {
        return "ok not down";
    }
    timer_del(sl->hold_timer);
    timer_del(sl->tap_timer);
    push_key(sl->dev, sl->code, sl->held ? V850FAKE_KEYSTATE_UP_AFTER_HOLD : V850FAKE_KEYSTATE_UP);
    sl->used = false;
    return "ok up";
}

const char *v850fake_key_tap(const V850KeyDef *k, unsigned ms)
{
    const char *r = v850fake_key_event(k, true);
    KeySlot *sl = slot_find(k->dev, k->code);

    if (sl && !strncmp(r, "ok down", 7)) {
        timer_mod(sl->tap_timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + ms);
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
