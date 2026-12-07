#!/bin/sh
# Build libc++ and libc++abi statically for the vendored i386-musl sysroot.
#
# The LLVM CMake build assumes the full monorepo (runtimes + top-level cmake
# modules), which we do not vendor; the source lists and flags below mirror
# libcxx/src/CMakeLists.txt and libcxxabi/src/CMakeLists.txt for a static,
# exceptions-enabled, threads-enabled configuration.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
T=${MUSL_SYSROOT:-$ROOT/toolchain/i386-musl}
BUILD=$ROOT/build/libcxx-musl
OBJ=$BUILD/obj
GEN=${LIBCXX_INCLUDE:-$BUILD/include}
CXX=${CXX:-g++}
AR=${AR:-gcc-ar}
RANLIB=${RANLIB:-gcc-ranlib}

# Never LTO: see build_musl_i386.sh. GNU ld cannot pull members of an LTO
# archive for symbols that are first referenced by LTO-compiled code, so the
# runtime's -flto link would not resolve libc++ symbols either.
CXXFLAGS="-m32 -fno-pie -fno-stack-protector --sysroot=$T -B$T/lib -std=c++23 -Os -g0 -w -idirafter /usr/include -idirafter /usr/include/x86_64-linux-gnu"
CPPFLAGS="-nostdinc++ -I$ROOT/third_party/libunwind/include -I$GEN -I$ROOT/third_party/libcxx/include -I$ROOT/third_party/libcxxabi/include -I$ROOT/third_party/libcxx/src"

rm -rf "$OBJ" "$GEN"
mkdir -p "$OBJ/abi" "$OBJ/cxx" "$GEN"
cp "$ROOT/third_party/libcxx/vendor/llvm/default_assertion_handler.in" \
   "$GEN/__assertion_handler"
# libc++ includes <__external_threading> in external-thread-API mode; the
# header lives in the source tree and is shipped next to __config_site so every
# libc++ consumer (runtime, DXVK, OpenAL, ...) finds it through -I$GEN.
cp "$ROOT/src/bridge/libcxx-external/__external_threading" "$GEN/__external_threading"

cat > "$GEN/__config_site" <<'CONFIG_EOF'
#ifndef _LIBCPP___CONFIG_SITE
#define _LIBCPP___CONFIG_SITE
#define _LIBCPP_ABI_VERSION 1
#define _LIBCPP_ABI_NAMESPACE __1
#define _LIBCPP_ABI_FORCE_ITANIUM 0
#define _LIBCPP_ABI_FORCE_MICROSOFT 0
#define _LIBCPP_HAS_THREADS 1
#define _LIBCPP_HAS_MONOTONIC_CLOCK 1
#define _LIBCPP_HAS_MUSL_LIBC 1
#define _LIBCPP_HAS_THREAD_API_PTHREAD 0
#define _LIBCPP_HAS_THREAD_API_EXTERNAL 1
#define _LIBCPP_HAS_THREAD_API_WIN32 0
#define _LIBCPP_HAS_THREAD_API_C11 0
#define _LIBCPP_HAS_VENDOR_AVAILABILITY_ANNOTATIONS 0
#define _LIBCPP_HAS_FILESYSTEM 1
#define _LIBCPP_HAS_RANDOM_DEVICE 1
#define _LIBCPP_HAS_LOCALIZATION 1
#define _LIBCPP_HAS_UNICODE 1
#define _LIBCPP_HAS_WIDE_CHARACTERS 1
#define _LIBCPP_HAS_TIME_ZONE_DATABASE 0
#define _LIBCPP_INSTRUMENTED_WITH_ASAN 0
#define _LIBCPP_LIBC_PICOLIBC 0
#define _LIBCPP_LIBC_NEWLIB 0
#define _LIBCPP_LIBC_LLVM_LIBC 0
#define _LIBCPP_HARDENING_MODE_DEFAULT 2
#define _LIBCPP_ASSERTION_SEMANTIC_DEFAULT 2
#define _LIBCPP_PSTL_BACKEND_SERIAL 1
#endif
CONFIG_EOF

compile() {
    out=$1
    src=$2
    shift 2
    "$CXX" $CXXFLAGS $CPPFLAGS "$@" -c "$src" -o "$out"
}

# --- libc++abi -------------------------------------------------------------
ABI_SRCS="cxa_aux_runtime cxa_default_handlers cxa_demangle cxa_exception_storage
cxa_guard cxa_handlers cxa_vector cxa_virtual stdlib_exception stdlib_stdexcept
stdlib_typeinfo abort_message fallback_malloc private_typeinfo stdlib_new_delete
cxa_exception cxa_personality cxa_thread_atexit"
for f in $ABI_SRCS; do
    compile "$OBJ/abi/$f.o" "$ROOT/third_party/libcxxabi/src/$f.cpp" \
        -D_LIBCXXABI_BUILDING_LIBRARY -D_LIBCPP_BUILDING_LIBRARY \
        -D_LIBCXXABI_USE_FUTEX \
        -D_LIBCXXABI_DISABLE_VISIBILITY_ANNOTATIONS
done
rm -f "$T/lib/libc++abi.a"
"$AR" rc "$T/lib/libc++abi.a" "$OBJ"/abi/*.o
$RANLIB "$T/lib/libc++abi.a"

# g++ always appends -lstdc++ when it drives the link, and CMake probes the
# compiler with it. The empty archive keeps those probes (and any stray host
# link) from reaching for the x86-64 libstdc++ that cannot satisfy -m32.
rm -f "$T/lib/libstdc++.a"
"$AR" rc "$T/lib/libstdc++.a"
$RANLIB "$T/lib/libstdc++.a"

# --- libc++ ----------------------------------------------------------------
CXX_SRCS="algorithm any bind call_once charconv chrono error_category exception
expected filesystem/filesystem_clock filesystem/filesystem_error filesystem/path
functional hash memory memory_resource new_handler new_helpers optional print
random_shuffle ryu/d2fixed ryu/d2s ryu/f2s stdexcept string system_error typeinfo
valarray variant vector verbose_abort new random
atomic barrier condition_variable_destructor condition_variable future
mutex_destructor mutex shared_mutex thread
fstream ios ios.instantiations iostream locale ostream regex strstream
filesystem/directory_entry filesystem/directory_iterator
filesystem/operations filesystem/int128_builtins"
for f in $CXX_SRCS; do
    compile "$OBJ/cxx/$(echo "$f" | tr '/' '_').o" \
        "$ROOT/third_party/libcxx/src/$f.cpp" \
        -D_LIBCPP_BUILDING_LIBRARY -DLIBCXX_BUILDING_LIBCXXABI -D_LIBCPP_DISABLE_VISIBILITY_ANNOTATIONS -DMEW4G_NO_LIBC_FROM_CHARS
done
rm -f "$T/lib/libc++.a"
"$AR" rc "$T/lib/libc++.a" "$OBJ"/cxx/*.o
$RANLIB "$T/lib/libc++.a"

echo "libc++:    $(du -h "$T/lib/libc++.a" | cut -f1)"
echo "libc++abi: $(du -h "$T/lib/libc++abi.a" | cut -f1)"
