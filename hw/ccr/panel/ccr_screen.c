/*
 * HMP "ccr_screen": describe the composed head-unit frame as TEXT on the monitor.
 *
 * Purpose: let scripts and agents check what is on the screen (which screen is up, did a tap
 * change anything, what does a label say) without a screendump: no file is written, nothing is
 * drawn, the display window is not touched and no extra frame is composed -- the handler only
 * reads the console surface the display device refreshed last (at most one refresh old).
 *
 *   ccr_screen                     same as "info"
 *   ccr_screen info                size, 64-bit frame hash, 8x6 grid of 16-bit cell hashes
 *   ccr_screen hash X Y W H        64-bit hash of one region
 *   ccr_screen grid [COLS ROWS [X Y W H]]
 *                                  ASCII luminance picture (default 64x20 of the whole frame)
 *   ccr_screen gray X Y W H [STEP] region pixels, 8-bit luminance, base64
 *   ccr_screen rgb  X Y W H [STEP] region pixels, 3 bytes R,G,B, base64
 *
 * STEP > 1 box-averages STEP x STEP source pixels into one (a downscaled glance at the screen:
 * "rgb 0 0 800 480 4" is a 200x120 thumbnail, 96 kB of text).  Coordinates are head-unit
 * pixels (0..799, 0..479); the control-panel strip below the image is never included.
 *
 * The pointer marker the display draws at the last touch position is removed first (the
 * display saves the pixels under it, see ccr_panel_cursor_patch()), so hashes and pixels do
 * not depend on where the last ccr_touch landed.
 *
 * Hash = FNV-1a over the R,G,B bytes, row-major: reproducible on the host from the same
 * pixels (vm/ccrscreen.py does exactly that in its self-test).
 */
#include "qemu/osdep.h"
#include "monitor/monitor.h"
#include "monitor/hmp.h"
#include "qobject/qdict.h"
#include "ui/console.h"
#include "ccr_panel.h"

#define CELL_COLS 8
#define CELL_ROWS 6

static uint64_t fnv_region(const uint32_t *px, int stride, int x, int y, int w, int h)
{
    uint64_t hash = 0xcbf29ce484222325ull;
    int i, j;

    for (j = y; j < y + h; j++) {
        const uint32_t *row = px + (size_t)j * stride;

        for (i = x; i < x + w; i++) {
            uint32_t v = row[i];

            hash = (hash ^ ((v >> 16) & 0xff)) * 0x100000001b3ull;
            hash = (hash ^ ((v >> 8) & 0xff)) * 0x100000001b3ull;
            hash = (hash ^ (v & 0xff)) * 0x100000001b3ull;
        }
    }
    return hash;
}

static inline int luma(uint32_t v)
{
    return (((v >> 16) & 0xff) * 77 + ((v >> 8) & 0xff) * 150 + (v & 0xff) * 29) >> 8;
}

/* Copy of the head-unit image (no strip, no pointer marker); g_free() it. NULL if no frame. */
static uint32_t *screen_copy(int *wp, int *hp, int *cxp, int *cyp)
{
    QemuConsole *con = qemu_console_lookup_by_index(0);
    DisplaySurface *surface = con ? qemu_console_surface(con) : NULL;
    const uint32_t *patch;
    uint32_t *buf;
    int w, h, y, cx, cy;

    if (!surface || surface_bits_per_pixel(surface) != 32) {
        return NULL;
    }
    w = surface_width(surface);
    h = surface_height(surface);
    if (ccr_panel_top() && ccr_panel_top() < h) {
        h = ccr_panel_top();
    }
    if (w < 1 || h < 1) {
        return NULL;
    }
    buf = g_new(uint32_t, (size_t)w * h);
    for (y = 0; y < h; y++) {
        memcpy(buf + (size_t)y * w,
               surface_data(surface) + (size_t)y * surface_stride(surface), (size_t)w * 4);
    }
    *cxp = *cyp = -1;
    patch = ccr_panel_cursor_patch(&cx, &cy);
    if (patch) {
        int half = CCR_CURSOR_PATCH / 2, i, j;

        for (j = 0; j < CCR_CURSOR_PATCH; j++) {
            for (i = 0; i < CCR_CURSOR_PATCH; i++) {
                int x = cx - half + i, yy = cy - half + j;

                if (x >= 0 && yy >= 0 && x < w && yy < h) {
                    buf[(size_t)yy * w + x] = patch[j * CCR_CURSOR_PATCH + i];
                }
            }
        }
        *cxp = cx;
        *cyp = cy;
    }
    *wp = w;
    *hp = h;
    return buf;
}

static bool clip(Monitor *mon, int W, int H, int *x, int *y, int *w, int *h)
{
    if (*x < 0 || *y < 0 || *w < 1 || *h < 1 || *x >= W || *y >= H) {
        monitor_printf(mon, "error: region outside the %dx%d screen\n", W, H);
        return false;
    }
    if (*x + *w > W) {
        *w = W - *x;
    }
    if (*y + *h > H) {
        *h = H - *y;
    }
    return true;
}

static void print_b64(Monitor *mon, const uint8_t *data, size_t n)
{
    char *b64 = g_base64_encode(data, n);
    size_t len = strlen(b64), off;

    for (off = 0; off < len; off += 76) {
        monitor_printf(mon, "%.76s\n", b64 + off);
    }
    g_free(b64);
}

void hmp_ccr_screen(Monitor *mon, const QDict *qdict)
{
    const char *op = qdict_get_try_str(qdict, "op");
    int a = qdict_get_try_int(qdict, "a", -1), b = qdict_get_try_int(qdict, "b", -1);
    int c = qdict_get_try_int(qdict, "c", -1), d = qdict_get_try_int(qdict, "d", -1);
    int e = qdict_get_try_int(qdict, "e", -1), f = qdict_get_try_int(qdict, "f", -1);
    int W, H, cx, cy, i, j;
    uint32_t *px = screen_copy(&W, &H, &cx, &cy);

    if (!px) {
        monitor_printf(mon, "error: no 32-bit frame yet\n");
        return;
    }
    if (!op || !strcmp(op, "info")) {
        monitor_printf(mon, "ccr_screen %dx%d hash=%016" PRIx64 " cursor=%d,%d cells=%dx%d\n",
                       W, H, fnv_region(px, W, 0, 0, W, H), cx, cy, CELL_COLS, CELL_ROWS);
        for (j = 0; j < CELL_ROWS; j++) {
            for (i = 0; i < CELL_COLS; i++) {
                int x0 = i * W / CELL_COLS, x1 = (i + 1) * W / CELL_COLS;
                int y0 = j * H / CELL_ROWS, y1 = (j + 1) * H / CELL_ROWS;
                uint64_t hv = fnv_region(px, W, x0, y0, x1 - x0, y1 - y0);

                monitor_printf(mon, "%04x%s", (unsigned)((hv ^ (hv >> 16) ^ (hv >> 32) ^ (hv >> 48))
                                                         & 0xffff),
                               i == CELL_COLS - 1 ? "\n" : " ");
            }
        }
    } else if (!strcmp(op, "hash")) {
        if (clip(mon, W, H, &a, &b, &c, &d)) {
            monitor_printf(mon, "hash %d %d %d %d %016" PRIx64 "\n", a, b, c, d,
                           fnv_region(px, W, a, b, c, d));
        }
    } else if (!strcmp(op, "grid")) {
        static const char ramp[] = " .:-=+*#%@";
        int cols = a > 0 ? a : 64, rows = b > 0 ? b : 20;
        int x = c >= 0 ? c : 0, y = d >= 0 ? d : 0, w = e > 0 ? e : W, h = f > 0 ? f : H;

        if (cols > 200 || rows > 120) {
            monitor_printf(mon, "error: at most 200x120 cells\n");
        } else if (clip(mon, W, H, &x, &y, &w, &h)) {
            char *line = g_malloc(cols + 1);

            monitor_printf(mon, "grid %d %d %d %d cols=%d rows=%d\n", x, y, w, h, cols, rows);
            for (j = 0; j < rows; j++) {
                int y0 = y + j * h / rows, y1 = y + (j + 1) * h / rows;

                y1 = y1 > y0 ? y1 : y0 + 1;
                for (i = 0; i < cols; i++) {
                    int x0 = x + i * w / cols, x1 = x + (i + 1) * w / cols, xx, yy;
                    unsigned sum = 0, n = 0;

                    x1 = x1 > x0 ? x1 : x0 + 1;
                    for (yy = y0; yy < y1 && yy < H; yy++) {
                        for (xx = x0; xx < x1 && xx < W; xx++) {
                            sum += luma(px[(size_t)yy * W + xx]);
                            n++;
                        }
                    }
                    line[i] = ramp[n ? (sum / n) * 10 / 256 : 0];
                }
                line[cols] = 0;
                monitor_printf(mon, "%s\n", line);
            }
            g_free(line);
        }
    } else if (!strcmp(op, "gray") || !strcmp(op, "rgb")) {
        int bpp = op[0] == 'g' ? 1 : 3, step = e > 0 ? e : 1;

        if (clip(mon, W, H, &a, &b, &c, &d)) {
            int ow = (c + step - 1) / step, oh = (d + step - 1) / step;
            uint8_t *out = g_malloc((size_t)ow * oh * bpp), *o = out;

            for (j = 0; j < oh; j++) {
                for (i = 0; i < ow; i++) {
                    unsigned r = 0, g = 0, bl = 0, n = 0;
                    int xx, yy;

                    for (yy = b + j * step; yy < b + (j + 1) * step && yy < b + d; yy++) {
                        for (xx = a + i * step; xx < a + (i + 1) * step && xx < a + c; xx++) {
                            uint32_t v = px[(size_t)yy * W + xx];

                            r += (v >> 16) & 0xff;
                            g += (v >> 8) & 0xff;
                            bl += v & 0xff;
                            n++;
                        }
                    }
                    r /= n;
                    g /= n;
                    bl /= n;
                    if (bpp == 1) {
                        *o++ = (r * 77 + g * 150 + bl * 29) >> 8;
                    } else {
                        *o++ = r;
                        *o++ = g;
                        *o++ = bl;
                    }
                }
            }
            monitor_printf(mon, "%s %d %d %d %d step=%d out=%dx%d\n", op, a, b, c, d, step, ow, oh);
            print_b64(mon, out, (size_t)ow * oh * bpp);
            monitor_printf(mon, "end\n");
            g_free(out);
        }
    } else {
        monitor_printf(mon, "error: unknown op '%s' (info, hash, grid, gray, rgb)\n", op);
    }
    g_free(px);
}
