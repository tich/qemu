/*
 * Shared guest-side declarations for the ccr-gles replacement libs.
 * Internal API exported by libGLESv2.so.1 and used by libEGL.so.1.
 */
#ifndef CCR_GLES_GUEST_H
#define CCR_GLES_GUEST_H

#include <stdint.h>
#include <stddef.h>

#define CCR_EXPORT __attribute__((visibility("default")))

#pragma GCC visibility push(default)

/* Execute one wire op (no blobs). Returns the op's ret (0 if the device is
 * unavailable).  Exported by libGLESv2. */
uint32_t __ccr_gles_exec(uint32_t op, const uint32_t *args, unsigned nargs);

/* Name -> function pointer for eglGetProcAddress (gl* only). */
void *__ccr_gles_lookup(const char *name);

/* printf-style debug log, enabled by CCR_GLES_DEBUG (1 = stderr, /path = file) */
void __ccr_gles_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int __ccr_gles_debug_enabled(void);
uint32_t __ccr_gles_ncalls(void);

#pragma GCC visibility pop

#endif
