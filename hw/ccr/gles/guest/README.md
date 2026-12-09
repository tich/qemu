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
- `libEGL.c` -> `libEGL.so.1` (DT_NEEDED libc.so.3 only): PASS-THROUGH WRAPPER over the
  vendor libEGL (see "EGL wrapper"). `patch_vendor_egl.py` makes the renamed vendor copy
  `out/libEGLv.so.1`.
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
- EGL: see "EGL wrapper" below (the earlier fake EGL was dropped: the vendor libEGL creates the
  io-winmgr window that makes the guest bring up the display).
- Debug: `CCR_GLES_DEBUG=1` -> stderr, `CCR_GLES_DEBUG=/path` -> append to file.
  Logs init, device failures, each unimplemented entry point once, EGL errors.

## EGL wrapper (libEGL.so.1 + libEGLv.so.1)
- `libEGL.so.1` (ours, SONAME libEGL.so.1) exports all 34 vendor `egl*` functions plus the data
  symbols `_gles1_fntbl/_gles1_cm_fntbl/_gles2_fntbl/_vg_fntbl` (imported by the vendor
  libGLESv1_CM/CL, libOpenVG, libGLESv2); the vendor-internal `__khr*/__egl*/_egl_fntbl/egl_disp_list`
  are NOT exported (the vendor lib only references them itself; its PLT never calls its own public
  egl*, so there is no recursion). Users checked by scanning fs0_extracted: HMI (elf_0x21def000),
  MM_AnimationServiceUnified (elf_0x20225400), elf_0x272d6800, libKD (eglGetConfigAttrib only),
  io-winmgr-{gf,gles2,wfd}, ase-DICluster (via GLES_CM, hence the fntbl data symbols).
- The original vendor lib is installed as `/mp/usr/lib/libEGLv.so.1` with its DT_SONAME changed
  in place to `libEGLv.so1` (same length, 11 B; the only occurrence of the old name in the file).
  The wrapper `dlopen`s it lazily (RTLD_NOW|RTLD_LOCAL): first the sibling path from `dladdr`, then
  `libEGLv.so.1` via the search path, then /fs/mp/usr/lib, /mp/usr/lib, /usr/lib. The distinct
  SONAME means a loader matching dlopen requests against loaded objects by SONAME (or name) cannot
  mistake it for the already loaded wrapper (SONAME libEGL.so.1). All egl calls resolve with `dlsym`
  (cached); if missing they return 0/NULL (eglGetError: EGL_NOT_INITIALIZED) and log.
- Additions: `eglCreateWindowSurface` -> vendor call, then vendor `eglQuerySurface` WIDTH/HEIGHT
  (fallback 800x480) -> `GLH_INIT(w,h)` (only if the size differs from this process's last INIT);
  `eglSwapBuffers` -> vendor call, then `GLH_SNAPSHOT` for window surfaces created in this process
  (+ optional sleep `CCR_EGL_SWAP_MS`, default 0); `eglGetProcAddress("gl*")` -> our libGLESv2
  (`__ccr_gles_lookup`, NULL for names containing "Binary"), other names -> vendor.
- The wrapper has no link dependency on libGLESv2: it finds `__ccr_gles_exec/__ccr_gles_lookup` with
  `dlsym(RTLD_DEFAULT)` (or an already-loaded libGLESv2 via RTLD_NOLOAD); processes without our
  libGLESv2 never send INIT/SNAPSHOT. Debug log: `CCR_GLES_DEBUG` as for libGLESv2 (own writer).
- Size: wrapper ~10.5 KB (fits the 45377 B vendor slot, zero-padded); the vendor copy is a NEW file.

## Build
    QNX_TARGET=/private/tmp/claude-501/s/357251304613/scratchpad/sdp/root/target/qnx6 ./build.sh
(`QNX_TARGET` defaults to that path; needs Apple clang, `ld.lld`, python3.)
Output `out/libGLESv2.so.1`, `out/libEGL.so.1`, `out/libEGLv.so.1` (gitignored). The script checks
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
   (patches `/mp/usr/lib/libGLESv2.so{,.1}` and `libEGL.so{,.1}` in place, and ADDS the renamed
   vendor libEGL as `/mp/usr/lib/libEGLv.so.1` via `scripts/qnx6_add_file.add_file`; the vendor
   bytes are read from the image before overwriting. Aborts without touching the image if
   qnx6_add_file.py is missing. Run it once per fresh copy of fs0.)
3. Rebuild the disk: `python3 -I emulation_QNX/scripts/build_combined_image.py <boot_final.img> <scratch>/fs0_gles.img <out disk.img>`
   or, via ccrvm, add a build feature to `ccrvm.py` `build()` that calls the installer
   on the work-copy `fs0` right after `extract_member_to(fs0_src, "fs0.img", fs0)`.
4. Run QEMU with the `ccr-gles` device present at 0x70000000 and the PC-level hook off;
   with `CCR_GLES_DEBUG=/fs/rwdata/gles.log` exported in the HMI environment (e.g. a
   `startup_ccr.sh` edit) check the log for `cmd buffer ... at phys` and the
   `ccr-gles: new client <pid>` line in the QEMU log.
Note: the guest PA 0x70000000 must be mappable by the process (HMI runs as root;
needs PROCMGR_AID_MEM_PHYS), and `/mp/usr/lib` is where HMI resolves the libs.

