/*
 * Guest-call HLE hooks (front-end #1 of the GLES2 host-offload interface).
 *
 * A hook sits on the first instruction of a guest function.  When reached it
 * marshals the AAPCS arguments (r0-r3, stack) and guest memory into a
 * gles_host_exec() call and, for REPLACE hooks, writes the return value to
 * r0 and returns to the caller (pc = lr) without running the guest function.
 * OBSERVE hooks run host code and let the guest function execute normally.
 * A hook is only active in the target process (HMI), detected by a marker
 * word, so other processes sharing the library keep their real driver.
 *
 * A guest-side backend would do the identical marshalling in guest code and
 * submit it to the same gles_host_exec() through a device.
 */
#include "qemu/osdep.h"
#include "cpu.h"
#include "exec/cpu-common.h"
#include "helper.h"
#include "../gles_hook.h"
#include "../../../hw/display/gles_wire.h"

#define GLES_LIB_BASE   0x78300000u     /* libImgGLESv2.so load address (HMI) */
#define HMI_MARKER_VA   0x0014003cu     /* HMI: hmi_task_function entry */
#define HMI_MARKER_WORD 0xe59f1250u

typedef struct GlesHook {
    uint32_t pc;
    uint32_t word;
    const char *name;
    bool replace;
    void (*fn)(CPUARMState *env, uint32_t *ret);
} GlesHook;

static uint32_t gh_arg(CPUARMState *env, int i)
{
    uint32_t v = 0;

    if (i < 4) {
        return env->regs[i];
    }
    cpu_memory_rw_debug(env_cpu(env), env->regs[13] + 4 * (i - 4), &v, 4, false);
    return v;
}

#define A(i) gh_arg(env, i)
#define MAX_BLOB (64u << 20)

static bool g_rd(CPUARMState *env, uint32_t va, void *buf, size_t len)
{
    return cpu_memory_rw_debug(env_cpu(env), va, buf, len, false) == 0;
}

static bool g_wr(CPUARMState *env, uint32_t va, const void *buf, size_t len)
{
    return cpu_memory_rw_debug(env_cpu(env), va, (void *)buf, len, true) == 0;
}

/* Read a NUL-terminated guest string (at most max-1 bytes). */
static size_t g_rd_cstr(CPUARMState *env, uint32_t va, char *buf, size_t max)
{
    size_t i;

    for (i = 0; i + 1 < max; i++) {
        if (!g_rd(env, va + i, &buf[i], 1) || !buf[i]) {
            break;
        }
    }
    buf[i] = 0;
    return i;
}

static uint32_t X(uint32_t op, const uint32_t *a, unsigned na, const void *in,
                  size_t in_len, void *out, size_t out_cap)
{
    uint32_t r = 0;

    gles_host_exec(op, a, na, in, in_len, out, out_cap, &r);
    return r;
}

/* ---- front-end state needed for marshalling ---- */
typedef struct {
    bool enabled, client;
    uint32_t size, type, norm, stride, ptr;
} GhAttr;

static GhAttr gh_attr[16];
static uint32_t gh_array_buf, gh_elem_buf;
static uint32_t gh_unpack_align = 4, gh_pack_align = 4;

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

static size_t gh_image_bytes(uint32_t w, uint32_t h, uint32_t fmt,
                             uint32_t type, uint32_t align)
{
    size_t row = (size_t)w * gh_bytes_per_pixel(fmt, type);

    row = (row + align - 1) & ~(size_t)(align - 1);
    return row * h;
}

/* Build the client-attribute records for a draw touching vertices [0, nverts). */
static GByteArray *gh_client_records(CPUARMState *env, uint32_t nverts,
                                     unsigned *nclient)
{
    GByteArray *ba = g_byte_array_new();
    unsigned i;

    *nclient = 0;
    for (i = 0; i < 16; i++) {
        GhAttr *at = &gh_attr[i];
        GlhClientAttr h;
        uint32_t esz, stride, len, pad = 0;
        uint8_t *tmp;

        if (!at->enabled || !at->client || !nverts) {
            continue;
        }
        esz = at->size * gh_type_size(at->type);
        stride = at->stride ? at->stride : esz;
        len = (nverts - 1) * stride + esz;
        if (len > MAX_BLOB) {
            continue;
        }
        h = (GlhClientAttr){ i, at->size, at->type, at->norm, at->stride, len };
        g_byte_array_append(ba, (const uint8_t *)&h, sizeof(h));
        tmp = g_malloc0(len);
        g_rd(env, at->ptr, tmp, len);
        g_byte_array_append(ba, tmp, len);
        g_free(tmp);
        while ((len + pad) & 3) {
            pad++;
        }
        if (pad) {
            static const uint8_t z[4];
            g_byte_array_append(ba, z, pad);
        }
        (*nclient)++;
    }
    return ba;
}

/* generic "n names out" helpers (glGen*) and "n names in" (glDelete*) */
static void gh_gen(CPUARMState *env, uint32_t op, uint32_t n, uint32_t ptr)
{
    uint32_t a[1] = { n };
    uint32_t *names;

    if (!n || n > 4096) {
        return;
    }
    names = g_malloc0(n * 4);
    X(op, a, 1, NULL, 0, names, n * 4);
    g_wr(env, ptr, names, n * 4);
    g_free(names);
}

static void gh_del(CPUARMState *env, uint32_t op, uint32_t n, uint32_t ptr)
{
    uint32_t a[1] = { n };
    uint32_t *names;

    if (!n || n > 4096) {
        return;
    }
    names = g_malloc0(n * 4);
    g_rd(env, ptr, names, n * 4);
    X(op, a, 1, names, n * 4, NULL, 0);
    g_free(names);
}

#define H(name) static void h_##name(CPUARMState *env, uint32_t *ret)
#define ARGS(...) uint32_t a[] = { __VA_ARGS__ }
#define CALL(op) (*ret = X(op, a, ARRAY_SIZE(a), NULL, 0, NULL, 0))

H(glActiveTexture)       { ARGS(A(0)); CALL(GLH_ACTIVE_TEXTURE); }
H(glAttachShader)        { ARGS(A(0), A(1)); CALL(GLH_ATTACH_SHADER); }
H(glBindAttribLocation)
{
    char name[128];
    ARGS(A(0), A(1));

    g_rd_cstr(env, A(2), name, sizeof(name));
    X(GLH_BIND_ATTRIB_LOCATION, a, 2, name, strlen(name), NULL, 0);
}
H(glBindBuffer)
{
    ARGS(A(0), A(1));

    if (A(0) == 0x8892) {
        gh_array_buf = A(1);
    } else if (A(0) == 0x8893) {
        gh_elem_buf = A(1);
    }
    CALL(GLH_BIND_BUFFER);
}
H(glBindFramebuffer)     { ARGS(A(0), A(1)); CALL(GLH_BIND_FRAMEBUFFER); }
H(glBindRenderbuffer)    { ARGS(A(0), A(1)); CALL(GLH_BIND_RENDERBUFFER); }
H(glBindTexture)         { ARGS(A(0), A(1)); CALL(GLH_BIND_TEXTURE); }
H(glBlendFunc)           { ARGS(A(0), A(1)); CALL(GLH_BLEND_FUNC); }
H(glBlendFuncSeparate)   { ARGS(A(0), A(1), A(2), A(3)); CALL(GLH_BLEND_FUNC_SEPARATE); }
H(glBufferData)
{
    uint32_t size = A(1);
    ARGS(A(0), size, A(3));
    uint8_t *d = NULL;

    if (A(2) && size && size <= MAX_BLOB) {
        d = g_malloc(size);
        g_rd(env, A(2), d, size);
    }
    X(GLH_BUFFER_DATA, a, 3, d, d ? size : 0, NULL, 0);
    g_free(d);
}
H(glCheckFramebufferStatus) { ARGS(A(0)); CALL(GLH_CHECK_FRAMEBUFFER_STATUS); }
H(glClear)               { ARGS(A(0)); CALL(GLH_CLEAR); }
H(glClearColor)          { ARGS(A(0), A(1), A(2), A(3)); CALL(GLH_CLEAR_COLOR); }
H(glCompileShader)       { ARGS(A(0)); CALL(GLH_COMPILE_SHADER); }
H(glCreateProgram)       { ARGS(0); CALL(GLH_CREATE_PROGRAM); }
H(glCreateShader)        { ARGS(A(0)); CALL(GLH_CREATE_SHADER); }
H(glDeleteBuffers)       { gh_del(env, GLH_DELETE_BUFFERS, A(0), A(1)); }
H(glDeleteFramebuffers)  { gh_del(env, GLH_DELETE_FRAMEBUFFERS, A(0), A(1)); }
H(glDeleteProgram)       { ARGS(A(0)); CALL(GLH_DELETE_PROGRAM); }
H(glDeleteRenderbuffers) { gh_del(env, GLH_DELETE_RENDERBUFFERS, A(0), A(1)); }
H(glDeleteShader)        { ARGS(A(0)); CALL(GLH_DELETE_SHADER); }
H(glDeleteTextures)      { gh_del(env, GLH_DELETE_TEXTURES, A(0), A(1)); }
H(glDepthFunc)           { ARGS(A(0)); CALL(GLH_DEPTH_FUNC); }
H(glDisable)             { ARGS(A(0)); CALL(GLH_DISABLE); }
H(glDisableVertexAttribArray)
{
    ARGS(A(0));

    if (A(0) < 16) {
        gh_attr[A(0)].enabled = false;
    }
    CALL(GLH_DISABLE_ATTRIB);
}
H(glEnable)              { ARGS(A(0)); CALL(GLH_ENABLE); }
H(glEnableVertexAttribArray)
{
    ARGS(A(0));

    if (A(0) < 16) {
        gh_attr[A(0)].enabled = true;
    }
    CALL(GLH_ENABLE_ATTRIB);
}
H(glDrawArrays)
{
    unsigned nc;
    GByteArray *ba = gh_client_records(env, A(1) + A(2), &nc);
    ARGS(A(0), A(1), A(2), nc);

    X(GLH_DRAW_ARRAYS, a, 4, ba->data, ba->len, NULL, 0);
    g_byte_array_free(ba, TRUE);
}
H(glDrawElements)
{
    uint32_t count = A(1), type = A(2), esz = gh_type_size(type);
    uint32_t ptr = A(3), maxidx = 0, i, nclient;
    bool client_idx = gh_elem_buf == 0;
    uint8_t *idx = NULL;
    GByteArray *ba;

    if (client_idx) {
        if (!count || count > MAX_BLOB / esz) {
            return;
        }
        idx = g_malloc0(count * esz);
        g_rd(env, ptr, idx, count * esz);
        for (i = 0; i < count; i++) {
            uint32_t v = esz == 1 ? idx[i] : esz == 2 ? ((uint16_t *)idx)[i]
                                                       : ((uint32_t *)idx)[i];
            maxidx = MAX(maxidx, v);
        }
    } else {
        maxidx = count;   /* VBO indices with client attribs: heuristic */
    }
    ba = gh_client_records(env, maxidx + 1, &nclient);
    {
        uint32_t a[7] = { A(0), count, type, client_idx, ptr, nclient,
                          client_idx ? count * esz : 0 };

        if (client_idx) {
            g_byte_array_append(ba, idx, count * esz);
        }
        X(GLH_DRAW_ELEMENTS, a, 7, ba->data, ba->len, NULL, 0);
    }
    g_byte_array_free(ba, TRUE);
    g_free(idx);
}
H(glFramebufferRenderbuffer) { ARGS(A(0), A(1), A(2), A(3)); CALL(GLH_FRAMEBUFFER_RENDERBUFFER); }
H(glFramebufferTexture2D) { ARGS(A(0), A(1), A(2), A(3), A(4)); CALL(GLH_FRAMEBUFFER_TEXTURE2D); }
H(glGenBuffers)          { gh_gen(env, GLH_GEN_BUFFERS, A(0), A(1)); }
H(glGenFramebuffers)     { gh_gen(env, GLH_GEN_FRAMEBUFFERS, A(0), A(1)); }
H(glGenRenderbuffers)    { gh_gen(env, GLH_GEN_RENDERBUFFERS, A(0), A(1)); }
H(glGenTextures)         { gh_gen(env, GLH_GEN_TEXTURES, A(0), A(1)); }
H(glGetAttribLocation)
{
    char name[128];
    ARGS(A(0));

    g_rd_cstr(env, A(1), name, sizeof(name));
    *ret = X(GLH_GET_ATTRIB_LOCATION, a, 1, name, strlen(name), NULL, 0);
}
H(glGetUniformLocation)
{
    char name[128];
    ARGS(A(0));

    g_rd_cstr(env, A(1), name, sizeof(name));
    *ret = X(GLH_GET_UNIFORM_LOCATION, a, 1, name, strlen(name), NULL, 0);
}
H(glGetError)            { ARGS(0); CALL(GLH_GET_ERROR); }
static void gh_info_log(CPUARMState *env, uint32_t op)
{
    uint32_t bufsize = MIN(A(1), 4096), len;
    uint32_t a[2] = { A(0), bufsize };
    char *log = g_malloc0(bufsize + 1);

    len = X(op, a, 2, NULL, 0, log, bufsize);
    if (bufsize && A(3)) {
        g_wr(env, A(3), log, MIN(len + 1, bufsize));
    }
    if (A(2)) {
        g_wr(env, A(2), &len, 4);
    }
    g_free(log);
}
H(glGetProgramInfoLog)   { gh_info_log(env, GLH_GET_PROGRAM_INFO_LOG); }
H(glGetShaderInfoLog)    { gh_info_log(env, GLH_GET_SHADER_INFO_LOG); }
H(glGetProgramiv)
{
    ARGS(A(0), A(1));
    uint32_t v = X(GLH_GET_PROGRAMIV, a, 2, NULL, 0, NULL, 0);

    g_wr(env, A(2), &v, 4);
}
H(glGetShaderiv)
{
    ARGS(A(0), A(1));
    uint32_t v = X(GLH_GET_SHADERIV, a, 2, NULL, 0, NULL, 0);

    g_wr(env, A(2), &v, 4);
}
H(glLineWidth)           { ARGS(A(0)); CALL(GLH_LINE_WIDTH); }
H(glLinkProgram)         { ARGS(A(0)); CALL(GLH_LINK_PROGRAM); }
H(glPixelStorei)
{
    ARGS(A(0), A(1));

    if (A(0) == 0x0cf5) {
        gh_unpack_align = A(1);
    } else if (A(0) == 0x0d05) {
        gh_pack_align = A(1);
    }
    CALL(GLH_PIXEL_STORE);
}
H(glReadPixels)
{
    uint32_t w = A(2), h = A(3);
    size_t n = gh_image_bytes(w, h, A(4), A(5), gh_pack_align);
    ARGS(A(0), A(1), w, h, A(4), A(5));
    uint8_t *px;

    if (!n || n > MAX_BLOB || !A(6)) {
        return;
    }
    px = g_malloc0(n);
    X(GLH_READ_PIXELS, a, 6, NULL, 0, px, n);
    g_wr(env, A(6), px, n);
    g_free(px);
}
H(glRenderbufferStorage) { ARGS(A(0), A(1), A(2), A(3)); CALL(GLH_RENDERBUFFER_STORAGE); }
H(glScissor)             { ARGS(A(0), A(1), A(2), A(3)); CALL(GLH_SCISSOR); }
H(glShaderSource)
{
    uint32_t count = A(1), i;
    GString *src = g_string_new("");
    ARGS(A(0));

    for (i = 0; i < count && i < 64; i++) {
        uint32_t sp = 0, len = 0xffffffffu;
        char *buf;

        g_rd(env, A(2) + 4 * i, &sp, 4);
        if (A(3)) {
            g_rd(env, A(3) + 4 * i, &len, 4);
        }
        if (len == 0xffffffffu || len > 65536) {
            buf = g_malloc0(65537);
            g_rd_cstr(env, sp, buf, 65537);
        } else {
            buf = g_malloc0(len + 1);
            g_rd(env, sp, buf, len);
        }
        g_string_append(src, buf);
        g_free(buf);
    }
    X(GLH_SHADER_SOURCE, a, 1, src->str, src->len + 1, NULL, 0);
    g_string_free(src, TRUE);
}
H(glTexImage2D)
{
    uint32_t w = A(3), h = A(4), fmt = A(6), type = A(7), pix = A(8);
    size_t n = gh_image_bytes(w, h, fmt, type, gh_unpack_align);
    ARGS(A(0), A(1), A(2), w, h, A(5), fmt, type);
    uint8_t *d = NULL;

    if (pix && n && n <= MAX_BLOB) {
        d = g_malloc0(n);
        g_rd(env, pix, d, n);
    }
    X(GLH_TEX_IMAGE2D, a, 8, d, d ? n : 0, NULL, 0);
    g_free(d);
}
H(glTexParameteri)       { ARGS(A(0), A(1), A(2)); CALL(GLH_TEX_PARAMETERI); }
H(glTexSubImage2D)
{
    uint32_t w = A(4), h = A(5), fmt = A(6), type = A(7), pix = A(8);
    size_t n = gh_image_bytes(w, h, fmt, type, gh_unpack_align);
    ARGS(A(0), A(1), A(2), A(3), w, h, fmt, type);
    uint8_t *d = NULL;

    if (pix && n && n <= MAX_BLOB) {
        d = g_malloc0(n);
        g_rd(env, pix, d, n);
        X(GLH_TEX_SUBIMAGE2D, a, 8, d, n, NULL, 0);
        g_free(d);
    }
}
H(glUniform4fv)
{
    uint32_t count = A(1);
    ARGS(A(0), count);
    uint8_t *d;

    if (!count || count > 4096) {
        return;
    }
    d = g_malloc0(count * 16);
    g_rd(env, A(2), d, count * 16);
    X(GLH_UNIFORM4FV, a, 2, d, count * 16, NULL, 0);
    g_free(d);
}
H(glUniformMatrix4fv)
{
    uint32_t count = A(1);
    ARGS(A(0), count, A(2));
    uint8_t *d;

    if (!count || count > 1024) {
        return;
    }
    d = g_malloc0(count * 64);
    g_rd(env, A(3), d, count * 64);
    X(GLH_UNIFORM_MATRIX4FV, a, 3, d, count * 64, NULL, 0);
    g_free(d);
}
H(glUseProgram)          { ARGS(A(0)); CALL(GLH_USE_PROGRAM); }
H(glVertexAttribPointer)
{
    uint32_t idx = A(0);

    if (idx >= 16) {
        return;
    }
    gh_attr[idx].size = A(1);
    gh_attr[idx].type = A(2);
    gh_attr[idx].norm = A(3);
    gh_attr[idx].stride = A(4);
    gh_attr[idx].ptr = A(5);
    gh_attr[idx].client = gh_array_buf == 0;
    if (!gh_attr[idx].client) {
        uint32_t a[6] = { idx, A(1), A(2), A(3), A(4), A(5) };

        X(GLH_ATTRIB_POINTER_VBO, a, 6, NULL, 0, NULL, 0);
    }
}
H(glViewport)            { ARGS(A(0), A(1), A(2), A(3)); CALL(GLH_VIEWPORT); }

/* HMI LayerManager::continueFinish: latch the frame the app just finished. */
static void h_swap(CPUARMState *env, uint32_t *ret)
{
    X(GLH_SNAPSHOT, NULL, 0, NULL, 0, NULL, 0);
}

static const GlesHook gles_hooks[] = {
#include "gles_hook_table.inc"
    /* HMI LayerManager::continueFinish: BL eglSwapBuffers (observe only) */
    { 0x00ebfbbc,             0xebc9184e, "swap",         false, h_swap },
};

static const GlesHook *gles_find(uint32_t pc)
{
    unsigned i;

    for (i = 0; i < ARRAY_SIZE(gles_hooks); i++) {
        if (gles_hooks[i].pc == pc) {
            return &gles_hooks[i];
        }
    }
    return NULL;
}

bool gles_hook_match(uint32_t pc, uint32_t insn)
{
    const GlesHook *h = gles_find(pc);

    return h && h->word == insn && (insn >> 28) == 0xe;
}

static bool gles_is_hmi(CPUARMState *env)
{
    uint32_t w = 0;

    return cpu_memory_rw_debug(env_cpu(env), HMI_MARKER_VA, &w, 4, false) == 0 &&
           w == HMI_MARKER_WORD;
}

/* Returns 1 if the guest function was replaced (pc/r0 already updated). */
uint32_t helper_gles_hook(CPUARMState *env, uint32_t pc)
{
    const GlesHook *h = gles_find(pc);
    uint32_t ret = 0, lr;

    if (!h || !gles_is_hmi(env)) {
        return 0;
    }
    h->fn(env, &ret);
    if (!h->replace) {
        return 0;
    }
    lr = env->regs[14];
    env->regs[0] = ret;
    env->thumb = lr & 1;
    env->regs[15] = lr & ~1u;
    return 1;
}
