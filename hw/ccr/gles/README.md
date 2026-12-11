# ccr-gles device model

`gles_dev.c` is the QEMU side of a guest-offload GLES2/EGL device: an MMIO
command-submission register window (`gles_dev.h`) that a guest-side driver
writes a `GlhDevCmd` to, which `gles_host.c` executes synchronously against
a real host GL context and returns results from.

**The guest-side driver that talks to this device does not live in this
repo.** It's `ccr-dev`'s own concern (a different git repository: this
directory is the `qemu-ccr` submodule, checked out under `ccr-dev`'s
`third_party/`) -- see `libs/gles/` there, specifically its README, for the
real guest-side `libGLESv2.so.1`/`libEGL.so.1` that drop in for the vendor
shims and marshal every GL/EGL call across this exact device.

## What a guest library for this device needs to do

1. Fill a `GlhDevCmd` (`gles_dev.h`) -- opcode (see `gles_wire.h`'s enum,
   the actual portable wire format both sides agree on), up to
   `CCR_GLES_MAX_ARGS` 32-bit args, and optional input/output blob
   offsets/lengths -- in a buffer physically contiguous in guest memory
   (<= `CCR_GLES_MAX_BUF`, 16 MiB).
2. Map the 4 KiB MMIO window at `CCR_GLES_MMIO_BASE` device/strongly-ordered
   (uncached, non-bufferable) -- this matters: the device executes
   synchronously inline with the register write, so an ordinary cached
   mapping can let the write complete before the command buffer's contents
   actually reach memory the device reads from.
3. Flush the command buffer from the D-cache (or map it uncached) before
   writing `CCR_GLES_REG_CMD_ADDR` with its physical address; that write is
   what triggers execution. Invalidate before reading `ret`/`status`/the
   output blob back afterward.
4. There's no IRQ -- the register write only returns once the device is
   done, so there's nothing to wait for or poll.

`gles_dev.h` is written to be guest-includable as-is (only needs
`<stdint.h>`) specifically so a guest driver can `#include` it directly
rather than reimplement the struct layout by hand -- `ccr-dev`'s `libs/gles/`
keeps its own vendored copy (since it's a different git repository) and the
two must be kept byte-identical; that's called out in both copies' header
comments. The same is true of `gles_wire.h`, the actual GL/EGL call-opcode
enum and argument-marshalling convention, which `gles_hook.c` (the older,
alternative front-end: a PC-level trap on the vendor `libImgGLESv2`
addresses, used when no guest-side driver is installed) also implements
against, independent of this device.

If you're adding a *second* device of this kind for some other offloaded
guest API, this file -- and `ccr-dev`'s `libs/gles/README.md` as the worked
example of the guest side -- are the pattern to follow, not this specific
struct/opcode set.
