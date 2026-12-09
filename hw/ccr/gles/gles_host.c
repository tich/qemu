/*
 * GLES2 host renderer (macOS: CGL offscreen core-profile context).
 * See gles_wire.h for the interface this implements.
 *
 * Guest GLES2 is executed against a host OpenGL 3.2 core context rendering
 * into an offscreen FBO that plays the role of the EGL window surface.
 */
#include "qemu/osdep.h"
#include "qemu/thread.h"
#include "gles_wire.h"

#ifdef __APPLE__
#define GL_SILENCE_DEPRECATION 1
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>

static QemuMutex gh_lock;
static bool gh_lock_inited;
static CGLContextObj gh_ctx;
static bool gh_failed;
static GLuint gh_fbo, gh_color, gh_depth, gh_vao;
static uint32_t gh_w = 800, gh_h = 480;
static uint32_t gh_frames;
static uint8_t *gh_snap;        /* latest presented frame, RGBA top-down */
static uint32_t gh_snap_w, gh_snap_h, gh_snap_seq;

static bool gh_make_fbo(void)
{
    if (gh_fbo) {
        glDeleteFramebuffers(1, &gh_fbo);
        glDeleteTextures(1, &gh_color);
        glDeleteRenderbuffers(1, &gh_depth);
    }
    glGenFramebuffers(1, &gh_fbo);
    glGenTextures(1, &gh_color);
    glGenRenderbuffers(1, &gh_depth);
    glBindTexture(GL_TEXTURE_2D, gh_color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, gh_w, gh_h, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, NULL);
    glBindRenderbuffer(GL_RENDERBUFFER, gh_depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, gh_w, gh_h);
    glBindFramebuffer(GL_FRAMEBUFFER, gh_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, gh_color, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
                              GL_RENDERBUFFER, gh_depth);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

static bool gh_ensure(void)
{
    CGLPixelFormatAttribute attrs[] = {
        kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_3_2_Core,
        kCGLPFAColorSize, (CGLPixelFormatAttribute)24,
        kCGLPFAAlphaSize, (CGLPixelFormatAttribute)8,
        kCGLPFADepthSize, (CGLPixelFormatAttribute)24,
        kCGLPFAStencilSize, (CGLPixelFormatAttribute)8,
        (CGLPixelFormatAttribute)0
    };
    CGLPixelFormatObj pf;
    GLint npf;

    if (!gh_lock_inited) {
        qemu_mutex_init(&gh_lock);
        gh_lock_inited = true;
    }
    if (gh_failed) {
        return false;
    }
    if (gh_ctx) {
        CGLSetCurrentContext(gh_ctx);
        return true;
    }
    if (CGLChoosePixelFormat(attrs, &pf, &npf) != kCGLNoError || !pf ||
        CGLCreateContext(pf, NULL, &gh_ctx) != kCGLNoError) {
        fprintf(stderr, "gles_host: cannot create CGL context\n");
        gh_failed = true;
        return false;
    }
    CGLDestroyPixelFormat(pf);
    CGLSetCurrentContext(gh_ctx);
    glGenVertexArrays(1, &gh_vao);
    glBindVertexArray(gh_vao);
    if (!gh_make_fbo()) {
        fprintf(stderr, "gles_host: default FBO incomplete\n");
        gh_failed = true;
        return false;
    }
    fprintf(stderr, "gles_host: ready (%s / %s)\n", glGetString(GL_RENDERER),
            glGetString(GL_VERSION));
    return true;
}

static float gh_f(uint32_t bits)
{
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

static void gh_read_default(uint8_t *dst)
{
    uint32_t y;
    uint8_t *tmp = g_malloc(gh_w * gh_h * 4);

    glBindFramebuffer(GL_FRAMEBUFFER, gh_fbo);
    glFinish();
    glReadPixels(0, 0, gh_w, gh_h, GL_RGBA, GL_UNSIGNED_BYTE, tmp);
    for (y = 0; y < gh_h; y++) {          /* GL is bottom-up; emit top-down */
        memcpy(dst + y * gh_w * 4, tmp + (gh_h - 1 - y) * gh_w * 4, gh_w * 4);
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

static GLuint gh_tmp_vbo[16], gh_tmp_ebo, gh_app_vbo, gh_app_ebo;

/*
 * Upload the client-memory vertex attributes of one draw (one buffer per
 * attribute index, so attributes don't overwrite each other); returns the
 * number of blob bytes consumed.
 */
static size_t gh_setup_client_attrs(const uint8_t *p, size_t len, unsigned n)
{
    size_t off = 0;
    unsigned i;

    if (!gh_tmp_ebo) {
        glGenBuffers(16, gh_tmp_vbo);
        glGenBuffers(1, &gh_tmp_ebo);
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
        glBindBuffer(GL_ARRAY_BUFFER, gh_tmp_vbo[h.index]);
        glBufferData(GL_ARRAY_BUFFER, h.len, p + off, GL_STREAM_DRAW);
        glVertexAttribPointer(h.index, h.size, h.type, h.normalized, h.stride, NULL);
        off += dl;
    }
    glBindBuffer(GL_ARRAY_BUFFER, gh_app_vbo);
    return off;
}

int gles_host_exec(uint32_t op, const uint32_t *a, unsigned na,
                   const void *in, size_t in_len,
                   void *out, size_t out_cap, uint32_t *ret)
{
    int rc = 0;
    uint32_t r = 0;
    uint32_t zero[GLH_MAX_ARGS] = { 0 };

    if (ret) {
        *ret = 0;
    }
    if (!gh_ensure()) {
        return -1;
    }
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
    CGLSetCurrentContext(gh_ctx);
    switch (op) {
    case GLH_NOP:
        break;
    case GLH_INIT:
        if (a[0] && a[1] && (a[0] != gh_w || a[1] != gh_h)) {
            gh_w = a[0];
            gh_h = a[1];
            gh_make_fbo();
        }
        break;
    case GLH_SNAPSHOT:
        g_free(gh_snap);
        gh_snap = g_malloc((size_t)gh_w * gh_h * 4);
        gh_read_default(gh_snap);
        gh_snap_w = gh_w;
        gh_snap_h = gh_h;
        gh_snap_seq++;
        break;
    case GLH_PRESENT:
        if (out && out_cap >= (size_t)gh_w * gh_h * 4) {
            gh_read_default(out);
        }
        r = gh_w | (gh_h << 16);
        gh_frames++;
        break;
    case GLH_CLEAR_COLOR:
        glClearColor(gh_f(a[0]), gh_f(a[1]), gh_f(a[2]), gh_f(a[3]));
        break;
    case GLH_CLEAR:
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
            gh_app_vbo = a[1];
        } else if (a[0] == GL_ELEMENT_ARRAY_BUFFER) {
            gh_app_ebo = a[1];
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
        gh_setup_client_attrs(in, in_len, a[3]);
        glDrawArrays(a[0], a[1], a[2]);
        glBindBuffer(GL_ARRAY_BUFFER, gh_app_vbo);
        break;
    case GLH_DRAW_ELEMENTS: {
        size_t used = gh_setup_client_attrs(in, in_len, a[5]);

        if (a[3]) {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gh_tmp_ebo);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, a[6],
                         (const uint8_t *)in + used, GL_STREAM_DRAW);
            glDrawElements(a[0], a[1], a[2], NULL);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gh_app_ebo);
        } else {
            glDrawElements(a[0], a[1], a[2], (const void *)(uintptr_t)a[4]);
        }
        glBindBuffer(GL_ARRAY_BUFFER, gh_app_vbo);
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
        glBindFramebuffer(a[0], a[1] ? a[1] : gh_fbo);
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


size_t gles_host_take_frame(uint32_t *last_seq, uint8_t *dst, size_t cap,
                            uint32_t *w, uint32_t *h)
{
    size_t n = 0, i;

    if (!gh_lock_inited) {
        return 0;
    }
    qemu_mutex_lock(&gh_lock);
    if (gh_snap && gh_snap_seq != *last_seq &&
        cap >= (size_t)gh_snap_w * gh_snap_h * 4) {
        n = (size_t)gh_snap_w * gh_snap_h * 4;
        for (i = 0; i < n; i += 4) {
            dst[i + 0] = gh_snap[i + 2];    /* B */
            dst[i + 1] = gh_snap[i + 1];    /* G */
            dst[i + 2] = gh_snap[i + 0];    /* R */
            dst[i + 3] = 0xff;
        }
        *w = gh_snap_w;
        *h = gh_snap_h;
        *last_seq = gh_snap_seq;
    }
    qemu_mutex_unlock(&gh_lock);
    return n;
}

#else /* !__APPLE__ */

int gles_host_exec(uint32_t op, const uint32_t *a, unsigned na,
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
