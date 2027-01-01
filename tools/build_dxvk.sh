#!/bin/sh
# Build the merged DXVK-Sarek / DXVK Native tree as 32-bit ELF libraries.
# The resulting modules are registered as built-in
# dxgi/d3d11/d3d9/d3d8/ddraw implementations by mew4g.
#
# Mirror the CMake toggles (MEW4G_ENABLE_DXVK_*, MEW4G_ENABLE_DXGL) so the
# static archives only contain the APIs the runtime was configured for. DXVK's
# own d3d10 layer ships inside the D3D11 archive and has no separate switch.
# When dxgl is enabled, its GL static archives are built without LTO and
# prefixed into dxgl-static/ by tools/prefix_dxgl_symbols.py.
#
# Set MEW4G_STATIC_MUSL=1 (with MUSL_SYSROOT and LIBCXX_INCLUDE, as in the
# musl preset) to build into build32-musl for the static musl runtime instead
# of build32 for the glibc one.
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT/third_party/dxvk-native-sarek"

on() {
    eval "v=\${$1:-on}"
    case "$v" in
        OFF|off|0|false|FALSE|no|NO) echo false ;;
        *) echo true ;;
    esac
}

DXVK_DXGI=$(on MEW4G_ENABLE_DXVK_DXGI)
DXVK_D3D11=$(on MEW4G_ENABLE_DXVK_D3D11)
DXVK_D3D9=$(on MEW4G_ENABLE_DXVK_D3D9)
DXVK_D3D8=$(on MEW4G_ENABLE_DXVK_D3D8)
DXVK_DDRAW=$(on MEW4G_ENABLE_DXVK_DDRAW)
DXVK_DXGL=$(on MEW4G_ENABLE_DXGL)
DXVK_SHADER_COMPILATION=$(sed -n \
    's/^[[:space:]]*#define[[:space:]][[:space:]]*MEW4G_DXVK_SHADER_COMPILATION[[:space:]][[:space:]]*"\([^"]*\)".*/\1/p' \
    "$ROOT/src/config.h" | head -n 1)
if [ -z "$DXVK_SHADER_COMPILATION" ]; then
    echo "build_dxvk: MEW4G_DXVK_SHADER_COMPILATION is missing from src/config.h" >&2
    exit 1
fi
case "$DXVK_SHADER_COMPILATION" in
    dyasync|async|none) ;;
    *)
        echo "build_dxvk: MEW4G_DXVK_SHADER_COMPILATION must be dyasync, async or none (got '$DXVK_SHADER_COMPILATION')" >&2
        exit 1 ;;
esac
DXVK_LTO=false
if [ -n "${MEW4G_ENABLE_LTO:-}" ]; then DXVK_LTO=$(on MEW4G_ENABLE_LTO); fi

# D3D8 and DirectDraw build on the D3D9 layer.
if [ "$DXVK_D3D9" = false ]; then
    case "$DXVK_D3D8$DXVK_DDRAW" in *true*)
        echo "build_dxvk: DXVK D3D8/DirectDraw require MEW4G_ENABLE_DXVK_D3D9" >&2
        exit 1 ;;
    esac
fi

if [ "$DXVK_DXGL" = true ] && [ "$DXVK_D3D9" = false ] && [ "$DXVK_D3D11" = false ]; then
    echo "build_dxvk: MEW4G_ENABLE_DXGL requires D3D9 or D3D11" >&2
    exit 1
fi

CONFIGURE_ARGS="-Denable_dxgi=$DXVK_DXGI -Denable_d3d11=$DXVK_D3D11 \
-Denable_d3d10=false -Denable_d3d9=$DXVK_D3D9 -Denable_d3d8=$DXVK_D3D8 \
-Denable_ddraw=$DXVK_DDRAW -Denable_gl=$DXVK_DXGL"

# Static archives consumed by mew4g.
STATIC_TARGETS="src/dxvk/libdxvk.a src/util/libutil.a src/wsi/libwsi.a \
    src/vulkan/libvkcommon.a src/spirv/libspirv.a src/loader/libloader.a"
if [ "$DXVK_DXGI" = true ]; then
    STATIC_TARGETS="$STATIC_TARGETS src/dxgi/libdxvk_dxgi_static.a"
fi
if [ "$DXVK_D3D11" = true ]; then
    STATIC_TARGETS="$STATIC_TARGETS src/dxbc/libdxbc.a src/d3d11/libdxvk_d3d11_static.a"
fi
if [ "$DXVK_D3D9" = true ]; then
    STATIC_TARGETS="$STATIC_TARGETS src/dxso/libdxso.a src/d3d9/libdxvk_d3d9_static.a"
fi
if [ "$DXVK_D3D8" = true ]; then
    STATIC_TARGETS="$STATIC_TARGETS src/d3d8/libdxvk_d3d8_static.a"
fi
if [ "$DXVK_DDRAW" = true ]; then
    STATIC_TARGETS="$STATIC_TARGETS src/ddraw/libdxvk_ddraw_static.a"
fi

DXGL_TARGETS=""
if [ "$DXVK_DXGL" = true ]; then
    DXGL_TARGETS="src/dxgl/libdxgl.a"
    if [ "$DXVK_D3D11" = true ]; then
        DXGL_TARGETS="$DXGL_TARGETS src/dxbc/libdxbc_gl.a src/d3d11/libdxvk_d3d11_gl_static.a"
    fi
    if [ "$DXVK_D3D9" = true ]; then
        DXGL_TARGETS="$DXGL_TARGETS src/dxso/libdxso_gl.a src/d3d9/libdxvk_d3d9_gl_static.a"
    fi
    if [ "$DXVK_DXGI" = true ]; then
        DXGL_TARGETS="$DXGL_TARGETS src/dxgi/libdxvk_dxgi_gl_static.a"
    fi
fi

prefix_dxgl_archives() {
    if [ "$DXVK_DXGL" != true ]; then
        return 0
    fi
    rm -rf "$BUILD_DIR/dxgl-static"
    python3 "$ROOT/tools/prefix_dxgl_symbols.py" \
        "$ROOT/third_party/dxvk-native-sarek/$BUILD_DIR" \
        "$ROOT/third_party/dxvk-native-sarek/$BUILD_DIR/dxgl-static" \
        $DXGL_TARGETS
}

if [ -n "${MEW4G_STATIC_MUSL:-}" ] && [ "$(on MEW4G_STATIC_MUSL)" = true ]; then
    # Static i386 musl + libc++ build, consumed by CMake's MEW4G_STATIC_MUSL
    # mode. The flags mirror cmake/i386-musl.cmake so the archives compile
    # against musl's headers and libc++'s generated __config_site.
    : "${MUSL_SYSROOT:=$ROOT/toolchain/i386-musl}"
    : "${LIBCXX_INCLUDE:=$ROOT/build/libcxx-musl/include}"
    if [ ! -d "$MUSL_SYSROOT" ]; then
        echo "build_dxvk: MUSL_SYSROOT not found: $MUSL_SYSROOT" >&2
        exit 1
    fi
    if [ ! -d "$LIBCXX_INCLUDE" ]; then
        echo "build_dxvk: LIBCXX_INCLUDE not found: $LIBCXX_INCLUDE" >&2
        exit 1
    fi
    MUSL_FLAGS="-m32 -fno-pie -fno-stack-protector -D_GNU_SOURCE
        --sysroot=$MUSL_SYSROOT -B$MUSL_SYSROOT/lib
        -idirafter /usr/include -idirafter /usr/include/x86_64-linux-gnu"
    BUILD_DIR=build32-musl
    # Meson only imports CFLAGS/CXXFLAGS from the environment on initial setup;
    # a --reconfigure keeps the old argv, silently dropping -m32 and caching
    # sizeof(void*) == 8, which skips the 32-bit-only DDRAW layer. Pass the
    # toolchain as explicit options so reconfigures land on the same ABI.
    C_FLAGS="$MUSL_FLAGS -msse2 -mfpmath=sse -Os -fPIC"
    CXX_FLAGS="$MUSL_FLAGS -nostdinc++ -I$LIBCXX_INCLUDE \
              -I$ROOT/third_party/libcxx/include -msse2 -mfpmath=sse -Os -fPIC"
    export CC=${CC:-gcc} CXX=${CXX:-g++}
    export CFLAGS="$C_FLAGS" CXXFLAGS="$CXX_FLAGS" LDFLAGS='-m32'
    configure_meson() {
        meson "$@" --buildtype=release -Doptimization=s -Db_lto=$DXVK_LTO "$BUILD_DIR" \
            -Denable_dxgi=$DXVK_DXGI -Denable_d3d11=$DXVK_D3D11 \
            -Denable_d3d10=false -Denable_d3d9=$DXVK_D3D9 \
            -Denable_d3d8=$DXVK_D3D8 -Denable_ddraw=$DXVK_DDRAW \
            -Denable_gl=$DXVK_DXGL \
            -Dmew4g_static=true -Ddefault_library=static \
            -Dmew4g_shader_compilation=$DXVK_SHADER_COMPILATION \
            "-Dc_args=$C_FLAGS" "-Dcpp_args=$CXX_FLAGS" \
            -Dc_link_args=-m32 -Dcpp_link_args=-m32
    }
    if [ ! -d "$BUILD_DIR" ]; then
        configure_meson setup
    else
        configure_meson setup --reconfigure
    fi
    # Only the static archives are consumed. The default target would also
    # link the .so variants, which need the full C++ runtime on the link line
    # and are not used by the static runtime.
    if [ $# -eq 0 ]; then
        set -- $STATIC_TARGETS $DXGL_TARGETS
    fi
    ninja -C "$BUILD_DIR" "$@"
    prefix_dxgl_archives
else
    BUILD_DIR=build32
    # Meson imports CFLAGS/CXXFLAGS/LDFLAGS from the environment on initial
    # setup only, and cmake -E env passes none of them. Reconfiguring an
    # existing build32 therefore dropped -m32: the tree became 64-bit, which
    # disables the 32-bit-only DDRAW layer and leaves archives the 32-bit
    # runtime cannot link. Pass the toolchain as explicit options instead, so
    # a reconfigure can never drift away from the runtime's ABI.
    if [ -z "${CC:-}" ]; then
        for _cc in gcc-14 gcc; do
            if command -v "$_cc" >/dev/null 2>&1; then CC=$_cc; break; fi
        done
    fi
    if [ -z "${CXX:-}" ]; then
        for _cxx in g++-14 g++; do
            if command -v "$_cxx" >/dev/null 2>&1; then CXX=$_cxx; break; fi
        done
    fi
    : "${CC:=gcc}"
    : "${CXX:=g++}"
    C_FLAGS='-m32 -msse2 -mfpmath=sse -Os -fPIC'
    CXX_FLAGS="$C_FLAGS"
    export CC CXX
    if [ ! -d build32 ]; then
        # A fresh checkout has no tree to reconfigure: seed the initial
        # configuration through the environment, and pass the same toolchain
        # explicitly so later reconfigures keep it.
        CFLAGS="$C_FLAGS" CXXFLAGS="$CXX_FLAGS" LDFLAGS='-m32' \
        meson setup build32 -Doptimization=s -Db_lto=$DXVK_LTO $CONFIGURE_ARGS \
            -Dmew4g_shader_compilation=$DXVK_SHADER_COMPILATION \
            "-Dc_args=$C_FLAGS" "-Dcpp_args=$CXX_FLAGS" \
            -Dc_link_args=-m32 -Dcpp_link_args=-m32
    else
        meson setup --reconfigure build32 -Doptimization=s -Db_lto=$DXVK_LTO \
            $CONFIGURE_ARGS \
            -Dmew4g_shader_compilation=$DXVK_SHADER_COMPILATION \
            "-Dc_args=$C_FLAGS" "-Dcpp_args=$CXX_FLAGS" \
            -Dc_link_args=-m32 -Dcpp_link_args=-m32
    fi
    if [ $# -eq 0 ]; then
        set -- $STATIC_TARGETS $DXGL_TARGETS
    fi
    ninja -C build32 "$@"
    prefix_dxgl_archives
fi
