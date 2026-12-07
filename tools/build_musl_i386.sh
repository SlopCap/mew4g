#!/bin/sh
# Build and install the vendored musl as an i386 static-only sysroot.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC=$ROOT/third_party/musl-1.2.6
BUILD=$ROOT/build/musl-i386
PREFIX=${MUSL_PREFIX:-$ROOT/toolchain/i386-musl}

mkdir -p "$BUILD"
cd "$BUILD"
# The sysroot is never LTO-built, even with MEW4G_ENABLE_LTO=ON: GNU ld does
# not extract members of an LTO archive for symbols that are first referenced
# by LTO-compiled code, because those references only appear after the archive
# has been scanned. Every -flto link against an LTO libc.a would then fail with
# "undefined reference to malloc" and friends. Plain objects keep the sysroot
# linkable from LTO code and usable by any compiler version.
CC="${CC:-gcc} -m32 -fno-pie" AR=${AR:-gcc-ar} RANLIB=${RANLIB:-gcc-ranlib} \
CFLAGS="-Os -fno-pie -fno-stack-protector -DMEW4G_NO_CANCELLATION" LDFLAGS="-no-pie" \
    "$SRC/configure" --target=i386-linux-musl --disable-shared --prefix="$PREFIX"
# musl's Makefile does not track header dependencies; start from scratch so
# changes to include/pthread.h and src/internal/*.h always take effect.
make clean
# musl's Makefile otherwise appends -O3 to selected translation units.
make -j"$(nproc)" OPTIMIZE_GLOBS=
make install OPTIMIZE_GLOBS=

# gcc's default include/link search paths use <sysroot>/usr/{include,lib}.
mkdir -p "$PREFIX/usr"
ln -sfn ../include "$PREFIX/usr/include"
ln -sfn ../lib "$PREFIX/usr/lib"

echo "musl installed in $PREFIX"
