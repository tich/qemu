/*
 * Hard-key / rotary injection API of the fake V850 (v850fake_mod_keys.c), used by the
 * command-line front end v850fake_input.c.  Internal to hw/ccr/v850.  Frame layouts and
 * evidence: the "Hard keys, rotary encoders ..." block at the end of v850fake_vocab.h.
 */
#ifndef HW_CCR_V850FAKE_KEYS_H
#define HW_CCR_V850FAKE_KEYS_H

#include "v850fake_priv.h"

/* What a name's evidence is worth (printed as conf= by the socket's `list`). */
enum V850FakeKeyConf {
    V850FAKE_KEYCONF_FIRM = 0,      /* code -> GUI key id is decoded (HMI_AL table / V850 code); says nothing
                                     * about which physical button emits the code, except on the steering
                                     * wheel where the cal's own names give both */
    V850FAKE_KEYCONF_INFERRED = 1,  /* + the physical button that emits this code is deduced (GUI action,
                                     * manual, decoded tables), the car's button cal block is not read */
    V850FAKE_KEYCONF_GUESS = 2,     /* placeholder name for a valid code; confirm on the GUI */
};

typedef struct V850KeyDef {
    const char *name;     /* upper-case, as typed on the control socket */
    uint8_t code;         /* byte 2 of the 0x8a frame */
    uint8_t dev;          /* enum V850FakeKeyDev */
    uint8_t conf;         /* enum V850FakeKeyConf */
    const char *desc;
} V850KeyDef;

typedef struct V850KnobDef {
    const char *name;
    uint8_t encoder;      /* byte 0 of the 0x8b frame */
    uint8_t conf;
    const char *desc;
} V850KnobDef;

/* The V850's hold behaviour of one key: state-3 frames at `level[0]`, then `level[1]` ticks after the
 * press (0 = none), then every `repeat_ticks` ticks (0 = no repeat).  Tick = V850FAKE_KEY_TICK_MS. */
typedef struct V850KeyHold {
    uint8_t dev, code;
    uint16_t level[2];
    uint16_t repeat_ticks;
} V850KeyHold;

extern const V850KeyDef v850fake_key_defs[];
extern const unsigned v850fake_key_def_count;
extern const V850KnobDef v850fake_knob_defs[];
extern const unsigned v850fake_knob_def_count;

/* Initialise timers; called once from v850fake_input_attach(). */
void v850fake_keys_init(struct V850FakeState *s);

/* GUI key id HMI_AL gives a code (0 = HMI_AL ignores it or code out of 4..0x69). */
unsigned v850fake_key_gui_id(uint8_t code);
/* GUI rotary id HMI_AL gives an encoder id (0 = none). */
unsigned v850fake_enc_gui_id(uint8_t encoder);
/* The V850's hold levels of (dev, code); NULL = the key has none. */
const V850KeyHold *v850fake_key_hold(uint8_t dev, uint8_t code);
/* First hold threshold in ms (ticks * V850FAKE_KEY_TICK_MS), 0 = none. */
unsigned v850fake_key_hold_ms(uint8_t dev, uint8_t code);

/* Look up "NAME" (case-insensitive) or a number ("0x5b", "91"); NULL if unknown/invalid. */
const V850KeyDef *v850fake_key_lookup(const char *s, V850KeyDef *scratch);
const V850KnobDef *v850fake_knob_lookup(const char *s, V850KnobDef *scratch);

/*
 * Key events.  down=true: queue state 2; down=false: queue state 1, or 4 if a hold level was
 * reached.  All later frames (hold levels, repeats, the release, the stuck-key cut-off) are
 * timed from the key command on QEMU_CLOCK_VIRTUAL (see "Timing" in v850fake_mod_keys.c: as the
 * guest sees it that depends on the guest's load).  Returns a static status text ("ok ..." /
 * "err ...").
 */
const char *v850fake_key_event(const V850KeyDef *k, bool down);
/* down, then up `ms` virtual milliseconds later. */
const char *v850fake_key_tap(const V850KeyDef *k, unsigned ms);
/* `steps` detents of an encoder (sign = direction), one 0x8b frame per detent. */
const char *v850fake_knob_turn(const V850KnobDef *k, int steps);

#endif
