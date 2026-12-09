/*
 * libEGL.so.1 PASS-THROUGH WRAPPER for the emulated CCR head unit.
 *
 * The vendor libEGL.so.1 must keep running: it creates the io-winmgr window
 * (via libKD/libiow) that makes the guest bring up the display.  This library
 * has the same SONAME and exports every egl* symbol of the vendor library; the
 * original library is installed next to it under the file name libEGLv.so.1
 * with a patched SONAME (see patch_vendor_egl.py) and is dlopen()ed lazily.
 * Every egl* call is forwarded to the vendor function (dlsym, cached), with
 * these additions that connect the process to the ccr-gles host renderer:
 *
 *  - eglCreateWindowSurface: after the vendor call succeeds, query the surface
 *    size (vendor eglQuerySurface, fallback 800x480) and send GLH_INIT(w,h) so
 *    the host's per-client default framebuffer matches (only when the size
 *    changed since the last INIT of this process).
 *  - eglSwapBuffers: after the vendor call returns, send GLH_SNAPSHOT (latch
 *    this process's frame) for window surfaces.
 *  - eglGetProcAddress("gl*"): our libGLESv2's function (never the vendor GL);
 *    NULL for names we do not provide (e.g. program-binary extensions).
 *    Other names are forwarded.
 *  - the vendor's exported data symbols _gles1_fntbl/_gles1_cm_fntbl/
 *    _gles2_fntbl/_vg_fntbl (imported by the vendor libGLESv1_CM/libGLESv1_CL/
 *    libOpenVG) are exported here too and synced from the vendor copy.
 *
 * The wrapper is NOT linked against libGLESv2: the transport entry points
 * (__ccr_gles_exec/__ccr_gles_lookup) are found at run time via
 * dlsym(RTLD_DEFAULT), so processes that never load libGLESv2 (e.g. the ones
 * that only query configs) never send anything to the device.
 *
 * Internal vendor symbols (__khr*, __egl*, _egl_fntbl, ...) are deliberately NOT
 * exported: the vendor library references them only itself and must bind them to
 * its own copy.  Public egl* functions are never called through the PLT by the
 * vendor library (checked on its relocation table), so there is no recursion.
 */
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../gles_wire.h"

#define EXPORT __attribute__((visibility("default")))
typedef int32_t EGLint;
typedef uint32_t EGLBoolean, EGLenum;
typedef void *EGLDisplay, *EGLConfig, *EGLSurface, *EGLContext, *EGLNativeDisplayType,
    *EGLNativeWindowType, *EGLNativePixmapType, *EGLClientBuffer;
typedef void (*FnPtr)(void);

#define EGL_FALSE 0
#define EGL_NOT_INITIALIZED 0x3001
#define EGL_HEIGHT 0x3056
#define EGL_WIDTH 0x3057

/* The renamed vendor copy (SONAME patched by patch_vendor_egl.py). */
#define VENDOR_FILE "libEGLv.so.1"

/* ------------------------------------------------------------------ debug log */
static void dlog(const char *fmt, ...)
{
    static int mode = -1;       /* 0 off, 1 stderr, 2 file */
    static const char *path;
    char buf[256];
    va_list ap;
    int n;
    FILE *f;

    if (mode < 0) {
        const char *e = getenv("CCR_GLES_DEBUG");
        mode = !e || !*e ? 0 : (e[0] == '1' && !e[1]) ? 1 : 2;
        path = e;
    }
    if (!mode) {
        return;
    }
    n = snprintf(buf, sizeof(buf), "libEGL(wrap) pid %d: ", (int)getpid());
    va_start(ap, fmt);
    vsnprintf(buf + n, sizeof(buf) - n - 2, fmt, ap);
    va_end(ap);
    strcat(buf, "\n");
    if (mode == 1) {
        fputs(buf, stderr);
    } else if ((f = fopen(path, "a"))) {
        fputs(buf, f);
        fclose(f);
    }
}

/* ------------------------------------------------------------------ vendor lib */
static void *g_vh;
static pthread_once_t g_vonce = PTHREAD_ONCE_INIT;

static void try_open(const char *path)
{
    if (!g_vh) {
        g_vh = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        dlog("dlopen(%s) -> %p%s%s", path, g_vh, g_vh ? "" : " : ", g_vh ? "" : dlerror());
    }
}

static void vendor_open(void)
{
    Dl_info di;
    char path[256];
    const char *slash;

    /* 1. sibling of this wrapper (dladdr gives the path the loader used) */
    if (dladdr((void *)&vendor_open, &di) && di.dli_fname &&
        (slash = strrchr(di.dli_fname, '/'))) {
        snprintf(path, sizeof(path), "%.*s/" VENDOR_FILE, (int)(slash - di.dli_fname),
                 di.dli_fname);
        try_open(path);
    }
    /* 2. library search path (LD_LIBRARY_PATH / default) */
    try_open(VENDOR_FILE);
    /* 3. well-known locations */
    try_open("/fs/mp/usr/lib/" VENDOR_FILE);
    try_open("/mp/usr/lib/" VENDOR_FILE);
    try_open("/usr/lib/" VENDOR_FILE);
    if (!g_vh) {
        dlog("FATAL: vendor " VENDOR_FILE " not found, all egl calls fail");
    }
}

static void *vsym(const char *name)
{
    void *p = NULL;

    pthread_once(&g_vonce, vendor_open);
    if (g_vh) {
        p = dlsym(g_vh, name);
    }
    if (!p) {
        dlog("vendor symbol %s not available", name);
    }
    return p;
}

/* Vendor data symbols imported by the vendor GLES1/VG libraries. */
EXPORT void *_gles1_fntbl;
EXPORT void *_gles1_cm_fntbl;
EXPORT void *_gles2_fntbl;
EXPORT void *_vg_fntbl;

static void sync_tbl(void *vendor_sym, void **mine)
{
    void **v = vendor_sym;

    /* If the vendor library bound its own references to our exported variable
     * (global scope first), v == its own unused copy and stays NULL: never copy
     * a NULL over a value. */
    if (v && v != mine && *v) {
        *mine = *v;
    }
}
static void sync_fntbls(void)
{
    static void *s[4];
    static int done;

    if (!g_vh) {
        return;
    }
    if (!done) {
        s[0] = dlsym(g_vh, "_gles1_fntbl");
        s[1] = dlsym(g_vh, "_gles1_cm_fntbl");
        s[2] = dlsym(g_vh, "_gles2_fntbl");
        s[3] = dlsym(g_vh, "_vg_fntbl");
        done = 1;
    }
    sync_tbl(s[0], &_gles1_fntbl);
    sync_tbl(s[1], &_gles1_cm_fntbl);
    sync_tbl(s[2], &_gles2_fntbl);
    sync_tbl(s[3], &_vg_fntbl);
}

/* ------------------------------------------------------------------ ccr-gles transport (via libGLESv2) */
typedef uint32_t (*ExecFn)(uint32_t, const uint32_t *, unsigned);
typedef void *(*LookupFn)(const char *);

static ExecFn g_exec;
static LookupFn g_lookup;
static int g_gl_tried;

static void gl_resolve(void)
{
    void *h;

    if (g_gl_tried) {
        return;
    }
    g_exec = (ExecFn)dlsym(RTLD_DEFAULT, "__ccr_gles_exec");
    g_lookup = (LookupFn)dlsym(RTLD_DEFAULT, "__ccr_gles_lookup");
    if (g_exec && g_lookup) {
        g_gl_tried = 1;
        return;
    }
    /* Already loaded but not in the global scope? */
    h = dlopen("libGLESv2.so.1", RTLD_NOW | RTLD_NOLOAD);
    if (h) {
        g_exec = (ExecFn)dlsym(h, "__ccr_gles_exec");
        g_lookup = (LookupFn)dlsym(h, "__ccr_gles_lookup");
    }
    g_gl_tried = g_exec && g_lookup;     /* retry later otherwise */
}

/* eglGetProcAddress("gl*"): may load libGLESv2 (we are being asked for GL). */
static void *gl_lookup_load(const char *name)
{
    void *h;

    gl_resolve();
    if (!g_lookup && (h = dlopen("libGLESv2.so.1", RTLD_NOW))) {
        g_exec = (ExecFn)dlsym(h, "__ccr_gles_exec");
        g_lookup = (LookupFn)dlsym(h, "__ccr_gles_lookup");
    }
    return g_lookup ? g_lookup(name) : NULL;
}

static void host_op(uint32_t op, const uint32_t *a, unsigned n)
{
    gl_resolve();
    if (g_exec) {
        g_exec(op, a, n);
    }
}

/* window surfaces created in this process */
#define MAXWIN 16
static EGLSurface g_win[MAXWIN];
static EGLint g_inited_w, g_inited_h;
static int g_swap_ms = -1;

static int is_win(EGLSurface s)
{
    int i;

    for (i = 0; i < MAXWIN; i++) {
        if (g_win[i] == s) {
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ plain forwarders */
#define FWD(ret, fail, name, params, call)                                    \
    EXPORT ret name params                                                    \
    {                                                                         \
        static ret(*f) params;                                                \
        if (!f) {                                                             \
            f = (ret(*) params)vsym(#name);                                   \
        }                                                                     \
        return f ? f call : (ret)(fail);                                      \
    }

FWD(EGLint, EGL_NOT_INITIALIZED, eglGetError, (void), ())
FWD(EGLBoolean, 0, eglTerminate, (EGLDisplay d), (d))
FWD(const char *, 0, eglQueryString, (EGLDisplay d, EGLint n), (d, n))
FWD(EGLBoolean, 0, eglGetConfigs, (EGLDisplay d, EGLConfig *c, EGLint s, EGLint *n),
    (d, c, s, n))
FWD(EGLBoolean, 0, eglChooseConfig,
    (EGLDisplay d, const EGLint *a, EGLConfig *c, EGLint s, EGLint *n), (d, a, c, s, n))
FWD(EGLBoolean, 0, eglGetConfigAttrib, (EGLDisplay d, EGLConfig c, EGLint a, EGLint *v),
    (d, c, a, v))
FWD(EGLSurface, 0, eglCreatePbufferSurface, (EGLDisplay d, EGLConfig c, const EGLint *a),
    (d, c, a))
FWD(EGLSurface, 0, eglCreatePixmapSurface,
    (EGLDisplay d, EGLConfig c, EGLNativePixmapType p, const EGLint *a), (d, c, p, a))
FWD(EGLSurface, 0, eglCreatePbufferFromClientBuffer,
    (EGLDisplay d, EGLenum t, EGLClientBuffer b, EGLConfig c, const EGLint *a),
    (d, t, b, c, a))
FWD(EGLBoolean, 0, eglQuerySurface, (EGLDisplay d, EGLSurface s, EGLint a, EGLint *v),
    (d, s, a, v))
FWD(EGLBoolean, 0, eglSurfaceAttrib, (EGLDisplay d, EGLSurface s, EGLint a, EGLint v),
    (d, s, a, v))
FWD(EGLBoolean, 0, eglBindTexImage, (EGLDisplay d, EGLSurface s, EGLint b), (d, s, b))
FWD(EGLBoolean, 0, eglReleaseTexImage, (EGLDisplay d, EGLSurface s, EGLint b), (d, s, b))
FWD(EGLBoolean, 0, eglSwapInterval, (EGLDisplay d, EGLint i), (d, i))
FWD(EGLBoolean, 0, eglCopyBuffers, (EGLDisplay d, EGLSurface s, EGLNativePixmapType p),
    (d, s, p))
FWD(EGLContext, 0, eglCreateContext,
    (EGLDisplay d, EGLConfig c, EGLContext sh, const EGLint *a), (d, c, sh, a))
FWD(EGLBoolean, 0, eglDestroyContext, (EGLDisplay d, EGLContext c), (d, c))
FWD(EGLBoolean, 0, eglQueryContext, (EGLDisplay d, EGLContext c, EGLint a, EGLint *v),
    (d, c, a, v))
FWD(EGLBoolean, 0, eglBindAPI, (EGLenum api), (api))
FWD(EGLenum, 0, eglQueryAPI, (void), ())
FWD(EGLContext, 0, eglGetCurrentContext, (void), ())
FWD(EGLSurface, 0, eglGetCurrentSurface, (EGLint w), (w))
FWD(EGLDisplay, 0, eglGetCurrentDisplay, (void), ())
FWD(EGLBoolean, 0, eglWaitGL, (void), ())
FWD(EGLBoolean, 0, eglWaitNative, (EGLint e), (e))
FWD(EGLBoolean, 0, eglWaitClient, (void), ())
FWD(EGLBoolean, 0, eglReleaseThread, (void), ())

/* forwarders that also refresh the exported fntbl variables */
#define FWD_SYNC(ret, fail, name, params, call)                               \
    EXPORT ret name params                                                    \
    {                                                                         \
        static ret(*f) params;                                                \
        ret r;                                                                \
        if (!f) {                                                             \
            f = (ret(*) params)vsym(#name);                                   \
        }                                                                     \
        r = f ? f call : (ret)(fail);                                         \
        sync_fntbls();                                                        \
        return r;                                                             \
    }
FWD_SYNC(EGLDisplay, 0, eglGetDisplay, (EGLNativeDisplayType d), (d))
FWD_SYNC(EGLBoolean, 0, eglInitialize, (EGLDisplay d, EGLint *maj, EGLint *min), (d, maj, min))
FWD_SYNC(EGLBoolean, 0, eglMakeCurrent,
         (EGLDisplay d, EGLSurface dr, EGLSurface rd, EGLContext c), (d, dr, rd, c))

/* ------------------------------------------------------------------ with host hooks */
EXPORT EGLSurface eglCreateWindowSurface(EGLDisplay d, EGLConfig c, EGLNativeWindowType w,
                                         const EGLint *a)
{
    static EGLSurface (*f)(EGLDisplay, EGLConfig, EGLNativeWindowType, const EGLint *);
    EGLSurface s;
    EGLint sw = 0, sh = 0;
    int i;

    if (!f) {
        f = (void *)vsym("eglCreateWindowSurface");
    }
    s = f ? f(d, c, w, a) : NULL;
    if (!s) {
        return s;
    }
    for (i = 0; i < MAXWIN; i++) {
        if (!g_win[i]) {
            g_win[i] = s;
            break;
        }
    }
    if (eglQuerySurface(d, s, EGL_WIDTH, &sw) != EGL_FALSE &&
        eglQuerySurface(d, s, EGL_HEIGHT, &sh) != EGL_FALSE && sw > 0 && sh > 0) {
        /* vendor size */
    } else {
        sw = 800;
        sh = 480;
    }
    dlog("window surface %p %dx%d", s, sw, sh);
    if (sw != g_inited_w || sh != g_inited_h) {
        g_inited_w = sw;
        g_inited_h = sh;
        host_op(GLH_INIT, (uint32_t[]){ (uint32_t)sw, (uint32_t)sh }, 2);
    }
    return s;
}

EXPORT EGLBoolean eglDestroySurface(EGLDisplay d, EGLSurface s)
{
    static EGLBoolean (*f)(EGLDisplay, EGLSurface);
    int i;

    for (i = 0; i < MAXWIN; i++) {
        if (g_win[i] == s) {
            g_win[i] = NULL;
        }
    }
    if (!f) {
        f = (void *)vsym("eglDestroySurface");
    }
    return f ? f(d, s) : EGL_FALSE;
}

EXPORT EGLBoolean eglSwapBuffers(EGLDisplay d, EGLSurface s)
{
    static EGLBoolean (*f)(EGLDisplay, EGLSurface);
    EGLBoolean r;

    if (!f) {
        f = (void *)vsym("eglSwapBuffers");
    }
    r = f ? f(d, s) : EGL_FALSE;
    if (is_win(s)) {
        host_op(GLH_SNAPSHOT, NULL, 0);
    }
    if (g_swap_ms < 0) {
        const char *e = getenv("CCR_EGL_SWAP_MS");
        g_swap_ms = e && *e ? atoi(e) : 0;
    }
    if (g_swap_ms > 0) {
        usleep((unsigned)g_swap_ms * 1000u);
    }
    return r;
}

EXPORT FnPtr eglGetProcAddress(const char *name)
{
    static FnPtr (*f)(const char *);
    FnPtr p;

    if (!name) {
        return NULL;
    }
    if (name[0] == 'g' && name[1] == 'l') {
        /* never hand out vendor GL; program-binary extensions are not offered */
        if (strstr(name, "Binary")) {
            return NULL;
        }
        p = (FnPtr)gl_lookup_load(name);
        if (!p) {
            dlog("eglGetProcAddress(%s): not available", name);
        }
        return p;
    }
    if (!f) {
        f = (FnPtr(*)(const char *))vsym("eglGetProcAddress");
    }
    p = f ? f(name) : NULL;
    sync_fntbls();
    return p;
}
