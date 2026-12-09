#!/usr/bin/env python3
"""Post-link fixup (e_flags like the vendor libs) + sanity check of the built libs.

Usage: fixup_and_check.py lib...   (env ORIG_DIR = dir with the original libs,
default <repo>/QNX/GM_Volt_22222221/fs0_extracted)
"""
import os, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ORIG = os.environ.get('ORIG_DIR', os.path.join(HERE, '../../../../../..', 'QNX/GM_Volt_22222221/fs0_extracted'))
VENDOR_FLAGS = 0x05000002   # EF_ARM_EABI_VER5 | EF_ARM_HASENTRY? as in vendor libs
LIBC_OK = None

def parse(path):
    d = open(path, 'rb').read()
    assert d[:4] == b'\x7fELF'
    e_phoff, = struct.unpack_from('<I', d, 28)
    phs, phn = struct.unpack_from('<HH', d, 42)
    ph = [struct.unpack_from('<8I', d, e_phoff + i * phs) for i in range(phn)]
    dyn = [p for p in ph if p[0] == 2][0]
    ents = [struct.unpack_from('<iI', d, dyn[1] + i) for i in range(0, dyn[4], 8)]
    dm = {}
    for t, v in ents:
        dm.setdefault(t, []).append(v)
    def v2o(v):
        for t, o, va, pa, fs, ms, f, al in ph:
            if t == 1 and va <= v < va + fs:
                return v - va + o
    stro = v2o(dm[5][0])
    def s(i):
        return d[stro + i:d.index(b'\0', stro + i)].decode()
    n = struct.unpack_from('<II', d, v2o(dm[4][0]))[1]
    syms = []
    for i in range(n):
        nm, val, sz, info, oth, sh = struct.unpack_from('<IIIBBH', d, v2o(dm[6][0]) + 16 * i)
        syms.append((s(nm), sh != 0, info >> 4))
    return dict(data=d, needed=[s(v) for v in dm.get(1, [])],
                soname=[s(v) for v in dm.get(14, [])], syms=syms,
                flags=struct.unpack_from('<I', d, 36)[0], osabi=d[7],
                tags=sorted(dm), ph=[(hex(p[0]), hex(p[1]), hex(p[2]), hex(p[6])) for p in ph])

def main():
    ok = True
    for path in sys.argv[1:]:
        d = bytearray(open(path, 'rb').read())
        struct.pack_into('<I', d, 36, VENDOR_FLAGS)
        # drop PT_ARM_EXIDX (vendor libs have none); PT_NULL is ignored by loaders
        e_phoff, = struct.unpack_from('<I', d, 28)
        phs, phn = struct.unpack_from('<HH', d, 42)
        for i in range(phn):
            if struct.unpack_from('<I', d, e_phoff + i * phs)[0] == 0x70000001:
                struct.pack_into('<I', d, e_phoff + i * phs, 0)
        # strip the section header table (unused at run time) and trailing bytes
        end = max(struct.unpack_from('<I', d, e_phoff + i * phs + 4)[0] +
                  struct.unpack_from('<I', d, e_phoff + i * phs + 16)[0]
                  for i in range(phn))
        struct.pack_into('<I', d, 32, 0)            # e_shoff
        struct.pack_into('<HHH', d, 46, 0, 0, 0)    # shentsize, shnum, shstrndx
        del d[end:]
        open(path, 'wb').write(d)
        o = parse(path)
        name = os.path.basename(path)
        defined = {n for n, df, b in o['syms'] if df and n}
        undef = {n for n, df, b in o['syms'] if not df and n}
        print(f"== {name}: soname={o['soname']} needed={o['needed']} flags={o['flags']:#x} osabi={o['osabi']}")
        print("   dyn tags:", o['tags'])
        print("   segments:", o['ph'])
        if name == 'libEGL.so.1':
            # wrapper must not export vendor internals (vendor must bind them to itself)
            bad_ex = sorted(n for n in defined if n.startswith(('__khr', '__egl', '_egl', 'egl_disp')))
            if bad_ex:
                print("   FAIL: wrapper exports vendor internals", bad_ex); ok = False
            if any(n in undef for n in ('__ccr_gles_exec', '__ccr_gles_lookup', '__ccr_gles_log')):
                print("   FAIL: wrapper must not link libGLESv2 symbols"); ok = False
        if o['soname'] != [name]:
            print("   FAIL: SONAME"); ok = False
        allowed = ('libc.so.3', 'libm.so.2') if name == 'libEGL.so.1' else ('libc.so.3', 'libm.so.2', 'libGLESv2.so.1')
        extra = [n for n in o['needed'] if n not in allowed]
        if extra:
            print("   FAIL: unexpected DT_NEEDED", extra); ok = False
        # undefined symbols must be libc (can't verify exhaustively: report non-libc-looking ones)
        libc = parse(os.path.join(os.environ.get('QNX_TARGET', ''), 'armle-v7/lib/libc.so.3')) \
            if os.environ.get('QNX_TARGET') and os.path.exists(os.path.join(os.environ['QNX_TARGET'], 'armle-v7/lib/libc.so.3')) else None
        libc_def = {n for n, df, b in libc['syms'] if df} if libc else set()
        other = set()
        bad = sorted(n for n in undef if libc and n not in libc_def and not n.startswith('__ccr_') and n != '__cxa_finalize')
        if bad:
            print("   FAIL: undefined symbols not in libc:", bad); ok = False
        # exports vs original
        op = os.path.join(ORIG, name)
        if os.path.exists(op):
            orig = parse(op)
            want = {n for n, df, b in orig['syms'] if df and n and (n.startswith('gl') or (n.startswith('egl') and not n.startswith('egl_')) or n in ('_gles1_fntbl', '_gles1_cm_fntbl', '_gles2_fntbl', '_vg_fntbl'))}
            missing = sorted(want - defined)
            print(f"   original gl/egl exports: {len(want)}, missing: {missing}")
            if missing:
                ok = False
            if orig['flags'] != o['flags']:
                print("   note: flags differ from original", hex(orig['flags']))
        print(f"   exports: {len([n for n in defined if n.startswith(('gl','egl'))])} gl/egl symbols")
    sys.exit(0 if ok else 1)

main()
