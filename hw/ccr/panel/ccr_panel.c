/*
 * In-window control panel for the CCR machine -- see ccr_panel.h.
 *
 * The strip image comes from $CCR_PANEL_DIR/strip.xrgb (+ strip.map hit map) made by
 * emulation_QNX/panel/make_strip.py; if absent, a built-in text-only layout is rendered here with
 * the 8x16 VGA font.  Pressed buttons get a white blend drawn over the image.
 *
 * Input model: one button is "held" from mouse-down to mouse-up (even if the pointer leaves it).
 * key buttons: key down at press, key up at release (>= MIN_PRESS_MS real time so a quick click is a
 * clean tap); knob buttons: one detent at press, then auto-repeat while held.
 */
#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "qemu/log.h"
#include "qemu/cutils.h"
#include "monitor/monitor.h"
#include "monitor/hmp.h"
#include "qobject/qdict.h"
#include "ui/vgafont.h"
#include "hw/ccr/v850/v850fake.h"
#include "ccr_panel.h"

#define MAX_BTNS 64
#define MIN_PRESS_MS 80
#define REPEAT_FIRST_MS 450
#define REPEAT_MS 120

typedef struct PanelBtn {
    int x, y, w, h;
    bool knob;
    int delta;
    char arg[24];
    char label[16];
} PanelBtn;

static bool inited, enabled;
static int strip_w, strip_h;
static uint32_t *strip_px;
static PanelBtn btns[MAX_BTNS];
static int nbtn;
static int geo_w, geo_top;
static bool dirty = true;
static PanelBtn *held;
static bool held_key_down;
static int64_t held_since;
static QEMUTimer *repeat_timer, *release_timer;
static PanelBtn *release_btn;

/* ---- fallback layout (text only) ---------------------------------------------------------- */

typedef struct FbDef { const char *label, *arg; int row, w, knob; } FbDef;
static const FbDef fb_defs[] = {
    {"DRV+", "TEMP_L_UP", 0, 56, 0}, {"DRV-", "TEMP_L_DOWN", 0, 56, 0}, {"AUTO", "AUTO", 0, 56, 0},
    {"CLIMATE", "CLIMATE", 0, 56, 0}, {"DEFROST", "DEFROST_FRONT", 0, 56, 0},
    {"REAR", "DEFROST_REAR", 0, 56, 0}, {"FAN-", "FAN_DOWN", 0, 56, 0}, {"FAN+", "FAN_UP", 0, 56, 0},
    {"SEAT L", "SEAT_L", 0, 56, 0}, {"SEAT R", "SEAT_R", 0, 56, 0}, {"LEAF", "LEAF", 0, 56, 0},
    {"PASS+", "TEMP_R_UP", 0, 56, 0}, {"PASS-", "TEMP_R_DOWN", 0, 56, 0},
    {"PHONE", "PHONE", 1, 64, 0}, {"HOME", "HOME", 1, 64, 0}, {"BACK", "BACK", 1, 64, 0},
    {"SOURCE", "SOURCE", 1, 64, 0}, {"CONFIG", "CONFIG", 1, 64, 0}, {"TONE", "TONE", 1, 64, 0},
    {"FAV", "FAV", 1, 64, 0}, {"INFO", "INFO", 1, 64, 0}, {"TP(clk)", "TP", 1, 64, 0},
    {"AS 1-2", "AS", 1, 64, 0}, {"EJECT", "EJECT", 1, 64, 0},
    {"SEEK-", "SEEK_DOWN", 2, 72, 0}, {"PLAY", "PLAY_PAUSE", 2, 72, 0}, {"SEEK+", "SEEK_UP", 2, 72, 0},
    {"MUTE", "MUTE", 2, 72, 0},
    {"T^", "TUNE", 2, 38, -1}, {"TUNE", "TUNE_PUSH", 2, 92, 0}, {"Tv", "TUNE", 2, 38, 1},
    {"V^", "VOL", 2, 38, 1}, {"VOL", "POWER", 2, 92, 0}, {"Vv", "VOL", 2, 38, -1},
    /* DIAG stands for POWER+TONE pressed together (the window cannot press two buttons) */
    {"DIAG", "DIAG", 2, 56, 0},
    /* steering wheel (V850 dev 2) */
    {"PTT", "SWC_PTT", 3, 72, 0}, {"MUTE/END", "SWC_MUTE_END", 3, 72, 0}, {"SRC", "SWC_SRC", 3, 72, 0},
    {"WHL UP", "SWC_NEXT", 3, 72, 0}, {"WHL DN", "SWC_PREV", 3, 72, 0},
    {"VOL+", "SWC_VOL_UP", 3, 72, 0}, {"VOL-", "SWC_VOL_DOWN", 3, 72, 0},
};

static void fill(int x, int y, int w, int h, uint32_t c)
{
    for (int j = y; j < y + h && j < strip_h; j++) {
        for (int i = x; i < x + w && i < strip_w; i++) {
            strip_px[j * strip_w + i] = c;
        }
    }
}

static void text(int cx, int cy, const char *s, uint32_t c)
{
    int len = strlen(s), x = cx - len * FONT_WIDTH / 2, y = cy - FONT_HEIGHT / 2;

    for (int k = 0; k < len; k++) {
        const uint8_t *g = &vgafont16[(uint8_t)s[k] * FONT_HEIGHT];

        for (int j = 0; j < FONT_HEIGHT; j++) {
            for (int i = 0; i < FONT_WIDTH; i++) {
                int px = x + k * FONT_WIDTH + i, py = y + j;

                if ((g[j] & (0x80 >> i)) && px >= 0 && px < strip_w && py >= 0 && py < strip_h) {
                    strip_px[py * strip_w + px] = c;
                }
            }
        }
    }
}

static void build_fallback(void)
{
    int rowx[4] = {10, 10, 10, 10}, i;

    strip_w = 800;
    strip_h = 6 + 4 * 54;
    strip_px = g_new0(uint32_t, strip_w * strip_h);
    fill(0, 0, strip_w, strip_h, 0x15171a);
    for (i = 0; i < ARRAY_SIZE(fb_defs) && nbtn < MAX_BTNS; i++) {
        const FbDef *d = &fb_defs[i];
        PanelBtn *b = &btns[nbtn++];

        b->w = d->w;
        b->h = 48;
        b->x = rowx[d->row];
        b->y = 6 + d->row * 54;
        rowx[d->row] += d->w + (d->row ? 6 : 4);
        b->knob = d->knob != 0;
        b->delta = d->knob;
        pstrcpy(b->arg, sizeof(b->arg), d->arg);
        pstrcpy(b->label, sizeof(b->label), d->label);
        fill(b->x, b->y, b->w, b->h, 0x484c52);
        fill(b->x + 1, b->y + 1, b->w - 2, b->h - 2, 0x2a2e34);
        text(b->x + b->w / 2, b->y + b->h / 2, d->label, 0xe8eaed);
    }
}

static bool load_files(const char *dir)
{
    g_autofree char *mp = g_build_filename(dir, "strip.map", NULL);
    g_autofree char *ip = g_build_filename(dir, "strip.xrgb", NULL);
    g_autofree char *mt = NULL;
    g_autofree gchar *img = NULL;
    gsize ilen;
    g_auto(GStrv) lines = NULL;

    if (!g_file_get_contents(mp, &mt, NULL, NULL) || !g_file_get_contents(ip, &img, &ilen, NULL)) {
        return false;
    }
    lines = g_strsplit(mt, "\n", -1);
    for (char **l = lines; *l; l++) {
        g_autofree char *cp = g_strdup(*l);
        char *hash = strchr(cp, '#');
        g_auto(GStrv) w = NULL;
        int n;

        if (hash) {
            *hash++ = 0;
        }
        w = g_strsplit_set(g_strstrip(cp), " \t", -1);
        for (n = 0; w[n]; n++) {
            if (!w[n][0]) {      /* drop empty tokens from repeated blanks */
                g_free(w[n]);
                memmove(&w[n], &w[n + 1], (g_strv_length(&w[n]) ) * sizeof(char *));
                n--;
            }
        }
        if (n == 3 && !strcmp(w[0], "size")) {
            strip_w = atoi(w[1]);
            strip_h = atoi(w[2]);
        } else if (n >= 7 && !strcmp(w[0], "btn") && nbtn < MAX_BTNS) {
            PanelBtn *b = &btns[nbtn];

            b->x = atoi(w[1]); b->y = atoi(w[2]); b->w = atoi(w[3]); b->h = atoi(w[4]);
            b->knob = !strcmp(w[5], "knob");
            b->delta = b->knob && n >= 8 ? atoi(w[7]) : 0;
            pstrcpy(b->arg, sizeof(b->arg), w[6]);
            pstrcpy(b->label, sizeof(b->label), hash ? g_strstrip(hash) : w[6]);
            nbtn++;
        }
    }
    if (strip_w <= 0 || strip_h <= 0 || ilen != (gsize)strip_w * strip_h * 4) {
        nbtn = 0;
        return false;
    }
    strip_px = g_memdup2(img, ilen);
    return true;
}

/* ---- press / release ------------------------------------------------------------------------ */

static void btn_up(PanelBtn *b)
{
    if (held_key_down && !b->knob) {
        v850fake_ui_key(b->arg, false);
    }
}

static void release_cb(void *opaque)
{
    PanelBtn *b = release_btn;

    if (b) {
        v850fake_ui_key(b->arg, false);
        release_btn = NULL;
        dirty = true;
    }
}

static void repeat_cb(void *opaque)
{
    if (held && held->knob) {
        v850fake_ui_knob(held->arg, held->delta);
        timer_mod(repeat_timer, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + REPEAT_MS);
    }
}

static void init_once(void)
{
    const char *dir, *e;

    if (inited) {
        return;
    }
    inited = true;
    e = getenv("CCR_PANEL");
    if (e && !strcmp(e, "0")) {
        return;
    }
    dir = getenv("CCR_PANEL_DIR");
    if (!dir || !load_files(dir)) {
        if (dir) {
            qemu_log_mask(LOG_UNIMP, "ccr_panel: no usable strip.xrgb/strip.map in %s, "
                          "using the text fallback\n", dir);
        }
        nbtn = 0;
        g_free(strip_px);
        build_fallback();
    }
    repeat_timer = timer_new_ms(QEMU_CLOCK_REALTIME, repeat_cb, NULL);
    release_timer = timer_new_ms(QEMU_CLOCK_REALTIME, release_cb, NULL);
    enabled = true;
}

int ccr_panel_height(void)
{
    init_once();
    return enabled ? strip_h : 0;
}

void ccr_panel_set_geometry(int width, int top)
{
    geo_w = width;
    geo_top = top;
}

int ccr_panel_top(void) { return enabled ? geo_top : 0; }
int ccr_panel_total_height(void) { return enabled ? geo_top + strip_h : 0; }
int ccr_panel_width(void) { return geo_w; }

bool ccr_panel_take_dirty(void)
{
    bool d = dirty;

    dirty = false;
    return d;
}

void ccr_panel_draw(uint8_t *dst, int stride, int width)
{
    int n = MIN(width, strip_w);

    if (!enabled) {
        return;
    }
    for (int y = 0; y < strip_h; y++) {
        uint32_t *row = (uint32_t *)(dst + (size_t)y * stride);

        memset(row, 0x15, width * 4);
        memcpy(row, strip_px + y * strip_w, n * 4);
    }
    for (int i = 0; i < nbtn; i++) {
        PanelBtn *b = &btns[i];

        if (b != held && b != release_btn) {
            continue;
        }
        for (int y = b->y; y < b->y + b->h && y < strip_h; y++) {
            uint32_t *row = (uint32_t *)(dst + (size_t)y * stride);

            for (int x = b->x; x < b->x + b->w && x < n; x++) {
                uint32_t p = row[x];
                /* 45% towards the highlight blue */
                uint32_t r = (((p >> 16) & 0xff) * 11 + 0x4a * 9) / 20;
                uint32_t g = (((p >> 8) & 0xff) * 11 + 0x90 * 9) / 20;
                uint32_t bl = ((p & 0xff) * 11 + 0xd9 * 9) / 20;

                row[x] = (r << 16) | (g << 8) | bl;
            }
        }
    }
}

void ccr_panel_pointer(int x, int y, bool down)
{
    if (!enabled) {
        return;
    }
    if (down && !held) {
        for (int i = 0; i < nbtn; i++) {
            PanelBtn *b = &btns[i];

            if (x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h) {
                if (release_btn == b) {        /* re-press during the min-press delay */
                    timer_del(release_timer);
                    release_btn = NULL;
                    v850fake_ui_key(b->arg, false);
                }
                held = b;
                held_since = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);
                if (b->knob) {
                    v850fake_ui_knob(b->arg, b->delta);
                    timer_mod(repeat_timer, held_since + REPEAT_FIRST_MS);
                    held_key_down = false;
                } else {
                    v850fake_ui_key(b->arg, true);
                    held_key_down = true;
                }
                dirty = true;
                break;
            }
        }
    } else if (!down && held) {
        PanelBtn *b = held;
        int64_t now = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);

        timer_del(repeat_timer);
        held = NULL;
        if (!b->knob && held_key_down) {
            if (now - held_since < MIN_PRESS_MS) {
                if (release_btn) {
                    v850fake_ui_key(release_btn->arg, false);
                }
                release_btn = b;
                timer_mod(release_timer, held_since + MIN_PRESS_MS);
            } else {
                btn_up(b);
            }
        }
        held_key_down = false;
        dirty = true;
    }
}

/* HMP: ccr_panel_click X Y [down|up]  (console pixel coordinates; no state = tap) */
void hmp_ccr_panel_click(Monitor *mon, const QDict *qdict)
{
    int x = qdict_get_int(qdict, "x"), y = qdict_get_int(qdict, "y");
    const char *st = qdict_get_try_str(qdict, "state");
    int top = ccr_panel_top();

    if (!enabled || !top) {
        monitor_printf(mon, "panel inactive (no GFX frame yet, or CCR_PANEL=0)\n");
        return;
    }
    ccr_panel_cursor_set(x, y);     /* also moves the marker dot (handy for testing) */
    y -= top;
    if (st && !strcmp(st, "up")) {
        ccr_panel_pointer(x, y, false);
    } else {
        ccr_panel_pointer(x, y, true);
        if (!st || strcmp(st, "down")) {
            ccr_panel_pointer(x, y, false);
        }
    }
    monitor_printf(mon, "ok\n");
}

static int cur_x = -1, cur_y = -1;
static bool cur_moved;

void ccr_panel_cursor_set(int x, int y)
{
    if (x != cur_x || y != cur_y) {
        cur_x = x;
        cur_y = y;
        cur_moved = true;
    }
}

bool ccr_panel_cursor_get(int *x, int *y, bool *moved)
{
    *x = cur_x;
    *y = cur_y;
    *moved = cur_moved;
    cur_moved = false;
    return cur_x >= 0;
}

static uint32_t cur_patch[CCR_CURSOR_PATCH * CCR_CURSOR_PATCH];
static int cur_patch_x = -1, cur_patch_y = -1;

uint32_t *ccr_panel_cursor_patch_buf(int cx, int cy)
{
    cur_patch_x = cx;
    cur_patch_y = cy;
    return cur_patch;
}

const uint32_t *ccr_panel_cursor_patch(int *cx, int *cy)
{
    *cx = cur_patch_x;
    *cy = cur_patch_y;
    return cur_patch_x >= 0 ? cur_patch : NULL;
}
