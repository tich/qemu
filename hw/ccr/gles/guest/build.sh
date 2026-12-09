#!/bin/sh
# Build the guest-side libGLESv2.so.1 / libEGL.so.1 with Apple clang + ld.lld.
# Usage: QNX_TARGET=<sysroot>/target/qnx6 ./build.sh   (idempotent)
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
QNX_TARGET=${QNX_TARGET:-/private/tmp/claude-501/s/357251304613/scratchpad/sdp/root/target/qnx6}
OUT=$HERE/out
CLANG=${CLANG:-clang}
LLD=${LLD:-ld.lld}
LIBDIR=$QNX_TARGET/armle-v7/lib
mkdir -p "$OUT"

CFLAGS="-target armv7-unknown-none-eabi -mcpu=cortex-a8 -mfloat-abi=softfp -mfpu=vfpv3-d16 \
 -marm -Os -g0 -fPIC -fvisibility=hidden -fno-unwind-tables -fno-asynchronous-unwind-tables \
 -fno-exceptions -ffreestanding -fno-builtin-printf -nostdinc -isystem $QNX_TARGET/usr/include \
 -D__QNXNTO__ -D__ARM__ -D__LITTLEENDIAN__ -D_FILE_OFFSET_BITS=64 \
 -Wall -Wno-unused-function -Wno-unused-parameter -Wno-strict-prototypes -Wno-deprecated-non-prototype -Wno-pointer-to-int-cast"

# -ffreestanding makes clang stop assuming libc builtins but keep memcpy etc. calls.
$CLANG $CFLAGS -c "$HERE/libGLESv2.c" -o "$OUT/libGLESv2.o"
$CLANG $CFLAGS -c "$HERE/libEGL.c" -o "$OUT/libEGL.o"

LDFLAGS="-shared --hash-style=sysv -z norelro -z noseparate-code --no-rosegment -Bsymbolic -z max-page-size=4096 -z common-page-size=4096 \
 --no-undefined -z nognustack -s --gc-sections"
# shellcheck disable=SC2086
$LLD $LDFLAGS -soname libGLESv2.so.1 -o "$OUT/libGLESv2.so.1" "$OUT/libGLESv2.o" \
    "$LIBDIR/libc.so.3"
# shellcheck disable=SC2086
$LLD $LDFLAGS -soname libEGL.so.1 -o "$OUT/libEGL.so.1" "$OUT/libEGL.o" \
    "$LIBDIR/libc.so.3"

# Match the vendor libs' ELF header flags (EABI5, no float-ABI bits).
python3 -I "$HERE/fixup_and_check.py" "$OUT/libGLESv2.so.1" "$OUT/libEGL.so.1"
# Renamed vendor copy (needs the original libEGL.so.1; skipped if not present).
VENDOR=${VENDOR_EGL:-$HERE/../../../../../../QNX/GM_Volt_22222221/fs0_extracted/libEGL.so.1}
[ -f "$VENDOR" ] && python3 -I "$HERE/patch_vendor_egl.py" "$VENDOR" "$OUT/libEGLv.so.1"
echo "built: $OUT/libGLESv2.so.1 $OUT/libEGL.so.1"
