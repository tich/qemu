/*
 * GLES2 host-offload wire interface.
 *
 * This is the PORTABLE BOUNDARY between "something that observes or
 * implements GLES2 API calls for the guest" (front-end) and "the host
 * renderer that executes them" (gles_host.c).  Front-ends:
 *   1. gles_hook.c (target/arm/tcg): traps guest calls into libImgGLESv2 at
 *      the PC level (HLE) and marshals registers/guest memory into calls of
 *      gles_host_exec().
 *   2. (future) an MMIO/DMA device fed by a guest-side GL backend library
 *      that performs the same marshalling in guest code.
 * Either way a call is: opcode + up to GLH_MAX_ARGS 32-bit arguments (floats
 * are passed as their IEEE bit pattern) + one optional input blob (strings,
 * vertex/index/texture data copied out of guest memory by the front-end)
 * -> one 32-bit return value + one optional output blob.  The renderer never
 * touches guest memory; object names are host-allocated and returned to the
 * front-end, so the guest only ever sees host names.
 */
#ifndef HW_DISPLAY_GLES_WIRE_H
#define HW_DISPLAY_GLES_WIRE_H

#include <stdint.h>
#include <stddef.h>

#define GLH_MAX_ARGS 12

enum GlhOp {
    GLH_NOP = 0,
    GLH_INIT,           /* a0=width a1=height: (re)create the default framebuffer */
    GLH_PRESENT,        /* read back default fb as RGBA8 (top row first) into out;
                         * ret = width | height << 16 */
    GLH_SNAPSHOT,       /* latch the default fb as the "presented frame" (frame seq++) */
    /* state */
    GLH_CLEAR_COLOR,    /* a0..a3 = r,g,b,a (float bits) */
    GLH_CLEAR,          /* a0 = mask */
    GLH_ENABLE, GLH_DISABLE,            /* a0 = cap */
    GLH_BLEND_FUNC,                     /* a0=sfactor a1=dfactor */
    GLH_BLEND_FUNC_SEPARATE,            /* a0..a3 */
    GLH_DEPTH_FUNC,                     /* a0 */
    GLH_SCISSOR, GLH_VIEWPORT,          /* a0..a3 = x,y,w,h */
    GLH_LINE_WIDTH,                     /* a0 = float bits */
    GLH_PIXEL_STORE,                    /* a0=pname a1=param */
    GLH_ACTIVE_TEXTURE,                 /* a0 */
    GLH_GET_ERROR,                      /* ret = error */
    /* shaders / programs */
    GLH_CREATE_SHADER,                  /* a0=type ret=name */
    GLH_SHADER_SOURCE,                  /* a0=shader in=NUL-terminated source */
    GLH_COMPILE_SHADER,                 /* a0 */
    GLH_DELETE_SHADER,                  /* a0 */
    GLH_CREATE_PROGRAM,                 /* ret=name */
    GLH_ATTACH_SHADER,                  /* a0=prog a1=shader */
    GLH_BIND_ATTRIB_LOCATION,           /* a0=prog a1=index in=name */
    GLH_LINK_PROGRAM, GLH_USE_PROGRAM, GLH_DELETE_PROGRAM,  /* a0 */
    GLH_GET_SHADERIV, GLH_GET_PROGRAMIV,    /* a0=obj a1=pname ret=value */
    GLH_GET_SHADER_INFO_LOG, GLH_GET_PROGRAM_INFO_LOG, /* a0=obj a1=bufsize
                                          * out=log (NUL-terminated) ret=len */
    GLH_GET_UNIFORM_LOCATION, GLH_GET_ATTRIB_LOCATION, /* a0=prog in=name ret=loc */
    GLH_UNIFORM4FV,                     /* a0=loc a1=count in=floats */
    GLH_UNIFORM_MATRIX4FV,              /* a0=loc a1=count a2=transpose in=floats */
    /* buffers / vertex attributes */
    GLH_GEN_BUFFERS,                    /* a0=n out=names */
    GLH_BIND_BUFFER,                    /* a0=target a1=name */
    GLH_BUFFER_DATA,                    /* a0=target a1=size a2=usage in=data|empty */
    GLH_DELETE_BUFFERS,                 /* a0=n in=names */
    GLH_ENABLE_ATTRIB, GLH_DISABLE_ATTRIB,  /* a0=index */
    GLH_ATTRIB_POINTER_VBO,             /* a0=idx a1=size a2=type a3=norm a4=stride a5=offset */
    GLH_DRAW_ARRAYS,                    /* a0=mode a1=first a2=count a3=nclient
                                         * in=nclient client records (GlhClientAttr + data) */
    GLH_DRAW_ELEMENTS,                  /* a0=mode a1=count a2=type a3=idx_client(0/1)
                                         * a4=offset(vbo) a5=nclient a6=idx_len
                                         * in=client records, then index bytes if a3 */
    /* textures */
    GLH_GEN_TEXTURES, GLH_DELETE_TEXTURES,  /* a0=n; out names / in names */
    GLH_BIND_TEXTURE,                   /* a0=target a1=name */
    GLH_TEX_PARAMETERI,                 /* a0=target a1=pname a2=param */
    GLH_TEX_IMAGE2D,                    /* a0=target a1=level a2=ifmt a3=w a4=h a5=border
                                         * a6=format a7=type in=pixels|empty */
    GLH_TEX_SUBIMAGE2D,                 /* a0=target a1=level a2=x a3=y a4=w a5=h
                                         * a6=format a7=type in=pixels */
    /* framebuffers / renderbuffers */
    GLH_GEN_FRAMEBUFFERS, GLH_DELETE_FRAMEBUFFERS,
    GLH_GEN_RENDERBUFFERS, GLH_DELETE_RENDERBUFFERS,    /* a0=n; out names / in names */
    GLH_BIND_FRAMEBUFFER,               /* a0=target a1=name (0 = default surface) */
    GLH_BIND_RENDERBUFFER,              /* a0=target a1=name */
    GLH_RENDERBUFFER_STORAGE,           /* a0=target a1=fmt a2=w a3=h */
    GLH_FRAMEBUFFER_TEXTURE2D,          /* a0=target a1=attach a2=textarget a3=tex a4=level */
    GLH_FRAMEBUFFER_RENDERBUFFER,       /* a0=target a1=attach a2=rbtarget a3=rb */
    GLH_CHECK_FRAMEBUFFER_STATUS,       /* a0=target ret=status */
    GLH_READ_PIXELS,                    /* a0=x a1=y a2=w a3=h a4=fmt a5=type out=pixels */
    GLH_DISCONNECT,     /* this client is done presenting: drop its compositor layer now
                         * (sent by the guest shim on window-surface destroy; does not
                         * affect its GL context/object namespace, only c->snap). Appended
                         * at the end, not inserted earlier, so it never renumbers (and so
                         * breaks ABI with) any already-compiled guest binary's opcodes. */
    GLH_GUEST_FB,       /* a0=phys lo a1=phys hi a2=bytes: this client CPU-draws its window
                         * into the guest buffer at that physical range (EGL_KHR_lock_surface;
                         * the guest shim reports it when the app reads EGL_BITMAP_POINTER_KHR,
                         * e.g. MM_AnimationServiceUnified's welcome clip).  The DSS shows a
                         * guest video pipe whose base lies in such a range and hides the
                         * others (a GL client's own guest window buffer stays empty: it
                         * renders on the host).  Forgotten on GLH_DISCONNECT.  Appended at
                         * the end for the same ABI reason as GLH_DISCONNECT. */
    GLH_VERTEX_ATTRIB4F,/* a0=index a1..a4 = x,y,z,w (float bits): set the constant
                         * "current value" of a disabled generic vertex attribute.
                         * Appended at the end for the same ABI reason as GLH_DISCONNECT. */
};

/* Header of one client-memory vertex attribute record inside a draw blob.
 * Followed by `len` bytes of data (padded to 4).  `base` is the guest byte
 * offset corresponding to data[0] relative to the attribute pointer. */
typedef struct GlhClientAttr {
    uint32_t index, size, type, normalized, stride, len;
} GlhClientAttr;

/*
 * Execute one call on behalf of guest client `client` (pid; each client has
 * its own GL context/object namespace/default framebuffer).  Returns 0 on success, nonzero if the opcode is unknown
 * or the host renderer is unavailable.  *ret receives the call's return
 * value (GL return values, new object names, ...).
 */
int gles_host_exec(uint32_t client, uint32_t op, const uint32_t *args, unsigned nargs,
                   const void *in, size_t in_len,
                   void *out, size_t out_cap, uint32_t *ret);


/*
 * Copy the latest presented frame (see GLH_SNAPSHOT) as BGRA8 (little-endian
 * 0xAARRGGBB, i.e. the DISPC ARGB32 layout, alpha forced to 0xff) into dst
 * if its sequence number differs from *last_seq.  Returns the byte count
 * written (0 if there is no new frame or dst is too small).
 */
size_t gles_host_take_frame(uint32_t *last_seq, uint8_t *dst, size_t cap,
                            uint32_t *w, uint32_t *h);

/*
 * Nonzero if guest physical address `pa` lies in a window buffer that a live client
 * CPU-draws (GLH_GUEST_FB), i.e. a DSS video pipe scanning it out shows real content.
 */
int gles_host_guest_fb(uint64_t pa);

#endif
