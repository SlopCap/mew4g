#!/bin/sh
# Build LLVM's libunwind statically for the vendored i386-musl sysroot.
#
# This replaces libgcc_eh: the GCC unwinder is compiled against the host
# headers and references pthread mutex/once/keys and emulated TLS, which would
# drag musl's pthread implementation into a runtime that must not use it.
# libunwind on ELF uses dl_iterate_phdr() and, built with
# -D_LIBUNWIND_HAS_NO_THREADS, has no thread/threading dependency at all.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC=$ROOT/third_party/libunwind
T=${MUSL_SYSROOT:-$ROOT/toolchain/i386-musl}
BUILD=$ROOT/build/libunwind-musl
OBJ=$BUILD/obj
CC=${CC:-gcc}
CXX=${CXX:-g++}
AR=${AR:-gcc-ar}
RANLIB=${RANLIB:-gcc-ranlib}

# Never LTO: see build_musl_i386.sh.
COMMON="-m32 -fno-pie -fno-stack-protector --sysroot=$T -B$T/lib -Os -g0 -w
-I$SRC/include
-idirafter /usr/include -idirafter /usr/include/x86_64-linux-gnu
-D_LIBUNWIND_HAS_NO_THREADS -D_LIBUNWIND_BUILD_STATIC_LIB"
CXXFLAGS="$COMMON -fno-exceptions -fno-rtti -nostdinc++"
CFLAGS="$COMMON -std=c99 -fexceptions"
ASFLAGS="-m32 -fno-pie -c"

rm -rf "$OBJ"
mkdir -p "$OBJ"

CXX_SRCS="libunwind Unwind-EHABI Unwind-seh"
C_SRCS="UnwindLevel1 UnwindLevel1-gcc-ext Unwind-sjlj Unwind-wasm"
ASM_SRCS="UnwindRegistersRestore UnwindRegistersSave"
HDRS="unwind.h unwind_itanium.h unwind_arm_ehabi.h libunwind.h __libunwind_config.h"

for f in $CXX_SRCS; do
    $CXX $CXXFLAGS -c "$SRC/src/$f.cpp" -o "$OBJ/$f.o"
done
for f in $C_SRCS; do
    $CC $CFLAGS -c "$SRC/src/$f.c" -o "$OBJ/$f.o"
done
for f in $ASM_SRCS; do
    $CC $ASFLAGS "$SRC/src/$f.S" -o "$OBJ/$f.o"
done

rm -f "$T/lib/libunwind.a"
"$AR" rc "$T/lib/libunwind.a" "$OBJ"/*.o
$RANLIB "$T/lib/libunwind.a"

mkdir -p "$T/include"
for h in $HDRS; do
    cp "$SRC/include/$h" "$T/include/$h"
done

echo "libunwind: $(du -h "$T/lib/libunwind.a" | cut -f1)"
