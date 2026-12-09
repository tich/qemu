# Guest-side GLES2/EGL libraries for the `ccr-gles` device

Drop-in replacements for the vendor shims `libGLESv2.so.1` and `libEGL.so.1`
(same SONAMEs, same exported `gl*`/`egl*` symbols). Every GL call is marshalled
in guest code (port of the logic in `../gles_hook.c`) into a command buffer and
submitted to the QEMU `ccr-gles` MMIO device (`../gles_dev.c`), which runs it on
the host renderer (`../gles_host.c`). Do NOT run this together with the old
PC-level hook in the same guest (the hook only fires for the vendor
libImgGLESv2 addresses, so with these libs installed it is simply inert, but
disable it anyway).

## Files
- `libGLESv2.c`, `gles_local.inc` -> `libGLESv2.so.1`: transport, marshalling,
  local queries (glGetString/glGetIntegerv/...), no-op stubs, `__ccr_gles_*`
  internals (exec/lookup/log/ncalls) used by libEGL and by `eglGetProcAddress`.
- `libEGL.c` -> `libEGL.so.1` (DT_NEEDED libGLESv2.so.1, libc.so.3): fake
  EGL 1.4.
- `ccr_gles_guest.h` internal API; `../gles_wire.h`, `../gles_dev.h` are
  included directly (single source of truth for opcodes/registers/struct).
- `build.sh`, `fixup_and_check.py` (post-link e_flags/phdr/section strip +
  verification vs. the vendor libs), `install_into_fs0.py`.

## Transport
- On first GL use (lazy, per process, mutex-protected) `libGLESv2` maps the
  device page at physical `CCR_GLES_MMIO_BASE` (0x70000000) with
  `mmap_device_memory(PROT_NOCACHE)`, checks ID 0x474c4553, and allocates a
  physically contiguous uncached buffer
  (`mmap64(MAP_PRIVATE|MAP_ANON|MAP_PHYS, PROT_NOCACHE)` + `mem_offset64`;
  tries 16 MiB, then 4 MiB, 1 MiB, 256 KiB).
- Buffer layout: `GlhDevCmd` (84 B) at 0, blobs from offset 96: in blob, then
  16-byte aligned out blob. `client = getpid()`. Execute = store the buffer's
  physical address to register 0x00; the device completes synchronously.
- Blobs that do not fit: textures (`glTexImage2D`/`glTexSubImage2D`) are split
  into empty `TEX_IMAGE2D` + row-strip `TEX_SUBIMAGE2D`; `glReadPixels` is read
  in row strips; everything else (glBufferData, client vertex arrays, shader
  source) records `GL_OUT_OF_MEMORY` (returned by the next `glGetError`) and is
  dropped. If the device/buffer cannot be set up all GL calls are silent no-ops.
- Locally generated errors (OOM, invalid enum for glShaderBinary...) are
  returned first by `glGetError`, then the host's error.

## What is implemented
- Marshalled (the 57 hook entry points): everything in `../gles_hook_table.inc`,
  plus `glTexParameterf/iv/fv` (-> TEX_PARAMETERI) and `glUniform4f`
  (-> UNIFORM4FV), `glGetVertexAttrib*` (tracked state).
- Local answers: `glGetString` (SGX530 strings; extensions =
  `GL_OES_rgb8_rgba8 GL_OES_depth24 GL_OES_element_index_uint
  GL_OES_packed_depth_stencil`, NO get_program_binary/IMG_shader_binary since
  HMI checks for `GL_OES_get_program_binary` and the host only takes GLSL
  source), `glGetIntegerv/Booleanv/Floatv` (limits + tracked bindings, viewport,
  scissor, pixel-store), `glGetShaderPrecisionFormat`, `glGetTexParameter*`
  (defaults).
- Stubs (log once, no effect): all other exported gl* (glUniform1i/1f/..., glIs*,
  glGenerateMipmap, stencil, depth mask, glBufferSubData, ...). The wire protocol
  has no op for them; unused by HMI/MM_AnimationService. Add wire ops first if
  needed (io-winmgr-gles2.so would use glUniform1i/1f etc.).
- EGL: 1 display, 1 config (RGBA8888, D24S8, window|pbuffer, ES2,
  NATIVE_VISUAL_ID=GF_FORMAT_BGRA8888 0x1420), 8 surfaces, 8 contexts.
  `eglCreateWindowSurface` ignores the KD window; size 800x480 or env
  `CCR_EGL_WIDTH`/`CCR_EGL_HEIGHT`. `eglMakeCurrent(ctx, window surf)` sends
  `GLH_INIT(w,h)`; `eglSwapBuffers` sends `GLH_SNAPSHOT` only if the process has a
  current context (so MM_AnimationService, which never makes one current, does
  not clobber HMI's frame) and then sleeps `CCR_EGL_SWAP_MS` (default 16) as a
  vsync stand-in. `eglGetProcAddress("gl*")` returns our functions (NULL for
  extensions such as glGetProgramBinaryOES). Pbuffers are fake (not rendered).
- Debug: `CCR_GLES_DEBUG=1` -> stderr, `CCR_GLES_DEBUG=/path` -> append to file.
  Logs init, device failures, each unimplemented entry point once, EGL errors.

## Build
    QNX_TARGET=/private/tmp/claude-501/s/357251304613/scratchpad/sdp/root/target/qnx6 ./build.sh
(`QNX_TARGET` defaults to that path; needs Apple clang, `ld.lld`, python3.)
Output `out/libGLESv2.so.1`, `out/libEGL.so.1` (gitignored). The script checks
SONAME, DT_NEEDED, that every undefined symbol exists in libc.so.3, and that all
vendor gl/egl exports are present. e_flags are forced to the vendor 0x05000002,
PT_ARM_EXIDX and the section table are dropped. Flags: armv7-a cortex-a8,
softfp/vfpv3-d16, `-Os`, sysv hash, 4 KiB pages, `-Bsymbolic`; no libgcc needed
(no division/64-bit math).
A host-side unit test of the marshalling (mock device via
`-DCCR_GLES_TEST_HOOK=fn`) was used during development; it is not part of the repo.

## Install / test (recipe; nothing here touches shared images by itself)
The QNX6 tools only do same-length in-place writes, so `install_into_fs0.py`
zero-pads each lib to the vendor size (libGLESv2 is 30408 of 30471 bytes - only
63 B slack! any growth needs a real QNX6 resize tool or dropping stubs/-Os tweaks).
1. `cp QNX/GM_Volt_22222221/fs0.img <scratch>/fs0_gles.img` (never patch fs0.img;
   or use `fs0_patched.img` if that is the working copy).
2. `python3 -I emulation_QNX/qemu-ccr/hw/ccr/gles/guest/install_into_fs0.py <scratch>/fs0_gles.img`
   (patches `/mp/usr/lib/libGLESv2.so{,.1}` and `libEGL.so{,.1}`; verified with
   `qnx6_read.py ... extract`).
3. Rebuild the disk: `python3 -I emulation_QNX/scripts/build_combined_image.py <boot_final.img> <scratch>/fs0_gles.img <out disk.img>`
   or, via ccrvm, add a build feature to `ccrvm.py` `build()` that calls the installer
   on the work-copy `fs0` right after `extract_member_to(fs0_src, "fs0.img", fs0)`.
4. Run QEMU with the `ccr-gles` device present at 0x70000000 and the PC-level hook off;
   with `CCR_GLES_DEBUG=/fs/rwdata/gles.log` exported in the HMI environment (e.g. a
   `startup_ccr.sh` edit) check the log for `cmd buffer ... at phys` and the
   `ccr-gles: new client <pid>` line in the QEMU log.
Note: the guest PA 0x70000000 must be mappable by the process (HMI runs as root;
needs PROCMGR_AID_MEM_PHYS), and `/mp/usr/lib` is where HMI resolves the libs.
Other libEGL users (libKD.so.1, io-winmgr-*.so, ase-DICluster uses libGLES_CM) also get
this libEGL; libKD only needs `eglGetConfigAttrib`.
