/*
 * GLES2 host renderer (macOS: CGL offscreen core-profile context).
 * See gles_wire.h for the interface this implements.
 *
 * Guest GLES2 is executed against host OpenGL 3.2 core contexts rendering
 * into offscreen FBOs that play the role of the EGL window surface.  There is
 * one (unshared) CGL context + default FBO + VAO per guest client (pid), so
 * GL object names are isolated per client.  Contexts are created lazily on a
 * client's first command and never freed.
 */
#include "qemu/osdep.h"
#include "qemu/thread.h"
#include "qemu/log.h"
#include "gles_wire.h"

#ifdef __APPLE__
#define GL_SILENCE_DEPRECATION 1
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>

typedef struct GhClient {
    uint32_t id;
    CGLContextObj ctx;
    bool failed;
    GLuint fbo, color, depth, vao;
    uint32_t w, h;
    uint32_t frames;
    GLuint tmp_vbo[16], tmp_ebo, app_vbo, app_ebo;
    uint8_t *snap;              /* latest presented frame, RGBA top-down */
    uint32_t snap_w, snap_h, snap_seq;
    uint32_t nsnaps;
    /* guest window buffers this client CPU-draws (GLH_GUEST_FB): physical base, bytes */
#define GH_MAX_GUEST_FB 8
    uint64_t gfb_pa[GH_MAX_GUEST_FB];
    uint32_t gfb_len[GH_MAX_GUEST_FB];
    unsigned ngfb;
} GhClient;

/*
 * There is no guest<->host "connection" to notice closing here: `client` is
 * just a guest pid number baked into each command by the MMIO device
 * (gles_dev.c) -- no fd, socket, or resmgr handle whose closure this code
 * could observe, and no timeout is viable either: a client's layer must
 * drop out of gh_compose() (by clearing c->snap -- the SAME thing
 * GLH_SNAPSHOT allocates -- back to NULL; compositing eligibility is still
 * just "c->snap != NULL", unchanged from the original design) when it's
 * actually gone, but elapsed-time-since-last-command cannot tell "gone"
 * apart from "alive but idle" -- tried an absolute silence threshold here
 * (tried both 2s and a supposedly-safe 10s) and BOTH misfired within
 * seconds of a completely ordinary boot, before any test client even ran:
 * HMI and MM_AnimationServiceUnified each submit a couple of frames right
 * at boot and then go fully quiet (matching the LOG (19)/(20) finding that
 * HMI doesn't redraw on its own), so any finite timeout here eventually
 * guillotines their layer too, leaving gh_compose with no base at all and
 * a corrupted (1x197) display -- confirmed live, not theoretical. So the
 * ONLY mechanism here is now GLH_DISCONNECT: an explicit op the guest-side
 * shim (libs/gles/libEGL.c's eglDestroySurface) sends on every window-
 * surface destroy. That's instant, reliable, and zero timing assumptions --
 * and it's what actually matters for the real design, since an app that
 * takes over the display always controls its own clean exit. A SIGKILL/
 * crash cannot be recovered from by this device model at all (the dead
 * process never gets to send it, and there's no safe time-based fallback,
 * per the above) -- that is a real, open limitation, not solved here.
 * See LOG.md 2026-12-11 (20)/(21).
 */

static QemuMutex gh_lock;
static GOnce gh_once = G_ONCE_INIT;
static GPtrArray *gh_clients;   /* GhClient*, in order of first sight */
static GhClient *gh_last;       /* lookup cache */
static CGLPixelFormatObj gh_pf;
static bool gh_pf_failed;
static uint32_t gh_global_seq;  /* bumped whenever any snapshot slot changes */
static int gh_trace = -1;

static gpointer gh_init_once(gpointer unused)
{
    qemu_mutex_init(&gh_lock);
    gh_clients = g_ptr_array_new();
    gh_trace = g_getenv("CCR_GLES_TRACE") &&
               g_getenv("CCR_GLES_TRACE")[0] == '1';
    return NULL;
}

#define GH_TRACE(...) do { if (gh_trace > 0) qemu_log("gles_host: " __VA_ARGS__); } while (0)

static bool gh_make_fbo(GhClient *c)
{
    if (c->fbo) {
        glDeleteFramebuffers(1, &c->fbo);
        glDeleteTextures(1, &c->color);
        glDeleteRenderbuffers(1, &c->depth);
    }
    glGenFramebuffers(1, &c->fbo);
    glGenTextures(1, &c->color);
    glGenRenderbuffers(1, &c->depth);
    glBindTexture(GL_TEXTURE_2D, c->color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, c->w, c->h, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, NULL);
    glBindRenderbuffer(GL_RENDERBUFFER, c->depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, c->w, c->h);
    glBindFramebuffer(GL_FRAMEBUFFER, c->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, c->color, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
                              GL_RENDERBUFFER, c->depth);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

/* Find or lazily create the client; leaves its context current.  Lock held. */
static GhClient *gh_client(uint32_t id)
{
    GhClient *c = NULL;
    guint i;

    if (gh_last && gh_last->id == id) {
        c = gh_last;
    } else {
        for (i = 0; i < gh_clients->len; i++) {
            GhClient *t = g_ptr_array_index(gh_clients, i);
            if (t->id == id) {
                c = t;
                break;
            }
        }
    }
    if (!c) {
        CGLPixelFormatAttribute attrs[] = {
            kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_3_2_Core,
            kCGLPFAColorSize, (CGLPixelFormatAttribute)24,
            kCGLPFAAlphaSize, (CGLPixelFormatAttribute)8,
            kCGLPFADepthSize, (CGLPixelFormatAttribute)24,
            kCGLPFAStencilSize, (CGLPixelFormatAttribute)8,
            (CGLPixelFormatAttribute)0
        };
        GLint npf;

        c = g_new0(GhClient, 1);
        c->id = id;
        c->w = 800;
        c->h = 480;
        g_ptr_array_add(gh_clients, c);
        if (!gh_pf && !gh_pf_failed &&
            (CGLChoosePixelFormat(attrs, &gh_pf, &npf) != kCGLNoError || !gh_pf)) {
            gh_pf_failed = true;
        }
        if (gh_pf_failed ||
            CGLCreateContext(gh_pf, NULL, &c->ctx) != kCGLNoError) {
            fprintf(stderr, "gles_host: client %#x: cannot create CGL context\n", id);
            c->failed = true;
        } else {
            CGLSetCurrentContext(c->ctx);
            glGenVertexArrays(1, &c->vao);
            glBindVertexArray(c->vao);
            if (!gh_make_fbo(c)) {
                fprintf(stderr, "gles_host: client %#x: default FBO incomplete\n", id);
                c->failed = true;
            } else {
                fprintf(stderr, "gles_host: client %#x ready (%s / %s)\n", id,
                        glGetString(GL_RENDERER), glGetString(GL_VERSION));
                GH_TRACE("client %#x: context created (%u total)\n", id,
                         gh_clients->len);
            }
        }
    }
    gh_last = c;
    if (c->failed) {
        return NULL;
    }
    if (CGLGetCurrentContext() != c->ctx) {   /* switch only on change */
        CGLSetCurrentContext(c->ctx);
    }
    return c;
}

static float gh_f(uint32_t bits)
{
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

static void gh_read_default(GhClient *c, uint8_t *dst)
{
    uint32_t y;
    uint8_t *tmp = g_malloc(c->w * c->h * 4);

    glBindFramebuffer(GL_FRAMEBUFFER, c->fbo);
    glFinish();
    glReadPixels(0, 0, c->w, c->h, GL_RGBA, GL_UNSIGNED_BYTE, tmp);
    for (y = 0; y < c->h; y++) {          /* GL is bottom-up; emit top-down */
        memcpy(dst + y * c->w * 4, tmp + (c->h - 1 - y) * c->w * 4, c->w * 4);
    }
    g_free(tmp);
}

/* ---- GLSL ES 1.00 -> GLSL 1.50 (core) ---- */
static char *gh_translate_shader(GLenum type, const char *src)
{
    GString *o = g_string_new("#version 150\n");
    const char *p = src;

    if (type == GL_FRAGMENT_SHADER) {
        g_string_append(o, "#define varying in\nout vec4 gh_FragColor;\n"
                           "#define gl_FragColor gh_FragColor\n");
    } else {
        g_string_append(o, "#define varying out\n");
    }
    g_string_append(o, "#define attribute in\n#define texture2D texture\n");
    /* drop any #version line of the source; keep line structure */
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);

        if (n >= 8 && !strncmp(p, "#version", 8)) {
            g_string_append_c(o, '\n');
        } else {
            g_string_append_len(o, p, n);
            g_string_append_c(o, '\n');
        }
        p += n + (e ? 1 : 0);
    }
    return g_string_free(o, FALSE);
}

static GLenum gh_ifmt(uint32_t fmt, uint32_t type, GLenum *pfmt, const GLint **swz)
{
    static const GLint sw_l[4] = { GL_RED, GL_RED, GL_RED, GL_ONE };
    static const GLint sw_a[4] = { GL_ZERO, GL_ZERO, GL_ZERO, GL_RED };
    static const GLint sw_la[4] = { GL_RED, GL_RED, GL_RED, GL_GREEN };

    *swz = NULL;
    *pfmt = fmt;
    switch (fmt) {
    case 0x1909: *pfmt = GL_RED; *swz = sw_l; return GL_R8;       /* LUMINANCE */
    case 0x1906: *pfmt = GL_RED; *swz = sw_a; return GL_R8;       /* ALPHA */
    case 0x190A: *pfmt = GL_RG; *swz = sw_la; return GL_RG8;      /* LUMINANCE_ALPHA */
    case GL_RGB: return type == GL_UNSIGNED_BYTE ? GL_RGB8 : GL_RGB;
    case GL_RGBA: return type == GL_UNSIGNED_BYTE ? GL_RGBA8 : GL_RGBA;
    default: return fmt;
    }
}

/*
 * Upload the client-memory vertex attributes of one draw (one buffer per
 * attribute index, so attributes don't overwrite each other); returns the
 * number of blob bytes consumed.
 */
static size_t gh_setup_client_attrs(GhClient *c, const uint8_t *p, size_t len, unsigned n)
{
    size_t off = 0;
    unsigned i;

    if (!c->tmp_ebo) {
        glGenBuffers(16, c->tmp_vbo);
        glGenBuffers(1, &c->tmp_ebo);
    }
    for (i = 0; i < n && off + sizeof(GlhClientAttr) <= len; i++) {
        GlhClientAttr h;
        size_t dl;

        memcpy(&h, p + off, sizeof(h));
        off += sizeof(h);
        dl = (h.len + 3) & ~3u;
        if (off + dl > len || h.index >= 16) {
            break;
        }
        glBindBuffer(GL_ARRAY_BUFFER, c->tmp_vbo[h.index]);
        glBufferData(GL_ARRAY_BUFFER, h.len, p + off, GL_STREAM_DRAW);
        glVertexAttribPointer(h.index, h.size, h.type, h.normalized, h.stride, NULL);
        off += dl;
    }
    glBindBuffer(GL_ARRAY_BUFFER, c->app_vbo);
    return off;
}

int gles_host_exec(uint32_t client, uint32_t op, const uint32_t *a, unsigned na,
                   const void *in, size_t in_len,
                   void *out, size_t out_cap, uint32_t *ret)
{
    int rc = 0;
    uint32_t r = 0;
    uint32_t zero[GLH_MAX_ARGS] = { 0 };

    if (ret) {
        *ret = 0;
    }
    GhClient *c;

    g_once(&gh_once, gh_init_once, NULL);
    if (!a) {
        a = zero;
    } else if (na < GLH_MAX_ARGS) {
        /* args shorter than the opcode needs read as 0 */
        uint32_t *t = alloca(GLH_MAX_ARGS * sizeof(uint32_t));
        memset(t, 0, GLH_MAX_ARGS * sizeof(uint32_t));
        memcpy(t, a, na * sizeof(uint32_t));
        a = t;
    }
    qemu_mutex_lock(&gh_lock);
    c = gh_client(client);
    if (!c) {
        qemu_mutex_unlock(&gh_lock);
        return -1;
    }
    if (gh_trace > 0) {     /* per-client op counters, dumped every 500 commands */
        static uint32_t hist_client[8], hist_n[8][128], hist_tot[8];
        int k;

        for (k = 0; k < 7 && hist_client[k] && hist_client[k] != client; k++) {
        }
        hist_client[k] = client;
        if (op < 128) {
            hist_n[k][op]++;
        }
        if (++hist_tot[k] % 500 == 0 || op == GLH_SNAPSHOT) {
            char buf[1024];
            int o = 0, j;

            for (j = 0; j < 128 && o < 1000; j++) {
                if (hist_n[k][j]) {
                    o += snprintf(buf + o, sizeof(buf) - o, " %d:%u", j, hist_n[k][j]);
                }
            }
            qemu_log("gles_host: client 0x%x ops(%u)%s%s\n", client, hist_tot[k], buf,
                     op == GLH_SNAPSHOT ? " [SNAPSHOT]" : "");
        }
    }
    switch (op) {
    case GLH_NOP:
        break;
    case GLH_INIT:
        /* a0=width a1=height: (re)create THIS client's default framebuffer */
        if (a[0] && a[1] && (a[0] != c->w || a[1] != c->h)) {
            c->w = a[0];
            c->h = a[1];
            if (!gh_make_fbo(c)) {
                fprintf(stderr, "gles_host: client %#x: default FBO incomplete\n",
                        client);
            }
        }
        GH_TRACE("client %#x: GLH_INIT %ux%u (now %ux%u)\n", client, a[0], a[1],
                 c->w, c->h);
        break;
    case GLH_SNAPSHOT:
        g_free(c->snap);
        c->snap = g_malloc((size_t)c->w * c->h * 4);
        gh_read_default(c, c->snap);
        c->snap_w = c->w;
        c->snap_h = c->h;
        c->snap_seq++;
        gh_global_seq++;
        c->nsnaps++;
        if (!(c->nsnaps % 60)) {
            GH_TRACE("client %#x: %u snapshots (%ux%u)\n", client, c->nsnaps,
                     c->w, c->h);
        }
        break;
    case GLH_GUEST_FB: {
        uint64_t pa = a[0] | ((uint64_t)a[1] << 32);
        unsigned j;

        for (j = 0; j < c->ngfb && c->gfb_pa[j] != pa; j++) {
        }
        if (j == c->ngfb) {
            j = c->ngfb < GH_MAX_GUEST_FB ? c->ngfb++ : GH_MAX_GUEST_FB - 1;
            c->gfb_pa[j] = pa;
            GH_TRACE("client %#x: CPU-drawn guest window buffer %#" PRIx64 " +%u\n",
                     client, pa, a[2]);
        }
        c->gfb_len[j] = a[2];
        break;
    }
    case GLH_DISCONNECT:
        c->ngfb = 0;                    /* its guest window buffers are no longer shown */
        if (c->snap) {
            g_free(c->snap);
            c->snap = NULL;
            gh_global_seq++;
            GH_TRACE("client %#x: disconnected (layer dropped)\n", client);
        }
        break;
    case GLH_PRESENT:
        if (out && out_cap >= (size_t)c->w * c->h * 4) {
            gh_read_default(c, out);
        }
        r = c->w | (c->h << 16);
        c->frames++;
        break;
    case GLH_CLEAR_COLOR:
        GH_TRACE("client 0x%x: glClearColor %g %g %g %g\n", client, gh_f(a[0]), gh_f(a[1]),
                 gh_f(a[2]), gh_f(a[3]));
        glClearColor(gh_f(a[0]), gh_f(a[1]), gh_f(a[2]), gh_f(a[3]));
        break;
    case GLH_VERTEX_ATTRIB4F:
        GH_TRACE("client 0x%x: glVertexAttrib4f %u %g %g %g %g\n", client, a[0],
                 gh_f(a[1]), gh_f(a[2]), gh_f(a[3]), gh_f(a[4]));
        glVertexAttrib4f(a[0], gh_f(a[1]), gh_f(a[2]), gh_f(a[3]), gh_f(a[4]));
        break;
    case GLH_CLEAR:
        GH_TRACE("client 0x%x: glClear mask 0x%x\n", client, a[0]);
        glClear(a[0]);
        break;
    case GLH_ENABLE:
        glEnable(a[0]);
        break;
    case GLH_DISABLE:
        glDisable(a[0]);
        break;
    case GLH_BLEND_FUNC:
        glBlendFunc(a[0], a[1]);
        break;
    case GLH_BLEND_FUNC_SEPARATE:
        glBlendFuncSeparate(a[0], a[1], a[2], a[3]);
        break;
    case GLH_DEPTH_FUNC:
        glDepthFunc(a[0]);
        break;
    case GLH_SCISSOR:
        glScissor(a[0], a[1], a[2], a[3]);
        break;
    case GLH_VIEWPORT:
        glViewport(a[0], a[1], a[2], a[3]);
        break;
    case GLH_LINE_WIDTH:
        glLineWidth(gh_f(a[0]));
        break;
    case GLH_PIXEL_STORE:
        glPixelStorei(a[0], a[1]);
        break;
    case GLH_ACTIVE_TEXTURE:
        glActiveTexture(a[0]);
        break;
    case GLH_GET_ERROR:
        r = glGetError();
        break;
    case GLH_CREATE_SHADER:
        r = glCreateShader(a[0]);
        break;
    case GLH_SHADER_SOURCE: {
        GLint type = 0;
        char *t;
        const char *ts;

        glGetShaderiv(a[0], GL_SHADER_TYPE, &type);
        t = gh_translate_shader(type, in_len ? (const char *)in : "");
        ts = t;
        glShaderSource(a[0], 1, &ts, NULL);
        g_free(t);
        break;
    }
    case GLH_COMPILE_SHADER: {
        GLint ok = 0;

        glCompileShader(a[0]);
        glGetShaderiv(a[0], GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[1024] = "";
            glGetShaderInfoLog(a[0], sizeof(log), NULL, log);
            fprintf(stderr, "gles_host: shader %u compile FAILED: %s\n", a[0], log);
        }
        break;
    }
    case GLH_DELETE_SHADER:
        glDeleteShader(a[0]);
        break;
    case GLH_CREATE_PROGRAM:
        r = glCreateProgram();
        break;
    case GLH_ATTACH_SHADER:
        glAttachShader(a[0], a[1]);
        break;
    case GLH_BIND_ATTRIB_LOCATION: {
        char name[128];

        snprintf(name, sizeof(name), "%.*s", (int)MIN(in_len, sizeof(name) - 1),
                 (const char *)in);
        glBindAttribLocation(a[0], a[1], name);
        break;
    }
    case GLH_LINK_PROGRAM: {
        GLint ok = 0;

        glLinkProgram(a[0]);
        glGetProgramiv(a[0], GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[1024] = "";
            glGetProgramInfoLog(a[0], sizeof(log), NULL, log);
            fprintf(stderr, "gles_host: program %u link FAILED: %s\n", a[0], log);
        }
        break;
    }
    case GLH_USE_PROGRAM:
        glUseProgram(a[0]);
        break;
    case GLH_DELETE_PROGRAM:
        glDeleteProgram(a[0]);
        break;
    case GLH_GET_SHADERIV: {
        GLint v = 0;

        glGetShaderiv(a[0], a[1], &v);
        r = v;
        break;
    }
    case GLH_GET_PROGRAMIV: {
        GLint v = 0;

        glGetProgramiv(a[0], a[1], &v);
        r = v;
        break;
    }
    case GLH_GET_SHADER_INFO_LOG:
    case GLH_GET_PROGRAM_INFO_LOG: {
        GLsizei n = 0;
        size_t cap = MIN((size_t)a[1], out_cap);

        if (out && cap) {
            if (op == GLH_GET_SHADER_INFO_LOG) {
                glGetShaderInfoLog(a[0], cap, &n, out);
            } else {
                glGetProgramInfoLog(a[0], cap, &n, out);
            }
        }
        r = n;
        break;
    }
    case GLH_GET_UNIFORM_LOCATION:
    case GLH_GET_ATTRIB_LOCATION: {
        char name[128];

        snprintf(name, sizeof(name), "%.*s", (int)MIN(in_len, sizeof(name) - 1),
                 (const char *)in);
        r = op == GLH_GET_UNIFORM_LOCATION ? glGetUniformLocation(a[0], name)
                                           : glGetAttribLocation(a[0], name);
        break;
    }
    case GLH_UNIFORM4FV:
        if (in_len >= (size_t)a[1] * 16) {
            glUniform4fv(a[0], a[1], in);
        }
        break;
    case GLH_UNIFORM_MATRIX4FV:
        if (in_len >= (size_t)a[1] * 64) {
            glUniformMatrix4fv(a[0], a[1], a[2] ? GL_TRUE : GL_FALSE, in);
        }
        break;
    case GLH_GEN_BUFFERS:
        if (out && out_cap >= a[0] * 4) {
            glGenBuffers(a[0], out);
        }
        break;
    case GLH_BIND_BUFFER:
        glBindBuffer(a[0], a[1]);
        if (a[0] == GL_ARRAY_BUFFER) {
            c->app_vbo = a[1];
        } else if (a[0] == GL_ELEMENT_ARRAY_BUFFER) {
            c->app_ebo = a[1];
        }
        break;
    case GLH_BUFFER_DATA:
        glBufferData(a[0], a[1], in_len ? in : NULL, a[2]);
        break;
    case GLH_DELETE_BUFFERS:
        if (in_len >= a[0] * 4) {
            glDeleteBuffers(a[0], in);
        }
        break;
    case GLH_ENABLE_ATTRIB:
        glEnableVertexAttribArray(a[0]);
        break;
    case GLH_DISABLE_ATTRIB:
        glDisableVertexAttribArray(a[0]);
        break;
    case GLH_ATTRIB_POINTER_VBO:
        glVertexAttribPointer(a[0], a[1], a[2], a[3], a[4],
                              (const void *)(uintptr_t)a[5]);
        break;
    case GLH_DRAW_ARRAYS:
        gh_setup_client_attrs(c, in, in_len, a[3]);
        glDrawArrays(a[0], a[1], a[2]);
        glBindBuffer(GL_ARRAY_BUFFER, c->app_vbo);
        break;
    case GLH_DRAW_ELEMENTS: {
        size_t used = gh_setup_client_attrs(c, in, in_len, a[5]);

        if (a[3]) {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, c->tmp_ebo);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, a[6],
                         (const uint8_t *)in + used, GL_STREAM_DRAW);
            glDrawElements(a[0], a[1], a[2], NULL);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, c->app_ebo);
        } else {
            glDrawElements(a[0], a[1], a[2], (const void *)(uintptr_t)a[4]);
        }
        glBindBuffer(GL_ARRAY_BUFFER, c->app_vbo);
        break;
    }
    case GLH_GEN_TEXTURES:
        if (out && out_cap >= a[0] * 4) {
            glGenTextures(a[0], out);
        }
        break;
    case GLH_DELETE_TEXTURES:
        if (in_len >= a[0] * 4) {
            glDeleteTextures(a[0], in);
        }
        break;
    case GLH_BIND_TEXTURE:
        glBindTexture(a[0], a[1]);
        break;
    case GLH_TEX_PARAMETERI:
        glTexParameteri(a[0], a[1], a[2]);
        break;
    case GLH_TEX_IMAGE2D: {
        GLenum pf;
        const GLint *swz;
        GLenum ifmt = gh_ifmt(a[6], a[7], &pf, &swz);

        if (gh_trace > 0 && in_len >= 4 && a[3] * a[4] >= 1000) {
            const uint8_t *p = in;
            size_t k, ch[4] = { 0 }, mx[4] = { 0 };

            for (k = 0; k + 4 <= in_len; k += 4) {
                int j;

                for (j = 0; j < 4; j++) {
                    ch[j] += p[k + j] != 0;
                    mx[j] = MAX(mx[j], p[k + j]);
                }
            }
            GH_TRACE("client 0x%x: TEXIMG %ux%u fmt=0x%x type=0x%x nonzero R/G/B/A %zu/%zu/%zu/%zu max %zu/%zu/%zu/%zu\n",
                     client, a[3], a[4], a[6], a[7], ch[0], ch[1], ch[2], ch[3],
                     mx[0], mx[1], mx[2], mx[3]);
        }
        glTexImage2D(a[0], a[1], ifmt, a[3], a[4], 0, pf, a[7],
                     in_len ? in : NULL);
        if (swz) {
            glTexParameteriv(a[0], GL_TEXTURE_SWIZZLE_RGBA, swz);
        }
        break;
    }
    case GLH_TEX_SUBIMAGE2D: {
        GLenum pf;
        const GLint *swz;

        gh_ifmt(a[6], a[7], &pf, &swz);
        if (in_len) {
            glTexSubImage2D(a[0], a[1], a[2], a[3], a[4], a[5], pf, a[7], in);
        }
        break;
    }
    case GLH_GEN_FRAMEBUFFERS:
        if (out && out_cap >= a[0] * 4) {
            glGenFramebuffers(a[0], out);
        }
        break;
    case GLH_DELETE_FRAMEBUFFERS:
        if (in_len >= a[0] * 4) {
            glDeleteFramebuffers(a[0], in);
        }
        break;
    case GLH_GEN_RENDERBUFFERS:
        if (out && out_cap >= a[0] * 4) {
            glGenRenderbuffers(a[0], out);
        }
        break;
    case GLH_DELETE_RENDERBUFFERS:
        if (in_len >= a[0] * 4) {
            glDeleteRenderbuffers(a[0], in);
        }
        break;
    case GLH_BIND_FRAMEBUFFER:
        glBindFramebuffer(a[0], a[1] ? a[1] : c->fbo);
        break;
    case GLH_BIND_RENDERBUFFER:
        glBindRenderbuffer(a[0], a[1]);
        break;
    case GLH_RENDERBUFFER_STORAGE:
        glRenderbufferStorage(a[0], a[1], a[2], a[3]);
        break;
    case GLH_FRAMEBUFFER_TEXTURE2D:
        glFramebufferTexture2D(a[0], a[1], a[2], a[3], a[4]);
        break;
    case GLH_FRAMEBUFFER_RENDERBUFFER:
        glFramebufferRenderbuffer(a[0], a[1], a[2], a[3]);
        break;
    case GLH_CHECK_FRAMEBUFFER_STATUS:
        r = glCheckFramebufferStatus(a[0]);
        break;
    case GLH_READ_PIXELS:
        if (out && out_cap) {
            glReadPixels(a[0], a[1], a[2], a[3], a[4], a[5], out);
        }
        break;
    default:
        rc = -2;
        break;
    }
    qemu_mutex_unlock(&gh_lock);
    if (ret) {
        *ret = r;
    }
    return rc;
}


/*
 * Compose the displayed frame from all clients' latest snapshots.
 *
 * ORDER POLICY (isolated here so it is easy to replace): layers are stacked
 * in order of client first-seen (first = bottom), alpha-over blended
 * (straight alpha) onto a transparent background; the real alpha is kept in
 * the output because the DSS alpha blender mixes it with its video layers.
 * Layers whose size differs from the first snapshot's are skipped.
 * Lock held.  Returns bytes written (0 if dst too small / no layers).
 */
static size_t gh_compose(uint8_t *dst, size_t cap, uint32_t *w, uint32_t *h)
{
    GhClient *base = NULL;
    size_t n, i;
    guint k;

    for (k = 0; k < gh_clients->len; k++) {
        GhClient *c = g_ptr_array_index(gh_clients, k);
        if (c->snap) {
            base = c;
            break;
        }
    }
    if (!base) {
        return 0;
    }
    n = (size_t)base->snap_w * base->snap_h * 4;
    if (cap < n) {
        return 0;
    }
    memset(dst, 0, n);                      /* transparent black */
    for (k = 0; k < gh_clients->len; k++) {
        GhClient *c = g_ptr_array_index(gh_clients, k);

        if (!c->snap || c->snap_w != base->snap_w || c->snap_h != base->snap_h) {
            continue;
        }
        /* straight-alpha "over", keeping the accumulated alpha: the DSS blends the result
         * with its video layers, so the real alpha must reach the scanout buffer */
        for (i = 0; i < n; i += 4) {
            unsigned sa = c->snap[i + 3], da, oa;

            if (sa == 0) {
                continue;
            }
            da = dst[i + 3];
            if (sa == 255 || da == 0) {
                dst[i + 0] = c->snap[i + 2];
                dst[i + 1] = c->snap[i + 1];
                dst[i + 2] = c->snap[i + 0];
                dst[i + 3] = sa;
                continue;
            }
            oa = sa + da * (255 - sa) / 255;
            dst[i + 0] = (c->snap[i + 2] * sa * 255 + dst[i + 0] * da * (255 - sa)) / (oa * 255);
            dst[i + 1] = (c->snap[i + 1] * sa * 255 + dst[i + 1] * da * (255 - sa)) / (oa * 255);
            dst[i + 2] = (c->snap[i + 0] * sa * 255 + dst[i + 2] * da * (255 - sa)) / (oa * 255);
            dst[i + 3] = oa;
        }
    }
    *w = base->snap_w;
    *h = base->snap_h;
    return n;
}

/* see gles_wire.h; GLH_GUEST_FB / GLH_DISCONNECT keep the per-client lists */
int gles_host_guest_fb(uint64_t pa)
{
    int found = 0;
    guint k;
    unsigned j;

    g_once(&gh_once, gh_init_once, NULL);
    qemu_mutex_lock(&gh_lock);
    for (k = 0; k < gh_clients->len && !found; k++) {
        GhClient *c = g_ptr_array_index(gh_clients, k);

        for (j = 0; j < c->ngfb; j++) {
            if (pa >= c->gfb_pa[j] && pa < c->gfb_pa[j] + c->gfb_len[j]) {
                found = 1;
                break;
            }
        }
    }
    qemu_mutex_unlock(&gh_lock);
    return found;
}

/*
 * Compose only when some client's snapshot slot changed: gh_compose() reads
 * nothing but c->snap / snap_w / snap_h, and the only writers of those
 * (GLH_SNAPSHOT, GLH_DISCONNECT) both bump gh_global_seq; clients are never
 * removed from gh_clients.  (Until 2026-12-13 there was also an unconditional
 * recompose every 250 ms "in case some future path forgets the bump"; it made
 * the display recompose the whole frame 4x/s while idle.  A new path that
 * changes a snapshot must bump gh_global_seq.)
 */
size_t gles_host_take_frame(uint32_t *last_seq, uint8_t *dst, size_t cap,
                            uint32_t *w, uint32_t *h)
{
    size_t n = 0;

    g_once(&gh_once, gh_init_once, NULL);
    qemu_mutex_lock(&gh_lock);
    if (gh_global_seq != *last_seq) {
        n = gh_compose(dst, cap, w, h);
        if (n) {
            *last_seq = gh_global_seq;
        }
    }
    qemu_mutex_unlock(&gh_lock);
    return n;
}

#else /* !__APPLE__ */

int gles_host_guest_fb(uint64_t pa)
{
    return 0;
}

int gles_host_exec(uint32_t client, uint32_t op, const uint32_t *a, unsigned na,
                   const void *in, size_t in_len,
                   void *out, size_t out_cap, uint32_t *ret)
{
    return -1;
}

size_t gles_host_take_frame(uint32_t *last_seq, uint8_t *dst, size_t cap,
                            uint32_t *w, uint32_t *h)
{
    return 0;
}

#endif
