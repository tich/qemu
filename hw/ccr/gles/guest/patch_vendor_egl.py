#!/usr/bin/env python3
"""Make the renamed copy of the vendor libEGL.so.1 that the pass-through wrapper dlopen()s.

    patch_vendor_egl.py <vendor libEGL.so.1> <out libEGLv.so.1>
    (or import: patch_vendor(bytes) -> bytes)

The copy gets a DIFFERENT, same-length DT_SONAME ("libEGL.so.1" -> "libEGLv.so1", 11 bytes,
edited in place in .dynstr, so no offset changes).  Reason: the wrapper itself has SONAME
libEGL.so.1 and is already loaded in every process (DT_NEEDED); a loader that matches dlopen
requests against loaded objects by SONAME could otherwise hand back the wrapper.  The file
is installed as /mp/usr/lib/libEGLv.so.1 (name differs from SONAME on purpose; ldqnx opens by
path/file name).  Nothing else in the vendor lib refers to its own name (checked: the SONAME
string is the only occurrence of "libEGL.so.1" in the file).
"""
import struct, sys

OLD, NEW = b'libEGL.so.1', b'libEGLv.so1'
assert len(OLD) == len(NEW)


def patch_vendor(d):
    d = bytearray(d)
    assert d[:4] == b'\x7fELF'
    phoff, = struct.unpack_from('<I', d, 28)
    phs, phn = struct.unpack_from('<HH', d, 42)
    ph = [struct.unpack_from('<8I', d, phoff + i * phs) for i in range(phn)]
    dyn = [p for p in ph if p[0] == 2][0]
    ents = [struct.unpack_from('<iI', d, dyn[1] + i) for i in range(0, dyn[4], 8)]
    tags = {}
    for t, v in ents:
        tags.setdefault(t, []).append(v)

    def v2o(v):
        for t, o, va, pa, fs, ms, f, al in ph:
            if t == 1 and va <= v < va + fs:
                return v - va + o
        raise ValueError(v)
    stro = v2o(tags[5][0])
    so_off = stro + tags[14][0]
    end = d.index(b'\0', so_off)
    assert bytes(d[so_off:end]) == OLD, 'unexpected SONAME %r' % bytes(d[so_off:end])
    d[so_off:end] = NEW
    assert d.count(OLD) == 0, 'other occurrences of the old name remain'
    return bytes(d)


if __name__ == '__main__':
    out = patch_vendor(open(sys.argv[1], 'rb').read())
    open(sys.argv[2], 'wb').write(out)
    print('wrote', sys.argv[2], len(out), 'bytes (SONAME %s)' % NEW.decode())
