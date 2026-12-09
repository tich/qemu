/*
 * libGLESv2.so.1 replacement for the emulated CCR head unit.
 *
 * Every GL call is marshalled exactly like hw/ccr/gles/gles_hook.c (the
 * PC-level HLE) does, but in guest code: arguments + blobs are placed in a
 * physically contiguous command buffer and submitted to the ccr-gles MMIO
 * device (see ../gles_dev.h), which executes them synchronously on the host
 * renderer (gles_host.c).  Query functions are answered locally.
 *
 * Self-contained: needs only libc.  Also exports a few internal helpers
 * (__ccr_gles_*) used by our libEGL.so.1.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/neutrino.h>

#include "../gles_wire.h"
#include "../gles_dev.h"
#include "ccr_gles_guest.h"

#define EXPORT CCR_EXPORT
typedef uint32_t GLenum, GLuint, GLbitfield;
typedef int32_t GLint, GLsizei;
typedef uint8_t GLboolean, GLubyte;
typedef float GLfloat;
typedef int32_t GLintptr;
typedef int32_t GLsizeiptr;
typedef char GLchar;

/* GL constants used locally */
#define GL_INVALID_ENUM       0x0500
#define GL_INVALID_VALUE      0x0501
#define GL_INVALID_OPERATION  0x0502
#define GL_OUT_OF_MEMORY      0x0505
#define GL_VENDOR             0x1F00
#define GL_RENDERER           0x1F01
#define GL_VERSION            0x1F02
#define GL_EXTENSIONS         0x1F03
#define GL_SHADING_LANGUAGE_VERSION 0x8B8C
#define GL_ARRAY_BUFFER       0x8892
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#define GL_FRAMEBUFFER        0x8D40
#define GL_RENDERBUFFER       0x8D41

/* ------------------------------------------------------------------ */
/* debug facility                                                      */
/* ------------------------------------------------------------------ */
static int dbg_state = -1;      /* -1 unknown, 0 off, 1 on */
static int dbg_fd = 2;

int __ccr_gles_debug_enabled(void)
{
    if (dbg_state < 0) {
        const char *e = getenv("CCR_GLES_DEBUG");

        dbg_state = 0;
        if (e && *e && *e != '0') {
            dbg_state = 1;
            if (*e == '/') {
                int fd = open(e, O_WRONLY | O_CREAT | O_APPEND, 0666);

                if (fd >= 0) {
                    dbg_fd = fd;
                }
            }
        }
    }
    return dbg_state;
}

void __ccr_gles_log(const char *fmt, ...)
{
    char b[256];
    va_list ap;
    int n;

    if (!__ccr_gles_debug_enabled()) {
        return;
    }
    n = snprintf(b, sizeof(b), "[ccr-gles %d] ", (int)getpid());
    va_start(ap, fmt);
    n += vsnprintf(b + n, sizeof(b) - n, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(b) - 2) {
        n = sizeof(b) - 2;
    }
    b[n++] = '\n';
    write(dbg_fd, b, n);
}

/* log once per call site */
#define LOG_ONCE(...) do { static int _once; if (!_once) { _once = 1; \
        __ccr_gles_log(__VA_ARGS__); } } while (0)
#define UNIMPL() LOG_ONCE("unimplemented: %s (ignored)", __func__)

/* ------------------------------------------------------------------ */
/* transport                                                           */
/* ------------------------------------------------------------------ */
#define HDR_SIZE 96u            /* >= sizeof(GlhDevCmd) (84), 16-aligned */

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_tr_state;          /* 0 uninit, 1 ready, -1 failed */
static uint8_t *g_buf;
static size_t g_buflen;
static uint32_t g_phys;
static volatile uint32_t *g_regs;
static uint32_t g_pid;
static uint32_t g_err;          /* locally generated GL error (first wins) */
static uint32_t g_ncalls;       /* number of commands submitted */

static void set_err(uint32_t e)
{
    if (!g_err) {
        g_err = e;
    }
}

static int tr_init(void)
{
    static const size_t sizes[] = { 16u << 20, 4u << 20, 1u << 20, 256u << 10 };
    unsigned i;
    void *regs;

    g_pid = (uint32_t)getpid();
    regs = mmap_device_memory(NULL, CCR_GLES_MMIO_SIZE,
                              PROT_READ | PROT_WRITE | PROT_NOCACHE, 0,
                              CCR_GLES_MMIO_BASE);
    if (regs == MAP_FAILED) {
        __ccr_gles_log("mmap_device_memory(0x%x) failed: errno %d",
                       CCR_GLES_MMIO_BASE, errno);
        return -1;
    }
    g_regs = (volatile uint32_t *)regs;
    if (g_regs[CCR_GLES_REG_ID / 4] != CCR_GLES_ID_VALUE) {
        __ccr_gles_log("ccr-gles device ID mismatch: 0x%x", g_regs[CCR_GLES_REG_ID / 4]);
        return -1;
    }
    for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        size_t len = sizes[i];
        off64_t off = 0;
        size_t contig = 0;
        void *p = mmap64(NULL, len, PROT_READ | PROT_WRITE | PROT_NOCACHE,
                         MAP_PRIVATE | MAP_ANON | MAP_PHYS, NOFD, 0);

        if (p == MAP_FAILED) {
            continue;
        }
        if (mem_offset64(p, NOFD, len, &off, &contig) != 0 || contig < len ||
            off + len > 0xffffffffull) {
            munmap(p, len);
            continue;
        }
        g_buf = p;
        g_buflen = len;
        g_phys = (uint32_t)off;
        memset(g_buf, 0, HDR_SIZE);
        __ccr_gles_log("cmd buffer %u KiB at phys 0x%x, device v%u",
                       (unsigned)(len >> 10), g_phys,
                       g_regs[CCR_GLES_REG_VERSION / 4]);
        return 0;
    }
    __ccr_gles_log("cannot allocate contiguous command buffer");
    return -1;
}

/* Takes the transport lock; 0 = ok (lock held), -1 = no device (not held). */
static int tr_lock(void)
{
    pthread_mutex_lock(&g_mu);
    if (!g_tr_state) {
        g_tr_state = tr_init() == 0 ? 1 : -1;
    }
    if (g_tr_state < 0) {
        pthread_mutex_unlock(&g_mu);
        return -1;
    }
    return 0;
}

static void tr_unlock(void)
{
    pthread_mutex_unlock(&g_mu);
}

static uint8_t *tr_in(void)
{
    return g_buf + HDR_SIZE;
}

/* bytes available for in blob + out blob (+16 for alignment) */
static size_t tr_avail(void)
{
    return g_buflen - HDR_SIZE - 16;
}

/* usable blob capacity, initialising the transport if needed (0 = no device) */
static size_t tr_avail_unlocked(void)
{
    size_t r = 0;

    if (!tr_lock()) {
        r = tr_avail();
        tr_unlock();
    }
    return r;
}

static uint8_t *tr_out(size_t in_len)
{
    return g_buf + HDR_SIZE + ((in_len + 15) & ~(size_t)15);
}

/* Run the command with the in blob already at tr_in().  Lock must be held. */
static uint32_t tr_run(uint32_t op, const uint32_t *args, unsigned nargs,
                       size_t in_len, size_t out_cap)
{
    volatile GlhDevCmd *c = (volatile GlhDevCmd *)g_buf;
    unsigned i;

    c->op = op;
    c->nargs = nargs;
    for (i = 0; i < GLH_MAX_ARGS; i++) {
        c->args[i] = i < nargs ? args[i] : 0;
    }
    c->in_off = HDR_SIZE;
    c->in_len = in_len;
    c->out_off = HDR_SIZE + (uint32_t)((in_len + 15) & ~(size_t)15);
    c->out_cap = out_cap;
    c->ret = 0;
    c->status = 0xffffffffu;
    c->client = g_pid;
    __sync_synchronize();
#ifdef CCR_GLES_TEST_HOOK
    CCR_GLES_TEST_HOOK(g_phys);                      /* host-side unit test */
#else
    g_regs[CCR_GLES_REG_CMD_ADDR / 4] = g_phys;     /* executes synchronously */
#endif
    __sync_synchronize();
    g_ncalls++;
    if (c->status != CCR_GLES_ST_OK) {
        __ccr_gles_log("op %u failed: status %u", op, c->status);
    }
    return c->ret;
}

/* Blob-less call */
static uint32_t X(uint32_t op, const uint32_t *a, unsigned n)
{
    uint32_t r;

    if (tr_lock()) {
        return 0;
    }
    r = tr_run(op, a, n, 0, 0);
    tr_unlock();
    return r;
}
#define XA(op, ...) X(op, (const uint32_t[]){ __VA_ARGS__ }, \
        sizeof((uint32_t[]){ __VA_ARGS__ }) / 4)
#define X0(op) X(op, NULL, 0)

/* Call with an input blob copied from guest memory */
static uint32_t XIN(uint32_t op, const uint32_t *a, unsigned n, const void *in,
                    size_t len)
{
    uint32_t r;

    if (tr_lock()) {
        return 0;
    }
    if (len > tr_avail()) {
        tr_unlock();
        set_err(GL_OUT_OF_MEMORY);
        __ccr_gles_log("blob of %u bytes exceeds command buffer", (unsigned)len);
        return 0;
    }
    if (len) {
        memcpy(tr_in(), in, len);
    }
    r = tr_run(op, a, n, len, 0);
    tr_unlock();
    return r;
}

/* exported for libEGL */
EXPORT uint32_t __ccr_gles_exec(uint32_t op, const uint32_t *args, unsigned nargs)
{
    return X(op, args, nargs);
}

EXPORT uint32_t __ccr_gles_ncalls(void)
{
    return g_ncalls;
}

static inline uint32_t fbits(float f)
{
    uint32_t u;

    memcpy(&u, &f, 4);
    return u;
}

/* ------------------------------------------------------------------ */
/* front-end state (port of gh_* in gles_hook.c)                       */
/* ------------------------------------------------------------------ */
typedef struct {
    int enabled, client;
    uint32_t size, type, norm, stride;
    const uint8_t *ptr;
    uint32_t offset;            /* VBO offset (for glGetVertexAttribPointerv) */
} GhAttr;

#define MAX_ATTRS 16
static GhAttr gh_attr[MAX_ATTRS];
static uint32_t gh_array_buf, gh_elem_buf;
static uint32_t gh_unpack_align = 4, gh_pack_align = 4;
static uint32_t gh_fbo, gh_rbo, gh_prog, gh_active_tex = 0x84C0;
static uint32_t gh_tex2d[32];
static int32_t gh_viewport[4], gh_scissor[4];

static uint32_t gh_type_size(uint32_t type)
{
    switch (type) {
    case 0x1400: case 0x1401: return 1;
    case 0x1402: case 0x1403: return 2;
    default: return 4;
    }
}

static uint32_t gh_bytes_per_pixel(uint32_t fmt, uint32_t type)
{
    if (type == 0x8363 || type == 0x8033 || type == 0x8034) {
        return 2;
    }
    switch (fmt) {
    case 0x1908: return 4;      /* RGBA */
    case 0x1907: return 3;      /* RGB */
    case 0x190a: return 2;      /* LUMINANCE_ALPHA */
    default: return 1;          /* LUMINANCE, ALPHA */
    }
}

static uint32_t gh_row_bytes(uint32_t w, uint32_t fmt, uint32_t type,
                             uint32_t align)
{
    uint32_t row = w * gh_bytes_per_pixel(fmt, type);

    if (align < 1 || align > 8) {
        align = 4;
    }
    return (row + align - 1) & ~(align - 1);
}

#define MAX_BLOB (64u << 20)

/* ------------------------------------------------------------------ */
/* simple state calls                                                  */
/* ------------------------------------------------------------------ */
EXPORT void glActiveTexture(GLenum t)
{
    gh_active_tex = t;
    XA(GLH_ACTIVE_TEXTURE, t);
}
EXPORT void glAttachShader(GLuint p, GLuint s) { XA(GLH_ATTACH_SHADER, p, s); }
EXPORT void glBindFramebuffer(GLenum t, GLuint n) { gh_fbo = n; XA(GLH_BIND_FRAMEBUFFER, t, n); }
EXPORT void glBindRenderbuffer(GLenum t, GLuint n) { gh_rbo = n; XA(GLH_BIND_RENDERBUFFER, t, n); }
EXPORT void glBindTexture(GLenum t, GLuint n)
{
    if (t == 0x0DE1 && gh_active_tex >= 0x84C0 && gh_active_tex < 0x84C0 + 32) {
        gh_tex2d[gh_active_tex - 0x84C0] = n;
    }
    XA(GLH_BIND_TEXTURE, t, n);
}
EXPORT void glBindBuffer(GLenum t, GLuint n)
{
    if (t == GL_ARRAY_BUFFER) {
        gh_array_buf = n;
    } else if (t == GL_ELEMENT_ARRAY_BUFFER) {
        gh_elem_buf = n;
    }
    XA(GLH_BIND_BUFFER, t, n);
}
EXPORT void glBlendFunc(GLenum s, GLenum d) { XA(GLH_BLEND_FUNC, s, d); }
EXPORT void glBlendFuncSeparate(GLenum a, GLenum b, GLenum c, GLenum d)
{
    XA(GLH_BLEND_FUNC_SEPARATE, a, b, c, d);
}
EXPORT GLenum glCheckFramebufferStatus(GLenum t) { return XA(GLH_CHECK_FRAMEBUFFER_STATUS, t); }
EXPORT void glClear(GLbitfield m) { XA(GLH_CLEAR, m); }
EXPORT void glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    XA(GLH_CLEAR_COLOR, fbits(r), fbits(g), fbits(b), fbits(a));
}
EXPORT void glCompileShader(GLuint s) { XA(GLH_COMPILE_SHADER, s); }
EXPORT GLuint glCreateProgram(void) { return XA(GLH_CREATE_PROGRAM, 0); }
EXPORT GLuint glCreateShader(GLenum t) { return XA(GLH_CREATE_SHADER, t); }
EXPORT void glDeleteProgram(GLuint p) { XA(GLH_DELETE_PROGRAM, p); }
EXPORT void glDeleteShader(GLuint s) { XA(GLH_DELETE_SHADER, s); }
EXPORT void glDepthFunc(GLenum f) { XA(GLH_DEPTH_FUNC, f); }
EXPORT void glDisable(GLenum c) { XA(GLH_DISABLE, c); }
EXPORT void glEnable(GLenum c) { XA(GLH_ENABLE, c); }
EXPORT void glDisableVertexAttribArray(GLuint i)
{
    if (i < MAX_ATTRS) {
        gh_attr[i].enabled = 0;
    }
    XA(GLH_DISABLE_ATTRIB, i);
}
EXPORT void glEnableVertexAttribArray(GLuint i)
{
    if (i < MAX_ATTRS) {
        gh_attr[i].enabled = 1;
    }
    XA(GLH_ENABLE_ATTRIB, i);
}
EXPORT void glFramebufferRenderbuffer(GLenum t, GLenum a, GLenum rt, GLuint rb)
{
    XA(GLH_FRAMEBUFFER_RENDERBUFFER, t, a, rt, rb);
}
EXPORT void glFramebufferTexture2D(GLenum t, GLenum a, GLenum tt, GLuint tex, GLint l)
{
    XA(GLH_FRAMEBUFFER_TEXTURE2D, t, a, tt, tex, l);
}
EXPORT void glLineWidth(GLfloat w) { XA(GLH_LINE_WIDTH, fbits(w)); }
EXPORT void glLinkProgram(GLuint p) { XA(GLH_LINK_PROGRAM, p); }
EXPORT void glPixelStorei(GLenum n, GLint v)
{
    if (n == 0x0cf5) {
        gh_unpack_align = v;
    } else if (n == 0x0d05) {
        gh_pack_align = v;
    }
    XA(GLH_PIXEL_STORE, n, v);
}
EXPORT void glRenderbufferStorage(GLenum t, GLenum f, GLsizei w, GLsizei h)
{
    XA(GLH_RENDERBUFFER_STORAGE, t, f, w, h);
}
EXPORT void glScissor(GLint x, GLint y, GLsizei w, GLsizei h)
{
    gh_scissor[0] = x; gh_scissor[1] = y; gh_scissor[2] = w; gh_scissor[3] = h;
    XA(GLH_SCISSOR, x, y, w, h);
}
EXPORT void glViewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
    gh_viewport[0] = x; gh_viewport[1] = y; gh_viewport[2] = w; gh_viewport[3] = h;
    XA(GLH_VIEWPORT, x, y, w, h);
}
EXPORT void glTexParameteri(GLenum t, GLenum p, GLint v) { XA(GLH_TEX_PARAMETERI, t, p, v); }
EXPORT void glUseProgram(GLuint p) { gh_prog = p; XA(GLH_USE_PROGRAM, p); }

/* ---- glGen / glDelete (names out / names in) ---- */
static void gen_names(uint32_t op, GLsizei n, GLuint *names)
{
    uint32_t a[1] = { (uint32_t)n };
    uint32_t i;

    if (n <= 0 || !names) {
        return;
    }
    if (tr_lock()) {
        return;
    }
    if ((size_t)n * 4 > tr_avail() || n > 4096) {
        tr_unlock();
        set_err(GL_OUT_OF_MEMORY);
        return;
    }
    tr_run(op, a, 1, 0, (size_t)n * 4);
    for (i = 0; i < (uint32_t)n; i++) {
        memcpy(&names[i], tr_out(0) + 4 * i, 4);
    }
    tr_unlock();
}

static void del_names(uint32_t op, GLsizei n, const GLuint *names)
{
    uint32_t a[1] = { (uint32_t)n };

    if (n <= 0 || n > 4096 || !names) {
        return;
    }
    XIN(op, a, 1, names, (size_t)n * 4);
}

EXPORT void glGenBuffers(GLsizei n, GLuint *b) { gen_names(GLH_GEN_BUFFERS, n, b); }
EXPORT void glGenFramebuffers(GLsizei n, GLuint *b) { gen_names(GLH_GEN_FRAMEBUFFERS, n, b); }
EXPORT void glGenRenderbuffers(GLsizei n, GLuint *b) { gen_names(GLH_GEN_RENDERBUFFERS, n, b); }
EXPORT void glGenTextures(GLsizei n, GLuint *b) { gen_names(GLH_GEN_TEXTURES, n, b); }
EXPORT void glDeleteBuffers(GLsizei n, const GLuint *b) { del_names(GLH_DELETE_BUFFERS, n, b); }
EXPORT void glDeleteFramebuffers(GLsizei n, const GLuint *b) { del_names(GLH_DELETE_FRAMEBUFFERS, n, b); }
EXPORT void glDeleteRenderbuffers(GLsizei n, const GLuint *b) { del_names(GLH_DELETE_RENDERBUFFERS, n, b); }
EXPORT void glDeleteTextures(GLsizei n, const GLuint *b) { del_names(GLH_DELETE_TEXTURES, n, b); }

/* ---- name lookups ---- */
static uint32_t name_call(uint32_t op, GLuint prog, const char *name, GLuint idx,
                          int with_idx)
{
    uint32_t a[2] = { prog, idx };
    size_t l = name ? strlen(name) : 0;

    if (l > 127) {
        l = 127;
    }
    return XIN(op, a, with_idx ? 2 : 1, name, l);
}
EXPORT void glBindAttribLocation(GLuint p, GLuint i, const GLchar *n)
{
    name_call(GLH_BIND_ATTRIB_LOCATION, p, n, i, 1);
}
EXPORT GLint glGetAttribLocation(GLuint p, const GLchar *n)
{
    return (GLint)name_call(GLH_GET_ATTRIB_LOCATION, p, n, 0, 0);
}
EXPORT GLint glGetUniformLocation(GLuint p, const GLchar *n)
{
    return (GLint)name_call(GLH_GET_UNIFORM_LOCATION, p, n, 0, 0);
}

/* ---- buffers ---- */
EXPORT void glBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage)
{
    uint32_t a[3] = { target, (uint32_t)size, usage };

    if (size < 0) {
        set_err(GL_INVALID_VALUE);
        return;
    }
    if (data && size) {
        XIN(GLH_BUFFER_DATA, a, 3, data, (size_t)size);
    } else {
        XIN(GLH_BUFFER_DATA, a, 3, NULL, 0);
    }
}

/* ---- shaders ---- */
EXPORT void glShaderSource(GLuint shader, GLsizei count, const GLchar *const *string,
                           const GLint *length)
{
    uint32_t a[1] = { shader };
    size_t total = 0;
    uint8_t *p;
    GLsizei i;

    if (count <= 0 || !string) {
        return;
    }
    if (tr_lock()) {
        return;
    }
    p = tr_in();
    for (i = 0; i < count && i < 64; i++) {
        size_t l;

        if (!string[i]) {
            continue;
        }
        l = (length && length[i] >= 0) ? (size_t)length[i] : strlen(string[i]);
        if (total + l + 1 > tr_avail()) {
            tr_unlock();
            set_err(GL_OUT_OF_MEMORY);
            return;
        }
        memcpy(p + total, string[i], l);
        total += l;
    }
    p[total] = 0;
    tr_run(GLH_SHADER_SOURCE, a, 1, total + 1, 0);
    tr_unlock();
}

EXPORT void glShaderBinary(GLsizei n, const GLuint *shaders, GLenum fmt,
                           const void *bin, GLsizei len)
{
    LOG_ONCE("glShaderBinary: no binary formats supported (GL_INVALID_ENUM)");
    set_err(GL_INVALID_ENUM);
}

static void info_log(uint32_t op, GLuint obj, GLsizei bufsize, GLsizei *length,
                     GLchar *log)
{
    uint32_t a[2];
    uint32_t len = 0;

    if (bufsize > 4096) {
        bufsize = 4096;
    }
    if (bufsize <= 0) {
        if (length) {
            *length = 0;
        }
        return;
    }
    a[0] = obj;
    a[1] = bufsize;
    if (tr_lock()) {
        if (length) {
            *length = 0;
        }
        if (log) {
            log[0] = 0;
        }
        return;
    }
    memset(tr_out(0), 0, bufsize);
    len = tr_run(op, a, 2, 0, bufsize);
    if (log) {
        uint32_t n = len + 1 < (uint32_t)bufsize ? len + 1 : (uint32_t)bufsize;

        memcpy(log, tr_out(0), n);
        log[bufsize - 1 < (GLsizei)n ? bufsize - 1 : (GLsizei)n - 1] = 0;
    }
    tr_unlock();
    if (length) {
        *length = len;
    }
}
EXPORT void glGetProgramInfoLog(GLuint p, GLsizei sz, GLsizei *len, GLchar *log)
{
    info_log(GLH_GET_PROGRAM_INFO_LOG, p, sz, len, log);
}
EXPORT void glGetShaderInfoLog(GLuint s, GLsizei sz, GLsizei *len, GLchar *log)
{
    info_log(GLH_GET_SHADER_INFO_LOG, s, sz, len, log);
}
EXPORT void glGetProgramiv(GLuint p, GLenum pn, GLint *v)
{
    uint32_t r = XA(GLH_GET_PROGRAMIV, p, pn);

    if (v) {
        *v = (GLint)r;
    }
}
EXPORT void glGetShaderiv(GLuint s, GLenum pn, GLint *v)
{
    uint32_t r = XA(GLH_GET_SHADERIV, s, pn);

    if (v) {
        *v = (GLint)r;
    }
}

/* ---- uniforms ---- */
EXPORT void glUniform4fv(GLint loc, GLsizei count, const GLfloat *v)
{
    uint32_t a[2] = { (uint32_t)loc, (uint32_t)count };

    if (count <= 0 || count > 4096 || !v) {
        return;
    }
    XIN(GLH_UNIFORM4FV, a, 2, v, (size_t)count * 16);
}
EXPORT void glUniformMatrix4fv(GLint loc, GLsizei count, GLboolean transpose,
                               const GLfloat *v)
{
    uint32_t a[3] = { (uint32_t)loc, (uint32_t)count, transpose };

    if (count <= 0 || count > 1024 || !v) {
        return;
    }
    XIN(GLH_UNIFORM_MATRIX4FV, a, 3, v, (size_t)count * 64);
}
EXPORT void glUniform4f(GLint loc, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    GLfloat v[4] = { x, y, z, w };

    glUniform4fv(loc, 1, v);
}

/* ---- vertex attributes / draws ---- */
EXPORT void glVertexAttribPointer(GLuint idx, GLint size, GLenum type,
                                  GLboolean norm, GLsizei stride, const void *ptr)
{
    if (idx >= MAX_ATTRS) {
        set_err(GL_INVALID_VALUE);
        return;
    }
    gh_attr[idx].size = size;
    gh_attr[idx].type = type;
    gh_attr[idx].norm = norm;
    gh_attr[idx].stride = stride;
    gh_attr[idx].ptr = ptr;
    gh_attr[idx].client = gh_array_buf == 0;
    gh_attr[idx].offset = (uint32_t)(uintptr_t)ptr;
    if (!gh_attr[idx].client) {
        XA(GLH_ATTRIB_POINTER_VBO, idx, size, type, norm, stride, (uint32_t)(uintptr_t)ptr);
    }
}

/* Build client-attribute records for vertices [0,nverts) at p (inside the
 * command buffer, space limit lim).  Returns bytes written or -1 on overflow. */
static int client_records(uint8_t *p, size_t lim, uint32_t nverts, unsigned *nclient)
{
    size_t used = 0;
    unsigned i;

    *nclient = 0;
    for (i = 0; i < MAX_ATTRS; i++) {
        GhAttr *at = &gh_attr[i];
        GlhClientAttr h;
        uint32_t esz, stride, len;

        if (!at->enabled || !at->client || !nverts || !at->ptr) {
            continue;
        }
        esz = at->size * gh_type_size(at->type);
        stride = at->stride ? at->stride : esz;
        len = (nverts - 1) * stride + esz;
        if (len > MAX_BLOB) {
            continue;
        }
        if (used + sizeof(h) + ((len + 3) & ~3u) > lim) {
            return -1;
        }
        h = (GlhClientAttr){ i, at->size, at->type, at->norm, at->stride, len };
        memcpy(p + used, &h, sizeof(h));
        used += sizeof(h);
        memcpy(p + used, at->ptr, len);
        used += len;
        while (used & 3) {
            p[used++] = 0;
        }
        (*nclient)++;
    }
    return (int)used;
}

EXPORT void glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    unsigned nc;
    int n;
    uint32_t a[4];

    if (count <= 0 || first < 0) {
        return;
    }
    if (tr_lock()) {
        return;
    }
    n = client_records(tr_in(), tr_avail(), (uint32_t)first + (uint32_t)count, &nc);
    if (n < 0) {
        tr_unlock();
        set_err(GL_OUT_OF_MEMORY);
        __ccr_gles_log("glDrawArrays: client vertex data exceeds command buffer");
        return;
    }
    a[0] = mode; a[1] = first; a[2] = count; a[3] = nc;
    tr_run(GLH_DRAW_ARRAYS, a, 4, n, 0);
    tr_unlock();
}

EXPORT void glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices)
{
    uint32_t esz = gh_type_size(type), maxidx = 0, i, nclient;
    int client_idx = gh_elem_buf == 0, n;
    size_t idx_bytes = 0;
    uint32_t a[7];

    if (count <= 0) {
        return;
    }
    if (client_idx) {
        const uint8_t *ip = indices;

        if (!ip || (uint32_t)count > MAX_BLOB / esz) {
            return;
        }
        idx_bytes = (size_t)count * esz;
        for (i = 0; i < (uint32_t)count; i++) {
            uint32_t v;

            if (esz == 1) {
                v = ip[i];
            } else if (esz == 2) {
                uint16_t t;
                memcpy(&t, ip + 2 * i, 2);
                v = t;
            } else {
                memcpy(&v, ip + 4 * i, 4);
            }
            if (v > maxidx) {
                maxidx = v;
            }
        }
    } else {
        maxidx = count;   /* VBO indices with client attribs: heuristic (as gles_hook.c) */
    }
    if (tr_lock()) {
        return;
    }
    if (idx_bytes > tr_avail()) {
        tr_unlock();
        set_err(GL_OUT_OF_MEMORY);
        return;
    }
    n = client_records(tr_in(), tr_avail() - idx_bytes, maxidx + 1, &nclient);
    if (n < 0) {
        tr_unlock();
        set_err(GL_OUT_OF_MEMORY);
        __ccr_gles_log("glDrawElements: client vertex data exceeds command buffer");
        return;
    }
    if (client_idx) {
        memcpy(tr_in() + n, indices, idx_bytes);
    }
    a[0] = mode; a[1] = count; a[2] = type; a[3] = client_idx;
    a[4] = (uint32_t)(uintptr_t)indices; a[5] = nclient; a[6] = (uint32_t)idx_bytes;
    tr_run(GLH_DRAW_ELEMENTS, a, 7, n + idx_bytes, 0);
    tr_unlock();
}

/* ---- textures / pixels ---- */
EXPORT void glTexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h,
                         GLint border, GLenum fmt, GLenum type, const void *pixels)
{
    uint32_t a[8] = { target, level, ifmt, w, h, border, fmt, type };
    uint32_t rb;
    size_t n;

    if (w < 0 || h < 0) {
        set_err(GL_INVALID_VALUE);
        return;
    }
    rb = gh_row_bytes(w, fmt, type, gh_unpack_align);
    n = (size_t)rb * h;
    if (!pixels || !n) {
        XIN(GLH_TEX_IMAGE2D, a, 8, NULL, 0);
        return;
    }
    if (n <= MAX_BLOB && n <= tr_avail_unlocked()) {
        XIN(GLH_TEX_IMAGE2D, a, 8, pixels, n);
        return;
    }
    /* too big for one command: allocate empty, then upload row strips */
    {
        uint32_t rows_per = (uint32_t)(tr_avail_unlocked() / rb), y;
        const uint8_t *p = pixels;

        if (!rows_per) {
            set_err(GL_OUT_OF_MEMORY);
            return;
        }
        XIN(GLH_TEX_IMAGE2D, a, 8, NULL, 0);
        for (y = 0; y < (uint32_t)h; y += rows_per) {
            uint32_t r = (uint32_t)h - y < rows_per ? (uint32_t)h - y : rows_per;
            uint32_t s[8] = { target, level, 0, y, w, r, fmt, type };

            XIN(GLH_TEX_SUBIMAGE2D, s, 8, p + (size_t)y * rb, (size_t)r * rb);
        }
    }
}

EXPORT void glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w,
                            GLsizei h, GLenum fmt, GLenum type, const void *pixels)
{
    uint32_t rb, rows_per, yy;
    const uint8_t *p = pixels;

    if (!pixels || w <= 0 || h <= 0) {
        return;
    }
    rb = gh_row_bytes(w, fmt, type, gh_unpack_align);
    rows_per = (uint32_t)(tr_avail_unlocked() / rb);
    if (!rows_per) {
        set_err(GL_OUT_OF_MEMORY);
        return;
    }
    for (yy = 0; yy < (uint32_t)h; yy += rows_per) {
        uint32_t r = (uint32_t)h - yy < rows_per ? (uint32_t)h - yy : rows_per;
        uint32_t s[8] = { target, level, x, y + yy, w, r, fmt, type };

        XIN(GLH_TEX_SUBIMAGE2D, s, 8, p + (size_t)yy * rb, (size_t)r * rb);
    }
}

EXPORT void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt,
                         GLenum type, void *pixels)
{
    uint32_t rb, rows_per, yy;
    uint8_t *p = pixels;

    if (!pixels || w <= 0 || h <= 0) {
        return;
    }
    rb = gh_row_bytes(w, fmt, type, gh_pack_align);
    rows_per = (uint32_t)(tr_avail_unlocked() / rb);
    if (!rows_per) {
        set_err(GL_OUT_OF_MEMORY);
        return;
    }
    for (yy = 0; yy < (uint32_t)h; yy += rows_per) {
        uint32_t r = (uint32_t)h - yy < rows_per ? (uint32_t)h - yy : rows_per;
        uint32_t a[6] = { x, y + yy, w, r, fmt, type };

        if (tr_lock()) {
            return;
        }
        memset(tr_out(0), 0, (size_t)r * rb);
        tr_run(GLH_READ_PIXELS, a, 6, 0, (size_t)r * rb);
        memcpy(p + (size_t)yy * rb, tr_out(0), (size_t)r * rb);
        tr_unlock();
    }
}

#include "gles_local.inc"
