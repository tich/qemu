/*
 * Locally-answered / unsupported GLES2 entry points.  #included at the end of
 * libGLESv2.c (shares its static state).
 */

/* ---- errors ---- */
EXPORT GLenum glGetError(void)
{
    uint32_t e;

    pthread_mutex_lock(&g_mu);
    e = g_err;
    g_err = 0;
    pthread_mutex_unlock(&g_mu);
    if (e) {
        return e;
    }
    return XA(GLH_GET_ERROR, 0);
}

/* ---- strings ---- */
EXPORT const GLubyte *glGetString(GLenum name)
{
    switch (name) {
    case GL_VENDOR:
        return (const GLubyte *)"Imagination Technologies";
    case GL_RENDERER:
        return (const GLubyte *)"PowerVR SGX 530";
    case GL_VERSION:
        return (const GLubyte *)"OpenGL ES 2.0";
    case GL_SHADING_LANGUAGE_VERSION:
        return (const GLubyte *)"OpenGL ES GLSL ES 1.00";
    case GL_EXTENSIONS:
        /* deliberately without GL_OES_get_program_binary / IMG_shader_binary:
         * the host renderer only accepts GLSL source. */
        return (const GLubyte *)"GL_OES_rgb8_rgba8 GL_OES_depth24 "
                                "GL_OES_element_index_uint "
                                "GL_OES_packed_depth_stencil ";
    default:
        set_err(GL_INVALID_ENUM);
        return NULL;
    }
}

/* ---- integer state ---- */
static int local_geti(GLenum pname, int32_t *o)
{
    switch (pname) {
    case 0x0D33: o[0] = 2048; return 1;     /* MAX_TEXTURE_SIZE */
    case 0x0D3A: o[0] = o[1] = 2048; return 2; /* MAX_VIEWPORT_DIMS */
    case 0x851C: o[0] = 2048; return 1;     /* MAX_CUBE_MAP_TEXTURE_SIZE */
    case 0x84E8: o[0] = 2048; return 1;     /* MAX_RENDERBUFFER_SIZE */
    case 0x8869: o[0] = 16; return 1;       /* MAX_VERTEX_ATTRIBS */
    case 0x8872: o[0] = 8; return 1;        /* MAX_TEXTURE_IMAGE_UNITS */
    case 0x8B4C: o[0] = 0; return 1;        /* MAX_VERTEX_TEXTURE_IMAGE_UNITS */
    case 0x8B4D: o[0] = 8; return 1;        /* MAX_COMBINED_TEXTURE_IMAGE_UNITS */
    case 0x8DFB: o[0] = 128; return 1;      /* MAX_VERTEX_UNIFORM_VECTORS */
    case 0x8DFC: o[0] = 8; return 1;        /* MAX_VARYING_VECTORS */
    case 0x8DFD: o[0] = 64; return 1;       /* MAX_FRAGMENT_UNIFORM_VECTORS */
    case 0x86A2: o[0] = 0; return 1;        /* NUM_COMPRESSED_TEXTURE_FORMATS */
    case 0x86A3: return 0;                  /* COMPRESSED_TEXTURE_FORMATS (none) */
    case 0x8DF9: o[0] = 0; return 1;        /* NUM_SHADER_BINARY_FORMATS */
    case 0x8DF8: return 0;                  /* SHADER_BINARY_FORMATS */
    case 0x87FE: o[0] = 0; return 1;        /* NUM_PROGRAM_BINARY_FORMATS_OES */
    case 0x8DFA: o[0] = 1; return 1;        /* SHADER_COMPILER */
    case 0x0D50: o[0] = 4; return 1;        /* SUBPIXEL_BITS */
    case 0x0D52: case 0x0D53: case 0x0D54: case 0x0D55:
        o[0] = 8; return 1;                 /* RED/GREEN/BLUE/ALPHA_BITS */
    case 0x0D56: o[0] = 24; return 1;       /* DEPTH_BITS */
    case 0x0D57: o[0] = 8; return 1;        /* STENCIL_BITS */
    case 0x8B9A: o[0] = 0x1401; return 1;   /* IMPLEMENTATION_COLOR_READ_TYPE */
    case 0x8B9B: o[0] = 0x1908; return 1;   /* IMPLEMENTATION_COLOR_READ_FORMAT */
    case 0x0CF5: o[0] = gh_unpack_align; return 1;
    case 0x0D05: o[0] = gh_pack_align; return 1;
    case 0x8894: o[0] = gh_array_buf; return 1;
    case 0x8895: o[0] = gh_elem_buf; return 1;
    }
    switch (pname) {
    case 0x8CA6: o[0] = gh_fbo; return 1;   /* FRAMEBUFFER_BINDING */
    case 0x8CA7: o[0] = gh_rbo; return 1;   /* RENDERBUFFER_BINDING */
    case 0x8B8D: o[0] = gh_prog; return 1;  /* CURRENT_PROGRAM */
    case 0x84E0: o[0] = gh_active_tex; return 1;
    case 0x8069:                            /* TEXTURE_BINDING_2D */
        o[0] = (gh_active_tex >= 0x84C0 && gh_active_tex < 0x84E0)
                   ? gh_tex2d[gh_active_tex - 0x84C0] : 0;
        return 1;
    case 0x0BA2: memcpy(o, gh_viewport, 16); return 4;     /* VIEWPORT */
    case 0x0C10: memcpy(o, gh_scissor, 16); return 4;      /* SCISSOR_BOX */
    case 0x846E: case 0x846D:               /* ALIASED_LINE_WIDTH_RANGE / POINT_SIZE_RANGE */
        o[0] = 1; o[1] = 1; return 2;
    }
    return -1;
}

EXPORT void glGetIntegerv(GLenum pname, GLint *v)
{
    int32_t o[4] = { 0, 0, 0, 0 };
    int n = local_geti(pname, o);

    if (!v) {
        return;
    }
    if (n < 0) {
        LOG_ONCE("glGetIntegerv(0x%x): unknown pname, returning 0", pname);
        v[0] = 0;
        return;
    }
    memcpy(v, o, (size_t)n * 4);
}

EXPORT void glGetBooleanv(GLenum pname, GLboolean *v)
{
    int32_t o[4] = { 0, 0, 0, 0 };
    int n = local_geti(pname, o), i;

    if (!v) {
        return;
    }
    if (n < 0) {
        LOG_ONCE("glGetBooleanv(0x%x): unknown pname, returning false", pname);
        v[0] = 0;
        return;
    }
    for (i = 0; i < n; i++) {
        v[i] = o[i] != 0;
    }
}

EXPORT void glGetFloatv(GLenum pname, GLfloat *v)
{
    int32_t o[4] = { 0, 0, 0, 0 };
    int n = local_geti(pname, o), i;

    if (!v) {
        return;
    }
    if (n < 0) {
        LOG_ONCE("glGetFloatv(0x%x): unknown pname, returning 0", pname);
        v[0] = 0;
        return;
    }
    for (i = 0; i < n; i++) {
        v[i] = (GLfloat)o[i];
    }
}

EXPORT void glGetShaderPrecisionFormat(GLenum shader, GLenum prec, GLint *range,
                                       GLint *precision)
{
    GLint r0, r1, p;

    switch (prec) {
    case 0x8DF0: case 0x8DF1: r0 = r1 = 15; p = 10; break;   /* low/medium float */
    case 0x8DF2: r0 = r1 = 127; p = 23; break;               /* high float */
    case 0x8DF3: case 0x8DF4: r0 = r1 = 15; p = 0; break;    /* low/medium int */
    case 0x8DF5: r0 = 31; r1 = 30; p = 0; break;             /* high int */
    default:
        set_err(GL_INVALID_ENUM);
        return;
    }
    if (range) {
        range[0] = r0;
        range[1] = r1;
    }
    if (precision) {
        *precision = p;
    }
}

/* ---- texture parameter handling ---- */
EXPORT void glTexParameterf(GLenum t, GLenum p, GLfloat v)
{
    XA(GLH_TEX_PARAMETERI, t, p, (uint32_t)(int32_t)v);
}
EXPORT void glTexParameteriv(GLenum t, GLenum p, const GLint *v)
{
    if (v) {
        XA(GLH_TEX_PARAMETERI, t, p, v[0]);
    }
}
EXPORT void glTexParameterfv(GLenum t, GLenum p, const GLfloat *v)
{
    if (v) {
        XA(GLH_TEX_PARAMETERI, t, p, (uint32_t)(int32_t)v[0]);
    }
}
static GLint tex_param_default(GLenum p)
{
    switch (p) {
    case 0x2800: return 0x2601;     /* MAG_FILTER: LINEAR */
    case 0x2801: return 0x2702;     /* MIN_FILTER: NEAREST_MIPMAP_LINEAR */
    case 0x2802: case 0x2803: return 0x2901;    /* WRAP: REPEAT */
    default: return 0;
    }
}
EXPORT void glGetTexParameteriv(GLenum t, GLenum p, GLint *v)
{
    LOG_ONCE("glGetTexParameteriv: returning defaults (not tracked)");
    if (v) {
        *v = tex_param_default(p);
    }
}
EXPORT void glGetTexParameterfv(GLenum t, GLenum p, GLfloat *v)
{
    LOG_ONCE("glGetTexParameterfv: returning defaults (not tracked)");
    if (v) {
        *v = (GLfloat)tex_param_default(p);
    }
}

/* ---- vertex attrib queries (from tracked state) ---- */
static int attr_query(GLuint i, GLenum p, int32_t *o)
{
    if (i >= MAX_ATTRS) {
        set_err(GL_INVALID_VALUE);
        return 0;
    }
    switch (p) {
    case 0x8622: *o = gh_attr[i].enabled; return 1;
    case 0x8623: *o = gh_attr[i].size; return 1;
    case 0x8624: *o = gh_attr[i].stride; return 1;
    case 0x8625: *o = gh_attr[i].type; return 1;
    case 0x886A: *o = gh_attr[i].norm; return 1;
    case 0x889F: *o = 0; return 1;
    }
    set_err(GL_INVALID_ENUM);
    return 0;
}
EXPORT void glGetVertexAttribiv(GLuint i, GLenum p, GLint *v)
{
    int32_t o = 0;

    if (v && attr_query(i, p, &o)) {
        *v = o;
    }
}
EXPORT void glGetVertexAttribfv(GLuint i, GLenum p, GLfloat *v)
{
    int32_t o = 0;

    if (v && attr_query(i, p, &o)) {
        *v = (GLfloat)o;
    }
}
EXPORT void glGetVertexAttribPointerv(GLuint i, GLenum p, void **v)
{
    if (v && i < MAX_ATTRS) {
        *v = gh_attr[i].client ? (void *)gh_attr[i].ptr
                               : (void *)(uintptr_t)gh_attr[i].offset;
    }
}

/* ---- stubs: no wire op exists (log once, no effect) ---- */
#pragma clang diagnostic ignored "-Wstrict-prototypes"
#define STUB_V(name) EXPORT void name() { UNIMPL(); }
#define STUB_B(name) EXPORT GLboolean name() { UNIMPL(); return 0; }

STUB_V(glBlendColor)
STUB_V(glBlendEquation)
STUB_V(glBlendEquationSeparate)
STUB_V(glBufferSubData)
STUB_V(glClearDepthf)
STUB_V(glClearStencil)
STUB_V(glColorMask)
STUB_V(glCompressedTexImage2D)
STUB_V(glCompressedTexSubImage2D)
STUB_V(glCopyTexImage2D)
STUB_V(glCopyTexSubImage2D)
STUB_V(glCullFace)
STUB_V(glDepthMask)
STUB_V(glDepthRangef)
STUB_V(glDetachShader)
STUB_V(glFlush)
STUB_V(glFinish)
STUB_V(glFrontFace)
STUB_V(glGenerateMipmap)
STUB_V(glGetActiveAttrib)
STUB_V(glGetActiveUniform)
STUB_V(glGetAttachedShaders)
STUB_V(glGetBufferParameteriv)
STUB_V(glGetFramebufferAttachmentParameteriv)
STUB_V(glGetRenderbufferParameteriv)
STUB_V(glGetShaderSource)
STUB_V(glGetUniformfv)
STUB_V(glGetUniformiv)
STUB_V(glHint)
STUB_V(glPolygonOffset)
STUB_V(glReleaseShaderCompiler)
STUB_V(glSampleCoverage)
STUB_V(glStencilFunc)
STUB_V(glStencilFuncSeparate)
STUB_V(glStencilMask)
STUB_V(glStencilMaskSeparate)
STUB_V(glStencilOp)
STUB_V(glStencilOpSeparate)
STUB_V(glUniform1f)
STUB_V(glUniform1fv)
STUB_V(glUniform1i)
STUB_V(glUniform1iv)
STUB_V(glUniform2f)
STUB_V(glUniform2fv)
STUB_V(glUniform2i)
STUB_V(glUniform2iv)
STUB_V(glUniform3f)
STUB_V(glUniform3fv)
STUB_V(glUniform3i)
STUB_V(glUniform3iv)
STUB_V(glUniform4i)
STUB_V(glUniform4iv)
STUB_V(glUniformMatrix2fv)
STUB_V(glUniformMatrix3fv)
STUB_V(glValidateProgram)
STUB_V(glVertexAttrib1f)
STUB_V(glVertexAttrib1fv)
STUB_V(glVertexAttrib2f)
STUB_V(glVertexAttrib2fv)
STUB_V(glVertexAttrib3f)
STUB_V(glVertexAttrib3fv)
STUB_V(glVertexAttrib4f)
STUB_V(glVertexAttrib4fv)
STUB_B(glIsBuffer)
STUB_B(glIsEnabled)
STUB_B(glIsFramebuffer)
STUB_B(glIsProgram)
STUB_B(glIsRenderbuffer)
STUB_B(glIsShader)
STUB_B(glIsTexture)

/* ---- eglGetProcAddress support ---- */
#define GL_FUNCS(X) \
 X(glActiveTexture) X(glAttachShader) X(glBindAttribLocation) X(glBindBuffer) \
 X(glBindFramebuffer) X(glBindRenderbuffer) X(glBindTexture) X(glBlendColor) \
 X(glBlendEquation) X(glBlendEquationSeparate) X(glBlendFunc) \
 X(glBlendFuncSeparate) X(glBufferData) X(glBufferSubData) \
 X(glCheckFramebufferStatus) X(glClear) X(glClearColor) X(glClearDepthf) \
 X(glClearStencil) X(glColorMask) X(glCompileShader) X(glCompressedTexImage2D) \
 X(glCompressedTexSubImage2D) X(glCopyTexImage2D) X(glCopyTexSubImage2D) \
 X(glCreateProgram) X(glCreateShader) X(glCullFace) X(glDeleteBuffers) \
 X(glDeleteFramebuffers) X(glDeleteProgram) X(glDeleteRenderbuffers) \
 X(glDeleteShader) X(glDeleteTextures) X(glDepthFunc) X(glDepthMask) \
 X(glDepthRangef) X(glDetachShader) X(glDisable) X(glDisableVertexAttribArray) \
 X(glDrawArrays) X(glDrawElements) X(glEnable) X(glEnableVertexAttribArray) \
 X(glFinish) X(glFlush) X(glFramebufferRenderbuffer) X(glFramebufferTexture2D) \
 X(glFrontFace) X(glGenBuffers) X(glGenerateMipmap) X(glGenFramebuffers) \
 X(glGenRenderbuffers) X(glGenTextures) X(glGetActiveAttrib) \
 X(glGetActiveUniform) X(glGetAttachedShaders) X(glGetAttribLocation) \
 X(glGetBooleanv) X(glGetBufferParameteriv) X(glGetError) X(glGetFloatv) \
 X(glGetFramebufferAttachmentParameteriv) X(glGetIntegerv) X(glGetProgramiv) \
 X(glGetProgramInfoLog) X(glGetRenderbufferParameteriv) X(glGetShaderiv) \
 X(glGetShaderInfoLog) X(glGetShaderPrecisionFormat) X(glGetShaderSource) \
 X(glGetString) X(glGetTexParameterfv) X(glGetTexParameteriv) \
 X(glGetUniformfv) X(glGetUniformiv) X(glGetUniformLocation) \
 X(glGetVertexAttribfv) X(glGetVertexAttribiv) X(glGetVertexAttribPointerv) \
 X(glHint) X(glIsBuffer) X(glIsEnabled) X(glIsFramebuffer) X(glIsProgram) \
 X(glIsRenderbuffer) X(glIsShader) X(glIsTexture) X(glLineWidth) \
 X(glLinkProgram) X(glPixelStorei) X(glPolygonOffset) X(glReadPixels) \
 X(glReleaseShaderCompiler) X(glRenderbufferStorage) X(glSampleCoverage) \
 X(glScissor) X(glShaderBinary) X(glShaderSource) X(glStencilFunc) \
 X(glStencilFuncSeparate) X(glStencilMask) X(glStencilMaskSeparate) \
 X(glStencilOp) X(glStencilOpSeparate) X(glTexImage2D) X(glTexParameterf) \
 X(glTexParameterfv) X(glTexParameteri) X(glTexParameteriv) X(glTexSubImage2D) \
 X(glUniform1f) X(glUniform1fv) X(glUniform1i) X(glUniform1iv) X(glUniform2f) \
 X(glUniform2fv) X(glUniform2i) X(glUniform2iv) X(glUniform3f) X(glUniform3fv) \
 X(glUniform3i) X(glUniform3iv) X(glUniform4f) X(glUniform4fv) X(glUniform4i) \
 X(glUniform4iv) X(glUniformMatrix2fv) X(glUniformMatrix3fv) \
 X(glUniformMatrix4fv) X(glUseProgram) X(glValidateProgram) X(glVertexAttrib1f) \
 X(glVertexAttrib1fv) X(glVertexAttrib2f) X(glVertexAttrib2fv) \
 X(glVertexAttrib3f) X(glVertexAttrib3fv) X(glVertexAttrib4f) \
 X(glVertexAttrib4fv) X(glVertexAttribPointer) X(glViewport)

#define DECL(n) extern void n();
#pragma clang diagnostic ignored "-Wincompatible-library-redeclaration"
#pragma clang diagnostic ignored "-Wmissing-prototypes"
typedef struct { const char *name; void *fn; } GlEntry;
#define ENT(n) { #n, (void *)n },
static const GlEntry gl_table[] = { GL_FUNCS(ENT) };

EXPORT void *__ccr_gles_lookup(const char *name)
{
    unsigned i;

    if (!name) {
        return NULL;
    }
    for (i = 0; i < sizeof(gl_table) / sizeof(gl_table[0]); i++) {
        if (!strcmp(gl_table[i].name, name)) {
            return gl_table[i].fn;
        }
    }
    return NULL;
}
