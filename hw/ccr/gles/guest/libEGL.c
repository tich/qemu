/*
 * libEGL.so.1 replacement for the emulated CCR head unit.
 *
 * A minimal fake EGL 1.4: one display, one config (RGBA8888, D24S8,
 * window+pbuffer, ES2), a small pool of window surfaces whose size is
 * reported by eglQuerySurface (default 800x480, override with
 * CCR_EGL_WIDTH / CCR_EGL_HEIGHT).  Nothing is rendered here: all drawing goes
 * through libGLESv2.so.1 to the ccr-gles device.  The native window handed
 * to eglCreateWindowSurface (a KD window) is ignored.
 *
 *  - eglMakeCurrent(ctx, window surface) -> GLH_INIT (host default fb size)
 *  - eglSwapBuffers on the current window surface of a process that has a
 *    current context -> GLH_SNAPSHOT (latch the frame for the display)
 *    plus a ~16 ms sleep standing in for vsync (CCR_EGL_SWAP_MS)
 *  - processes that never make a context current (e.g. MM_AnimationService)
 *    never touch the host framebuffer.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../gles_wire.h"
#include "ccr_gles_guest.h"

#define EXPORT CCR_EXPORT
typedef int32_t EGLint;
typedef uint32_t EGLBoolean, EGLenum;
typedef void *EGLDisplay, *EGLConfig, *EGLSurface, *EGLContext, *EGLNativeDisplayType,
    *EGLNativeWindowType, *EGLNativePixmapType, *EGLClientBuffer;

#define EGL_TRUE 1
#define EGL_FALSE 0
#define EGL_NONE 0x3038

#define EGL_SUCCESS 0x3000
#define EGL_NOT_INITIALIZED 0x3001
#define EGL_BAD_ACCESS 0x3002
#define EGL_BAD_ALLOC 0x3003
#define EGL_BAD_ATTRIBUTE 0x3004
#define EGL_BAD_CONFIG 0x3005
#define EGL_BAD_CONTEXT 0x3006
#define EGL_BAD_CURRENT_SURFACE 0x3007
#define EGL_BAD_DISPLAY 0x3008
#define EGL_BAD_MATCH 0x3009
#define EGL_BAD_NATIVE_PIXMAP 0x300A
#define EGL_BAD_NATIVE_WINDOW 0x300B
#define EGL_BAD_PARAMETER 0x300C
#define EGL_BAD_SURFACE 0x300D

#define EGL_VENDOR 0x3053
#define EGL_VERSION 0x3054
#define EGL_EXTENSIONS 0x3055
#define EGL_CLIENT_APIS 0x308D
#define EGL_OPENGL_ES_API 0x30A0
#define EGL_WIDTH 0x3057
#define EGL_HEIGHT 0x3056
#define EGL_RENDER_BUFFER 0x3086
#define EGL_BACK_BUFFER 0x3084
#define EGL_SWAP_BEHAVIOR 0x3093
#define EGL_BUFFER_DESTROYED 0x3095
#define EGL_HORIZONTAL_RESOLUTION 0x3090
#define EGL_VERTICAL_RESOLUTION 0x3091
#define EGL_PIXEL_ASPECT_RATIO 0x3092
#define EGL_LARGEST_PBUFFER 0x3058
#define EGL_CONFIG_ID 0x3028
#define EGL_CONTEXT_CLIENT_TYPE 0x3097
#define EGL_CONTEXT_CLIENT_VERSION 0x3098

#define DPY ((EGLDisplay)&g_dpy_tag)
#define CFG ((EGLConfig)1)
static char g_dpy_tag;

typedef struct {
    int used, window;
    EGLint w, h;
} Surf;
#define NSURF 8
#define NCTX 8
static Surf g_surf[NSURF];
static char g_ctx_used[NCTX];
static EGLint g_err = EGL_SUCCESS;
static int g_init;
static EGLenum g_api = EGL_OPENGL_ES_API;
static EGLContext g_cur_ctx;
static EGLSurface g_cur_draw;
static int g_swap_ms = -1;


static EGLBoolean fail(EGLint e)
{
    g_err = e;
    __ccr_gles_log("EGL error 0x%x", e);
    return EGL_FALSE;
}
static EGLBoolean ok(void)
{
    g_err = EGL_SUCCESS;
    return EGL_TRUE;
}
static int env_int(const char *n, int def)
{
    const char *e = getenv(n);

    return e && *e ? atoi(e) : def;
}

static Surf *surf_of(EGLSurface s)
{
    uintptr_t i = (uintptr_t)s;

    if (i < 1 || i > NSURF || !g_surf[i - 1].used) {
        return NULL;
    }
    return &g_surf[i - 1];
}

EXPORT EGLint eglGetError(void)
{
    EGLint e = g_err;

    g_err = EGL_SUCCESS;
    return e;
}

EXPORT EGLDisplay eglGetDisplay(EGLNativeDisplayType d)
{
    return DPY;
}

EXPORT EGLBoolean eglInitialize(EGLDisplay d, EGLint *major, EGLint *minor)
{
    if (d != DPY) {
        return fail(EGL_BAD_DISPLAY);
    }
    g_init = 1;
    if (major) {
        *major = 1;
    }
    if (minor) {
        *minor = 4;
    }
    return ok();
}

EXPORT EGLBoolean eglTerminate(EGLDisplay d)
{
    if (d != DPY) {
        return fail(EGL_BAD_DISPLAY);
    }
    g_init = 0;
    return ok();
}

EXPORT const char *eglQueryString(EGLDisplay d, EGLint name)
{
    if (d != DPY && d != NULL) {
        fail(EGL_BAD_DISPLAY);
        return NULL;
    }
    g_err = EGL_SUCCESS;
    switch (name) {
    case EGL_VENDOR: return "Imagination Technologies";
    case EGL_VERSION: return "1.4";
    case EGL_EXTENSIONS: return "";
    case EGL_CLIENT_APIS: return "OpenGL_ES";
    }
    fail(EGL_BAD_PARAMETER);
    return NULL;
}

EXPORT EGLBoolean eglGetConfigs(EGLDisplay d, EGLConfig *c, EGLint size, EGLint *num)
{
    if (d != DPY) {
        return fail(EGL_BAD_DISPLAY);
    }
    if (!num) {
        return fail(EGL_BAD_PARAMETER);
    }
    if (c && size > 0) {
        c[0] = CFG;
        *num = 1;
    } else {
        *num = c ? 0 : 1;
    }
    return ok();
}

EXPORT EGLBoolean eglChooseConfig(EGLDisplay d, const EGLint *attr, EGLConfig *c,
                                  EGLint size, EGLint *num)
{
    /* Single config: every request is satisfied by it. */
    return eglGetConfigs(d, c, size, num);
}

EXPORT EGLBoolean eglGetConfigAttrib(EGLDisplay d, EGLConfig c, EGLint a, EGLint *v)
{
    EGLint r;

    if (d != DPY) {
        return fail(EGL_BAD_DISPLAY);
    }
    if (c != CFG) {
        return fail(EGL_BAD_CONFIG);
    }
    if (!v) {
        return fail(EGL_BAD_PARAMETER);
    }
    switch (a) {
    case 0x3020: r = 32; break;             /* BUFFER_SIZE */
    case 0x3021: r = 8; break;              /* ALPHA_SIZE */
    case 0x3022: case 0x3023: case 0x3024: r = 8; break; /* B/G/R */
    case 0x3025: r = 24; break;             /* DEPTH_SIZE */
    case 0x3026: r = 8; break;              /* STENCIL_SIZE */
    case 0x3027: r = EGL_NONE; break;       /* CONFIG_CAVEAT */
    case 0x3028: r = 1; break;              /* CONFIG_ID */
    case 0x3029: r = 0; break;              /* LEVEL */
    case 0x302A: case 0x302C: r = 2048; break; /* MAX_PBUFFER_HEIGHT/WIDTH */
    case 0x302B: r = 2048 * 2048; break;    /* MAX_PBUFFER_PIXELS */
    case 0x302D: r = EGL_TRUE; break;       /* NATIVE_RENDERABLE */
    case 0x302E: r = 0x1420; break;         /* NATIVE_VISUAL_ID: GF_FORMAT_BGRA8888 */
    case 0x302F: r = 0; break;              /* NATIVE_VISUAL_TYPE */
    case 0x3031: case 0x3032: r = 0; break; /* SAMPLES, SAMPLE_BUFFERS */
    case 0x3033: r = 0x0005; break;         /* SURFACE_TYPE: PBUFFER|WINDOW */
    case 0x3034: r = EGL_NONE; break;       /* TRANSPARENT_TYPE */
    case 0x3035: case 0x3036: case 0x3037: r = 0; break;
    case 0x3039: case 0x303A: r = EGL_FALSE; break; /* BIND_TO_TEXTURE_* */
    case 0x303B: r = 0; break;              /* MIN_SWAP_INTERVAL */
    case 0x303C: r = 1; break;              /* MAX_SWAP_INTERVAL */
    case 0x303D: case 0x303E: r = 0; break; /* LUMINANCE_SIZE, ALPHA_MASK_SIZE */
    case 0x303F: r = 0x308E; break;         /* COLOR_BUFFER_TYPE: RGB_BUFFER */
    case 0x3040: r = 0x0004; break;         /* RENDERABLE_TYPE: OPENGL_ES2 */
    case 0x3041: r = 0; break;              /* MATCH_NATIVE_PIXMAP */
    case 0x3042: r = 0x0004; break;         /* CONFORMANT */
    default:
        return fail(EGL_BAD_ATTRIBUTE);
    }
    *v = r;
    return ok();
}

EXPORT EGLContext eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext share,
                                   const EGLint *attr)
{
    int i;

    if (d != DPY) {
        fail(EGL_BAD_DISPLAY);
        return NULL;
    }
    for (i = 0; i < NCTX; i++) {
        if (!g_ctx_used[i]) {
            g_ctx_used[i] = 1;
            g_err = EGL_SUCCESS;
            return (EGLContext)(uintptr_t)(i + 1);
        }
    }
    fail(EGL_BAD_ALLOC);
    return NULL;
}

EXPORT EGLBoolean eglDestroyContext(EGLDisplay d, EGLContext ctx)
{
    uintptr_t i = (uintptr_t)ctx;

    if (d != DPY) {
        return fail(EGL_BAD_DISPLAY);
    }
    if (i < 1 || i > NCTX || !g_ctx_used[i - 1]) {
        return fail(EGL_BAD_CONTEXT);
    }
    g_ctx_used[i - 1] = 0;
    if (g_cur_ctx == ctx) {
        g_cur_ctx = NULL;
        g_cur_draw = NULL;
    }
    return ok();
}

static EGLSurface new_surface(int window, EGLint w, EGLint h)
{
    int i;

    for (i = 0; i < NSURF; i++) {
        if (!g_surf[i].used) {
            g_surf[i].used = 1;
            g_surf[i].window = window;
            g_surf[i].w = w;
            g_surf[i].h = h;
            g_err = EGL_SUCCESS;
            return (EGLSurface)(uintptr_t)(i + 1);
        }
    }
    fail(EGL_BAD_ALLOC);
    return NULL;
}

EXPORT EGLSurface eglCreateWindowSurface(EGLDisplay d, EGLConfig c,
                                         EGLNativeWindowType win, const EGLint *attr)
{
    if (d != DPY) {
        fail(EGL_BAD_DISPLAY);
        return NULL;
    }
    if (c != CFG) {
        fail(EGL_BAD_CONFIG);
        return NULL;
    }
    return new_surface(1, env_int("CCR_EGL_WIDTH", 800), env_int("CCR_EGL_HEIGHT", 480));
}

EXPORT EGLSurface eglCreatePbufferSurface(EGLDisplay d, EGLConfig c, const EGLint *attr)
{
    EGLint w = 1, h = 1;

    if (d != DPY) {
        fail(EGL_BAD_DISPLAY);
        return NULL;
    }
    for (; attr && *attr != EGL_NONE; attr += 2) {
        if (attr[0] == EGL_WIDTH) {
            w = attr[1];
        } else if (attr[0] == EGL_HEIGHT) {
            h = attr[1];
        }
    }
    __ccr_gles_log("eglCreatePbufferSurface %dx%d: pbuffers are not rendered off-screen", w, h);
    return new_surface(0, w, h);
}

EXPORT EGLSurface eglCreatePixmapSurface(EGLDisplay d, EGLConfig c,
                                         EGLNativePixmapType p, const EGLint *attr)
{
    fail(EGL_BAD_NATIVE_PIXMAP);
    return NULL;
}

EXPORT EGLSurface eglCreatePbufferFromClientBuffer(EGLDisplay d, EGLenum t,
                                                   EGLClientBuffer b, EGLConfig c,
                                                   const EGLint *attr)
{
    fail(EGL_BAD_PARAMETER);
    return NULL;
}

EXPORT EGLBoolean eglDestroySurface(EGLDisplay d, EGLSurface s)
{
    Surf *sf = surf_of(s);

    if (d != DPY) {
        return fail(EGL_BAD_DISPLAY);
    }
    if (!sf) {
        return fail(EGL_BAD_SURFACE);
    }
    sf->used = 0;
    if (g_cur_draw == s) {
        g_cur_draw = NULL;
    }
    return ok();
}

EXPORT EGLBoolean eglQuerySurface(EGLDisplay d, EGLSurface s, EGLint a, EGLint *v)
{
    Surf *sf = surf_of(s);

    if (d != DPY) {
        return fail(EGL_BAD_DISPLAY);
    }
    if (!sf) {
        return fail(EGL_BAD_SURFACE);
    }
    if (!v) {
        return fail(EGL_BAD_PARAMETER);
    }
    switch (a) {
    case EGL_WIDTH: *v = sf->w; break;
    case EGL_HEIGHT: *v = sf->h; break;
    case EGL_CONFIG_ID: *v = 1; break;
    case EGL_LARGEST_PBUFFER: *v = 0; break;
    case EGL_RENDER_BUFFER: *v = EGL_BACK_BUFFER; break;
    case EGL_SWAP_BEHAVIOR: *v = EGL_BUFFER_DESTROYED; break;
    case EGL_HORIZONTAL_RESOLUTION: case EGL_VERTICAL_RESOLUTION: *v = -1; break;
    case EGL_PIXEL_ASPECT_RATIO: *v = 10000; break;     /* 1.0 * EGL_DISPLAY_SCALING */
    default: return fail(EGL_BAD_ATTRIBUTE);
    }
    return ok();
}

EXPORT EGLBoolean eglSurfaceAttrib(EGLDisplay d, EGLSurface s, EGLint a, EGLint v)
{
    if (d != DPY) {
        return fail(EGL_BAD_DISPLAY);
    }
    if (!surf_of(s)) {
        return fail(EGL_BAD_SURFACE);
    }
    return ok();
}

EXPORT EGLBoolean eglBindAPI(EGLenum api)
{
    if (api != EGL_OPENGL_ES_API) {
        return fail(EGL_BAD_PARAMETER);
    }
    g_api = api;
    return ok();
}
EXPORT EGLenum eglQueryAPI(void)
{
    return g_api;
}

EXPORT EGLBoolean eglMakeCurrent(EGLDisplay d, EGLSurface draw, EGLSurface read,
                                 EGLContext ctx)
{
    Surf *sf = draw ? surf_of(draw) : NULL;

    if (d != DPY) {
        return fail(EGL_BAD_DISPLAY);
    }
    if (draw && !sf) {
        return fail(EGL_BAD_SURFACE);
    }
    g_cur_ctx = ctx;
    g_cur_draw = ctx ? draw : NULL;
    if (ctx && sf && sf->window) {
        __ccr_gles_exec(GLH_INIT, (uint32_t[]){ (uint32_t)sf->w, (uint32_t)sf->h }, 2);
    }
    return ok();
}

EXPORT EGLContext eglGetCurrentContext(void) { return g_cur_ctx; }
EXPORT EGLSurface eglGetCurrentSurface(EGLint which) { return g_cur_draw; }
EXPORT EGLDisplay eglGetCurrentDisplay(void) { return g_cur_ctx ? DPY : NULL; }

EXPORT EGLBoolean eglQueryContext(EGLDisplay d, EGLContext c, EGLint a, EGLint *v)
{
    if (!v) {
        return fail(EGL_BAD_PARAMETER);
    }
    switch (a) {
    case EGL_CONFIG_ID: *v = 1; break;
    case EGL_CONTEXT_CLIENT_TYPE: *v = EGL_OPENGL_ES_API; break;
    case EGL_CONTEXT_CLIENT_VERSION: *v = 2; break;
    case EGL_RENDER_BUFFER: *v = EGL_BACK_BUFFER; break;
    default: return fail(EGL_BAD_ATTRIBUTE);
    }
    return ok();
}

EXPORT EGLBoolean eglSwapInterval(EGLDisplay d, EGLint i)
{
    return d == DPY ? ok() : fail(EGL_BAD_DISPLAY);
}

EXPORT EGLBoolean eglSwapBuffers(EGLDisplay d, EGLSurface s)
{
    Surf *sf = surf_of(s);

    if (d != DPY) {
        return fail(EGL_BAD_DISPLAY);
    }
    if (!sf) {
        return fail(EGL_BAD_SURFACE);
    }
    if (g_cur_ctx && sf->window) {
        __ccr_gles_exec(GLH_SNAPSHOT, NULL, 0);
    }
    if (g_swap_ms < 0) {
        g_swap_ms = env_int("CCR_EGL_SWAP_MS", 16);
    }
    if (g_swap_ms > 0) {
        usleep((unsigned)g_swap_ms * 1000u);    /* stand-in for vsync */
    }
    return ok();
}

EXPORT EGLBoolean eglCopyBuffers(EGLDisplay d, EGLSurface s, EGLNativePixmapType p)
{
    return fail(EGL_BAD_NATIVE_PIXMAP);
}
EXPORT EGLBoolean eglBindTexImage(EGLDisplay d, EGLSurface s, EGLint b)
{
    return fail(EGL_BAD_SURFACE);
}
EXPORT EGLBoolean eglReleaseTexImage(EGLDisplay d, EGLSurface s, EGLint b)
{
    return fail(EGL_BAD_SURFACE);
}
EXPORT EGLBoolean eglWaitGL(void) { return ok(); }
EXPORT EGLBoolean eglWaitNative(EGLint e) { return ok(); }
EXPORT EGLBoolean eglWaitClient(void) { return ok(); }
EXPORT EGLBoolean eglReleaseThread(void)
{
    g_cur_ctx = NULL;
    g_cur_draw = NULL;
    return ok();
}

typedef void (*FnPtr)(void);
EXPORT FnPtr eglGetProcAddress(const char *name)
{
    if (!name) {
        return NULL;
    }
    if (!strncmp(name, "gl", 2)) {
        FnPtr f = (FnPtr)__ccr_gles_lookup(name);

        if (!f) {
            __ccr_gles_log("eglGetProcAddress(%s): not available", name);
        }
        return f;
    }
    if (!strncmp(name, "egl", 3)) {
        __ccr_gles_log("eglGetProcAddress(%s): egl extension not available", name);
    }
    return NULL;
}
