/*
 * v850fake input injection: a line-protocol control socket for the fake V850.
 *
 * Attach: a chardev with id "v850in" (e.g. -chardev socket,id=v850in,path=...,server=on,
 * wait=off) is looked up when the device is created (v850fake_create()); without it nothing
 * happens.  A socket chardev serves one client at a time, so clients should connect, send
 * their lines, read the replies and disconnect again.
 *
 * Protocol: one command per line, one reply line per command ("ok ..." or "err ..."),
 * except `help` and `list`, which end with a line "end".
 *   key NAME|CODE down|up|tap [ms]   hard key (names: `list`; CODE = raw HMI key code 4..0x69).
 *     Hold levels, the release and `tap`'s ms (default 60) are timed from this command on QEMU's
 *     virtual clock (v850fake_mod_keys.c "Timing").  The guest's own clock (what HMI_AL stamps and
 *     the GUI's hold timers use) runs slower than that while the guest is idle, so the HMI can see
 *     a shorter press than asked for; judge holds by HMI_AL's trace stamps, not by the ms given.
 *   `list` prints conf=firm|inferred|guess (FIRM: the code -> GUI id is decoded; INFERRED: the
 *     faceplate button that sends it is deduced, not proven; GUESS: a placeholder name).
 *   knob NAME|ID +N|-N               rotary encoder detents (VOL, TUNE, or raw encoder id)
 *   frame SRC DST OP [hex data...]   raw frame to QNX (debug).  POWER+BACK, as in the MMP_DIAG trace
 *                                    (LOG (85)): `frame 0x51 0xaa 0x18` (src 0x51 dst 0xaa op 0x18, no
 *                                    data).  Only that frame; two-key combos are not detected here.
 *   help | list | ping
 * Frame layouts and evidence: end of v850fake_vocab.h; implementation: v850fake_mod_keys.c.
 */
#include "qemu/osdep.h"
#include "v850fake.h"
#include "v850fake_keys.h"
#include "v850fake_vocab.h"
#include "chardev/char-fe.h"
#include "qemu/log.h"

#define INPUT_CHARDEV_ID "v850in"
#define LINE_MAX_LEN 200

static CharFrontend input_chr;
static char linebuf[LINE_MAX_LEN];
static unsigned linelen;

static void reply(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
static void reply(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(buf) - 2) {
        n = sizeof(buf) - 2;
    }
    buf[n++] = '\n';
    qemu_chr_fe_write_all(&input_chr, (uint8_t *)buf, n);
}

static const char *conf_name(unsigned c)
{
    return c == V850FAKE_KEYCONF_FIRM ? "firm" : c == V850FAKE_KEYCONF_INFERRED ? "inferred" : "guess";
}

static void cmd_help(void)
{
    reply("# v850fake input: key NAME|CODE down|up|tap [ms]; knob VOL|TUNE|ID +N|-N; frame SRC DST OP [data...]; list; ping");
    reply("# frames: 51 52 8a 04 [1][dev][code][state] (keys), 51 52 8b 02 [enc][offset] (knobs)");
    reply("# POWER+BACK combo frame (MMP_DIAG): frame 0x51 0xaa 0x18");
    reply("end");
}

static void cmd_list(void)
{
    unsigned i;

    for (i = 0; i < v850fake_key_def_count; i++) {
        const V850KeyDef *k = &v850fake_key_defs[i];

        const V850KeyHold *h = v850fake_key_hold(k->dev, k->code);

        reply("key %s code=0x%02x dev=%u gui=%u hold_ms=%u hold2_ms=%u repeat_ms=%u conf=%s # %s",
              k->name, k->code, k->dev, v850fake_key_gui_id(k->code),
              v850fake_key_hold_ms(k->dev, k->code),
              h ? h->level[1] * V850FAKE_KEY_TICK_MS : 0,
              h ? h->repeat_ticks * V850FAKE_KEY_TICK_MS : 0, conf_name(k->conf), k->desc);
    }
    for (i = 0; i < v850fake_knob_def_count; i++) {
        const V850KnobDef *k = &v850fake_knob_defs[i];

        reply("knob %s enc=%u gui_rotary=%u conf=%s # %s", k->name, k->encoder,
              v850fake_enc_gui_id(k->encoder), conf_name(k->conf), k->desc);
    }
    reply("end");
}

static void handle_line(char *line)
{
    g_auto(GStrv) w = g_strsplit_set(g_strstrip(line), " \t", -1);
    g_autoptr(GPtrArray) a = g_ptr_array_new();
    char **p;
    const char *cmd;

    for (p = w; *p; p++) {
        if (**p) {
            g_ptr_array_add(a, *p);
        }
    }
    if (!a->len) {
        return;
    }
#define ARG(i) ((i) < a->len ? (const char *)a->pdata[i] : "")
    cmd = ARG(0);
    if (!g_ascii_strcasecmp(cmd, "help")) {
        cmd_help();
    } else if (!g_ascii_strcasecmp(cmd, "list")) {
        cmd_list();
    } else if (!g_ascii_strcasecmp(cmd, "ping")) {
        reply("ok pong");
    } else if (!g_ascii_strcasecmp(cmd, "key") && a->len >= 3) {
        V850KeyDef scratch;
        const V850KeyDef *k = v850fake_key_lookup(ARG(1), &scratch);
        const char *act = ARG(2);

        if (!k) {
            reply("err unknown key '%s' (try list; raw codes are 4..0x69)", ARG(1));
        } else if (!g_ascii_strcasecmp(act, "down")) {
            reply("%s", v850fake_key_event(k, true));
        } else if (!g_ascii_strcasecmp(act, "up")) {
            reply("%s", v850fake_key_event(k, false));
        } else if (!g_ascii_strcasecmp(act, "tap")) {
            unsigned ms = a->len > 3 ? strtoul(ARG(3), NULL, 0) : 60;

            reply("%s", v850fake_key_tap(k, ms ? ms : 60));
        } else {
            reply("err action must be down, up or tap");
        }
    } else if (!g_ascii_strcasecmp(cmd, "knob") && a->len >= 3) {
        V850KnobDef scratch;
        const V850KnobDef *k = v850fake_knob_lookup(ARG(1), &scratch);

        if (!k) {
            reply("err unknown knob '%s'", ARG(1));
        } else {
            reply("%s", v850fake_knob_turn(k, (int)strtol(ARG(2), NULL, 0)));
        }
    } else if (!g_ascii_strcasecmp(cmd, "frame") && a->len >= 4) {
        /* frame SRC DST OP [data bytes], all numbers hex/dec (debug aid for HMI experiments) */
        uint8_t d[0x68];
        unsigned i, n = 0;

        for (i = 4; i < a->len && n < sizeof(d); i++) {
            d[n++] = strtoul(ARG(i), NULL, 0);
        }
        reply("%s", v850fake_raw_frame(strtoul(ARG(1), NULL, 0), strtoul(ARG(2), NULL, 0),
                                       strtoul(ARG(3), NULL, 0), d, n));
    } else {
        reply("err unknown command (try help)");
    }
#undef ARG
}

static int input_can_read(void *opaque)
{
    return 64;
}

static void input_read(void *opaque, const uint8_t *buf, int size)
{
    int i;

    for (i = 0; i < size; i++) {
        if (buf[i] == '\n' || buf[i] == '\r') {
            linebuf[linelen] = 0;
            if (linelen) {
                handle_line(linebuf);
            }
            linelen = 0;
        } else if (linelen < LINE_MAX_LEN - 1) {
            linebuf[linelen++] = buf[i];
        }
    }
}

static void input_event(void *opaque, QEMUChrEvent event)
{
    if (event == CHR_EVENT_OPENED) {
        linelen = 0;
    }
}

void v850fake_input_attach(DeviceState *dev)
{
    Chardev *chr = qemu_chr_find(INPUT_CHARDEV_ID);

    /* DeviceState* == V850FakeState*: SysBusDevice is the first member.  Done even without the
     * socket: the in-window panel (hw/ccr/panel) injects through v850fake_ui_*() below. */
    v850fake_keys_init((struct V850FakeState *)dev);
    if (!chr) {
        return;
    }
    if (!qemu_chr_fe_init(&input_chr, chr, NULL)) {
        return;
    }
    qemu_chr_fe_set_handlers(&input_chr, input_can_read, input_read, input_event, NULL, NULL,
                             NULL, true);
}

/* ---- in-process API for the in-window panel (hw/ccr/panel/ccr_panel.c) ---------------------- */

const char *v850fake_ui_key(const char *name, bool down)
{
    V850KeyDef scratch;
    const V850KeyDef *k = v850fake_key_lookup(name, &scratch);

    return k ? v850fake_key_event(k, down) : "err unknown key";
}

const char *v850fake_ui_knob(const char *name, int steps)
{
    V850KnobDef scratch;
    const V850KnobDef *k = v850fake_knob_lookup(name, &scratch);

    return k ? v850fake_knob_turn(k, steps) : "err unknown knob";
}
