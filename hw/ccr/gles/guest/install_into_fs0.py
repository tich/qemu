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
  /mp/usr/lib/libEGL.so.1     <- out/libEGL.so.1       (pass-through wrapper, also libEGL.so)
  /mp/usr/lib/libEGLv.so.1    <- NEW file: original vendor libEGL.so.1 read from the image before
                                 overwriting, SONAME patched by patch_vendor_egl.py
                                 (added via scripts/qnx6_add_file.add_file; the wrapper needs it)
"""
import os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '../../../../../scripts'))
sys.path.insert(0, os.path.join(HERE, '../../../../scripts'))
from patch_qnx6_file import QNX6FS   # noqa: E402
sys.path.insert(0, HERE)
from patch_vendor_egl import patch_vendor   # noqa: E402

TARGETS = [
    ('mp/usr/lib/libGLESv2.so.1', 'libGLESv2.so.1'),
    ('mp/usr/lib/libGLESv2.so', 'libGLESv2.so.1'),
    # pass-through wrapper over the vendor libEGL (the vendor copy is added as libEGLv.so.1 below)
    ('mp/usr/lib/libEGL.so.1', 'libEGL.so.1'),
    ('mp/usr/lib/libEGL.so', 'libEGL.so.1'),
]
VENDOR_SRC = 'mp/usr/lib/libEGL.so.1'
VENDOR_DST = 'mp/usr/lib/libEGLv.so.1'   # path as understood by qnx6_add_file.add_file


def main():
    img = sys.argv[1]
    if os.path.basename(img) == 'fs0.img':
        sys.exit('refusing to patch fs0.img itself; use a copy')
    data = bytearray(open(img, 'rb').read())
    fs = QNX6FS(bytes(data))
    # Read the ORIGINAL vendor libEGL before it is overwritten below.  If the image already
    # holds our wrapper (re-run), the vendor copy was added the first time: skip it.
    vendor = None
    try:
        ino, inode = fs.lookup_path(VENDOR_SRC)
        raw = fs.read_file_data(inode)[:inode['size']]
        if b'libEGLv.so.1' in raw:
            print('libEGL.so.1 in image already looks like the wrapper; no vendor copy taken')
        else:
            vendor = patch_vendor(raw)
    except FileNotFoundError:
        print('skip vendor copy (libEGL.so.1 absent)')
    add_file = None
    if vendor is not None:
        try:
            from qnx6_add_file import add_file     # emulation_QNX/scripts (written separately)
        except ImportError:
            # fail BEFORE touching the image: a re-run could no longer recover the vendor lib
            sys.exit('scripts/qnx6_add_file.py not found: needed to add the renamed vendor copy '
                     '%s next to the wrapper; nothing was modified' % VENDOR_DST)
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
    if vendor is not None:
        tmp = os.path.join(HERE, 'out', 'libEGLv.so.1')
        open(tmp, 'wb').write(vendor)
        add_file(img, VENDOR_DST, tmp)
        print('added renamed vendor copy ->', VENDOR_DST, len(vendor), 'B')

main()
