#!/usr/bin/env python3
"""Install the built guest libs into a COPY of fs0.img (QNX6), in place.

The QNX6 tooling in emulation_QNX/scripts only supports same-length in-place
content patches, so each new lib must be <= the vendor file it replaces; it is
zero-padded (trailing bytes after the last ELF segment are ignored by the
loader) to exactly the vendor size.

    python3 -I install_into_fs0.py <fs0 copy> [--restore <orig fs0.img>]

Never run this on QNX/GM_Volt_22222221/fs0.img itself; work on a copy
(e.g. fs0_patched.img).  Targets (all names the loader may resolve):
  /mp/usr/lib/libGLESv2.so.1  <- out/libGLESv2.so.1   (also libGLESv2.so, same size)
  /mp/usr/lib/libEGL.so.1     <- out/libEGL.so.1       (also libEGL.so)
"""
import os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '../../../../../scripts'))
sys.path.insert(0, os.path.join(HERE, '../../../../scripts'))
from patch_qnx6_file import QNX6FS   # noqa: E402

TARGETS = [
    ('mp/usr/lib/libGLESv2.so.1', 'libGLESv2.so.1'),
    ('mp/usr/lib/libGLESv2.so', 'libGLESv2.so.1'),
]
# The fake libEGL is NOT installed by default: the vendor libEGL creates the real io-winmgr window
# surface, which is what makes the guest bring up the display (DSS).  Pass --with-egl to also
# replace it (only useful once the fake EGL can drive the display itself).
if '--with-egl' in sys.argv:
    sys.argv.remove('--with-egl')
    TARGETS += [('mp/usr/lib/libEGL.so.1', 'libEGL.so.1'), ('mp/usr/lib/libEGL.so', 'libEGL.so.1')]

def main():
    img = sys.argv[1]
    if os.path.basename(img) == 'fs0.img':
        sys.exit('refusing to patch fs0.img itself; use a copy')
    data = bytearray(open(img, 'rb').read())
    fs = QNX6FS(bytes(data))
    for path, lib in TARGETS:
        new = open(os.path.join(HERE, 'out', lib), 'rb').read()
        try:
            ino, inode = fs.lookup_path(path)
        except FileNotFoundError:
            print('skip (absent):', path)
            continue
        size = inode['size']
        if len(new) > size:
            sys.exit(f'{lib} ({len(new)} B) is larger than {path} ({size} B)')
        new = new + b'\0' * (size - len(new))
        bs = fs.blocksize
        for off in range(0, size, bs):
            io = fs.file_offset_to_image_offset(inode, off)
            chunk = new[off:off + bs]
            data[io:io + len(chunk)] = chunk
        print(f'installed {lib} -> {path} (inode {ino}, {size} B)')
    open(img, 'wb').write(data)

main()
