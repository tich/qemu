/*
 * In-window control panel: a strip of hard-key buttons drawn below the 800x480 head-unit image in
 * the single QEMU console, clickable with the mouse; drives the fake V850 (v850fake_ui_*()).
 *
 * Artwork + hit map are generated offline by emulation_QNX/panel/make_strip.py (strip.xrgb,
 * strip.map) and loaded from $CCR_PANEL_DIR; without them a plain text fallback is drawn.
 * CCR_PANEL=0 disables the strip (console stays at the GFX size, e.g. for 800x480 screendumps).
 * Debug: HMP command `ccr_panel_click X Y [down|up]` (surface pixel coordinates; no state arg = tap).
 */
#ifndef HW_CCR_PANEL_H
#define HW_CCR_PANEL_H

#include <stdbool.h>
#include <stdint.h>

/* Strip height in pixels (0 = panel disabled). Initialises on first call. */
int ccr_panel_height(void);
/* Display geometry, set by the display device: head-unit image is width x top, strip below it. */
void ccr_panel_set_geometry(int width, int top);
int ccr_panel_top(void);          /* 0 if inactive */
int ccr_panel_total_height(void); /* top + strip height */
int ccr_panel_width(void);
/* Draw the strip into `dst` (first strip row), `stride` in bytes. */
void ccr_panel_draw(uint8_t *dst, int stride, int width);
/* True (once) if the strip needs redrawing since the last call. */
bool ccr_panel_take_dirty(void);
/* Pointer state in strip-local pixels (x, y relative to the strip's top-left). */
void ccr_panel_pointer(int x, int y, bool down);
/* Host pointer position in console pixels, drawn as a dot by the display (cocoa shows no cursor). */
void ccr_panel_cursor_set(int x, int y);
bool ccr_panel_cursor_get(int *x, int *y, bool *moved);
/*
 * Pixels under the pointer marker, saved by the display right before it draws the dot, so a
 * screen reader (ccr_screen.c) can describe the frame without the marker in it.  The patch is
 * CCR_CURSOR_PATCH x CCR_CURSOR_PATCH x8r8g8b8 pixels centred on (cx, cy); pixels outside the
 * surface are left untouched.  ccr_panel_cursor_patch() returns NULL if nothing is saved.
 */
#define CCR_CURSOR_PATCH 11
uint32_t *ccr_panel_cursor_patch_buf(int cx, int cy);
const uint32_t *ccr_panel_cursor_patch(int *cx, int *cy);

#endif
