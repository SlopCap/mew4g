cmake_minimum_required(VERSION 3.20)
if(POLICY CMP0137)
    cmake_policy(SET CMP0137 NEW)
endif()
project(mew4g C CXX ASM)

# Commit reported by the startup banner. The build tree records it at
# configure time; configure again to pick up a newer HEAD.
find_package(Git QUIET)
set(MEW4G_GIT_HASH "unknown")
if(GIT_FOUND)
    execute_process(
        COMMAND ${GIT_EXECUTABLE} rev-parse HEAD
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        OUTPUT_VARIABLE _mew4g_git_hash
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _mew4g_git_result)
    if(_mew4g_git_result EQUAL 0 AND _mew4g_git_hash)
        set(MEW4G_GIT_HASH "${_mew4g_git_hash}")
    endif()
endif()

# ---------------------------------------------------------------------------
# Build-time configuration (see src/config.h)
# ---------------------------------------------------------------------------
option(MEW4G_ENABLE_OPENAL "Build the OpenAL Soft backend (dsoal-aldrv/openal32)" ON)
option(MEW4G_ENABLE_DSOAL "Build dsoal's DirectSound implementation" ON)
option(MEW4G_ENABLE_FAUDIO "Build FAudio's XAudio2/3DAudio/FX implementation" ON)
option(MEW4G_ENABLE_XWMA "Enable FFmpeg-backed xWMA decoding" OFF)
option(MEW4G_ENABLE_STEAM "Build the steam_api.dll bridge to libsteam_api.so" OFF)
option(MEW4G_ENABLE_GALAXY "Build the galaxy.dll (GOG Galaxy SDK) implementation" ON)
option(MEW4G_ENABLE_REDBOOK "Enable CD audio (redbook) playback through SDL3_mixer" OFF)
option(MEW4G_ENABLE_WMV "Build the FFmpeg-backed wmvcore.dll movie player" OFF)
option(MEW4G_ENABLE_AVIFILE "Build the FFmpeg-backed avifil32 AVI writer" OFF)
option(MEW4G_ENABLE_LTO "Enable link-time optimization for the runtime and dependencies" OFF)
if(MEW4G_ENABLE_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT _mew4g_ipo_ok OUTPUT _mew4g_ipo_error LANGUAGES C CXX)
    if(NOT _mew4g_ipo_ok)
        set(_mew4g_ipo_hint "")
        if(MEW4G_STATIC_MUSL AND MUSL_SYSROOT)
            # The sysroot is not LTO-built, so a failure here comes from the
            # compiler or from the archiver CMake pairs with it.
            set(_mew4g_ipo_hint
                "\nThe static-musl sysroot is not LTO-built, so check that ${CMAKE_C_COMPILER} supports LTO and that gcc-ar/gcc-ranlib belong to the same toolchain.")
        endif()
        message(FATAL_ERROR
            "MEW4G_ENABLE_LTO requested but IPO is unavailable: "
            "${_mew4g_ipo_error}${_mew4g_ipo_hint}")
    endif()
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
endif()

# ---------------------------------------------------------------------------
# Stale-output cleanup after a toolchain change
# ---------------------------------------------------------------------------
# With LTO every object holds GCC bytecode that only the compiler which
# produced it can read. CMake does not notice an upgraded compiler at the same
# path, and the external static dependencies (FFmpeg, DXVK) do not either, so
# after a distro upgrade or a switch between gcc versions the build would relink
# objects from the old compiler and fail with
#   lto1: fatal error: bytecode stream ... generated with LTO version X
#   instead of the expected Y
# or with undefined references to libc symbols that the linker cannot pull out
# of an archive written by the other compiler. Record the toolchain identity and
# drop the stale outputs once, so the next build recompiles with the new one.
set(_mew4g_toolchain_id
    "cc=${CMAKE_C_COMPILER} ${CMAKE_C_COMPILER_VERSION} "
    "cxx=${CMAKE_CXX_COMPILER} ${CMAKE_CXX_COMPILER_VERSION} "
    "lto=${MEW4G_ENABLE_LTO}")
string(REPLACE ";" "" _mew4g_toolchain_id "${_mew4g_toolchain_id}")
set(_mew4g_toolchain_id_file "${CMAKE_BINARY_DIR}/CMakeFiles/mew4g-toolchain-id")
set(_mew4g_previous_toolchain_id "")
if(EXISTS "${_mew4g_toolchain_id_file}")
    file(READ "${_mew4g_toolchain_id_file}" _mew4g_previous_toolchain_id)
endif()
if(NOT _mew4g_previous_toolchain_id STREQUAL _mew4g_toolchain_id)
    # A tree that already holds objects but no recorded identity predates this
    # check, so its objects may come from any compiler: treat it as stale too.
    if(EXISTS "${CMAKE_BINARY_DIR}/CMakeFiles/mew4g.dir")
        message(STATUS "Toolchain changed (${_mew4g_previous_toolchain_id} -> "
            "${_mew4g_toolchain_id}), recompiling every object")
        file(GLOB_RECURSE _mew4g_stale_outputs LIST_DIRECTORIES false
            "${CMAKE_BINARY_DIR}/*.o" "${CMAKE_BINARY_DIR}/*.a")
        if(_mew4g_stale_outputs)
            file(REMOVE ${_mew4g_stale_outputs})
        endif()
        # The external projects keep their own configure stamps and build
        # directories, which would otherwise stay pinned to the old compiler.
        file(REMOVE_RECURSE
            "${CMAKE_BINARY_DIR}/ffmpeg-static"
            "${CMAKE_BINARY_DIR}/mew4g_ffmpeg-prefix")
        if(MEW4G_STATIC_MUSL)
            file(REMOVE_RECURSE
                "${CMAKE_SOURCE_DIR}/third_party/dxvk-native-sarek/build32-musl")
        else()
            file(REMOVE_RECURSE
                "${CMAKE_SOURCE_DIR}/third_party/dxvk-native-sarek/build32")
        endif()
    endif()
    file(WRITE "${_mew4g_toolchain_id_file}" "${_mew4g_toolchain_id}")
endif()

# Keep release configurations from overriding the size optimization below.
foreach(_lang C CXX)
    foreach(_config RELEASE RELWITHDEBINFO MINSIZEREL)
        string(REGEX REPLACE "-O[0-9sfg]+" "-Os" CMAKE_${_lang}_FLAGS_${_config} "${CMAKE_${_lang}_FLAGS_${_config}}")
    endforeach()
endforeach()

set(MEW4G_DXVK_PSO_FILE "" CACHE FILEPATH "PSO capture file to embed for Vulkan startup warmup")
option(MEW4G_DISABLE_DXVK "Disable DXVK and use the WineD3D/OpenGL backend" OFF)
option(MEW4G_ENABLE_DXVK_DXGI "Build DXVK's DXGI layer" ON)
option(MEW4G_ENABLE_DXVK_D3D11 "Build DXVK's D3D11 (and D3D10) layer" ON)
option(MEW4G_ENABLE_DXVK_D3D9 "Build DXVK's D3D9 layer" ON)
option(MEW4G_ENABLE_DXVK_D3D8 "Build DXVK's D3D8 layer" ON)
option(MEW4G_ENABLE_DXVK_DDRAW "Build DXVK's DirectDraw layer" ON)
option(MEW4G_ENABLE_DXGL "Build DXVK-Sarek's OpenGL backend (dxgl)" ON)
option(MEW4G_ENABLE_LEGACY_DX "Build the native DirectDraw / legacy DirectX (D3D3-7) core" OFF)

# Override the layer options only for this configuration, without changing the
# cached choices so re-enabling DXVK restores the user's previous selection.
if(MEW4G_DISABLE_DXVK)
    set(MEW4G_ENABLE_DXVK_DXGI OFF)
    set(MEW4G_ENABLE_DXVK_D3D11 OFF)
    set(MEW4G_ENABLE_DXVK_D3D9 OFF)
    set(MEW4G_ENABLE_DXVK_D3D8 OFF)
    set(MEW4G_ENABLE_DXVK_DDRAW OFF)
    set(MEW4G_ENABLE_DXGL OFF)
endif()

set(MEW4G_FFMPEG_EXTRA_DECODERS "" CACHE STRING
    "Additional FFmpeg decoders to enable (comma-separated, e.g. msmpeg4v3)")

if((MEW4G_ENABLE_DXVK_D3D8 OR MEW4G_ENABLE_DXVK_DDRAW) AND NOT MEW4G_ENABLE_DXVK_D3D9)
    message(FATAL_ERROR "DXVK's D3D8 and DirectDraw layers require MEW4G_ENABLE_DXVK_D3D9")
endif()

if(MEW4G_ENABLE_DXGL AND NOT MEW4G_ENABLE_DXVK_D3D9 AND NOT MEW4G_ENABLE_DXVK_D3D11)
    message(FATAL_ERROR "MEW4G_ENABLE_DXGL requires DXVK's D3D9 or D3D11 layer")
endif()

if(MEW4G_ENABLE_DSOAL AND NOT MEW4G_ENABLE_OPENAL)
    message(WARNING "MEW4G_ENABLE_DSOAL requires MEW4G_ENABLE_OPENAL; dsoal is disabled")
endif()

# Some tests only make sense with the matching src/config.h toggles enabled.
file(READ "${CMAKE_SOURCE_DIR}/src/config.h" MEW4G_CONFIG_H)
function(mew4g_config_flag name out)
    string(REGEX MATCH "#define[ \t]+${name}[ \t]+([0-9]+)" _m "${MEW4G_CONFIG_H}")
    if(CMAKE_MATCH_1)
        set(${out} ${CMAKE_MATCH_1} PARENT_SCOPE)
    else()
        set(${out} 0 PARENT_SCOPE)
    endif()
endfunction()
mew4g_config_flag(MEW4G_BUILTIN_MSVCRT MEW4G_CFG_BUILTIN_MSVCRT)
mew4g_config_flag(MEW4G_VIRTUAL_GAMEPAD MEW4G_CFG_VIRTUAL_GAMEPAD)
mew4g_config_flag(MEW4G_DINPUT_GAMEPAD MEW4G_CFG_DINPUT_GAMEPAD)

# GCC's module scanner assumes libstdc++ headers even when using libc++.
# None of the runtime targets use C++ modules.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -m32 -fno-pie -fno-stack-protector -g -Os -Wall -Wextra -Wno-unused-parameter")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -m32 -fno-pie -fno-stack-protector -fno-exceptions -fno-rtti -fno-threadsafe-statics -g -Os -Wall -Wextra -Wno-unused-parameter")
set(CMAKE_ASM_FLAGS "${CMAKE_ASM_FLAGS} -m32 -g")
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -m32 -no-pie -Wl,--export-dynamic")
set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -m32")

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL3 REQUIRED sdl3)

# ---------------------------------------------------------------------------
# Static musl + libc++ bring-up (MEW4G_STATIC_MUSL)
#
# This mode is being brought up incrementally. The probe target validates the
# pieces that do not depend on DXVK: musl/libc++ static linking, the static
# dlopen bootstrap, and the generated SDL call-through wrappers.
# ---------------------------------------------------------------------------
if(MEW4G_STATIC_MUSL)
    find_program(MEW4G_HOST_GCC NAMES gcc REQUIRED)
    find_program(MEW4G_PYTHON3 NAMES python3 REQUIRED)

    set(MEW4G_GEN_DIR "${CMAKE_BINARY_DIR}/generated")
    file(MAKE_DIRECTORY "${MEW4G_GEN_DIR}")

    set(MEW4G_STUB_BIN "${MEW4G_GEN_DIR}/static_dlopen_stub32")
    set(MEW4G_STUB_HDR "${MEW4G_GEN_DIR}/static_dlopen_stub.h")
    add_custom_command(
        OUTPUT "${MEW4G_STUB_HDR}"
        COMMAND "${MEW4G_HOST_GCC}" -m32 -fPIE -pie -Os -fno-stack-protector
                -fno-builtin -U_FORTIFY_SOURCE -fno-asynchronous-unwind-tables
                -fno-unwind-tables -fvisibility=hidden
                "${CMAKE_SOURCE_DIR}/tools/static_dlopen_stub.c"
                -o "${MEW4G_STUB_BIN}" -ldl -Wl,--build-id=none -s
        COMMAND "${MEW4G_PYTHON3}" "${CMAKE_SOURCE_DIR}/tools/embed_binary.py"
                "${MEW4G_STUB_BIN}" "${MEW4G_STUB_HDR}" mew4g_stub_elf
        DEPENDS "${CMAKE_SOURCE_DIR}/tools/static_dlopen_stub.c"
                "${CMAKE_SOURCE_DIR}/tools/embed_binary.py"
        COMMENT "Building embedded static-dlopen helper")

    set(MEW4G_SDL_ASM "${MEW4G_GEN_DIR}/sdl_wrappers.S")
    set(MEW4G_SDL_C "${MEW4G_GEN_DIR}/sdl_wrappers.c")
    set(MEW4G_VK_ASM "${MEW4G_GEN_DIR}/vk_wrappers.S")
    set(MEW4G_VK_C "${MEW4G_GEN_DIR}/vk_wrappers.c")
    add_custom_command(
        OUTPUT "${MEW4G_SDL_ASM}" "${MEW4G_SDL_C}" "${MEW4G_VK_ASM}" "${MEW4G_VK_C}"
        COMMAND "${MEW4G_PYTHON3}" "${CMAKE_SOURCE_DIR}/tools/gen_sdl_wrappers.py"
                --include /usr/include/SDL3
                --asm-out "${MEW4G_SDL_ASM}" --c-out "${MEW4G_SDL_C}"
                --vk-include /usr/include/vulkan
                --vk-asm-out "${MEW4G_VK_ASM}" --vk-c-out "${MEW4G_VK_C}"
        DEPENDS "${CMAKE_SOURCE_DIR}/tools/gen_sdl_wrappers.py"
        COMMENT "Generating host call-through wrappers")

    add_custom_target(mew4g_musl_generated
        DEPENDS "${MEW4G_STUB_HDR}" "${MEW4G_SDL_ASM}" "${MEW4G_SDL_C}"
                "${MEW4G_VK_ASM}" "${MEW4G_VK_C}")
endif()

# Bake the vendored DejaVuSans.ttf into the binary so GDI text rendering works
# out of the box without scanning host /usr/share/fonts.
set(MEW4G_FALLBACK_FONT_TTF "${CMAKE_SOURCE_DIR}/third_party/dejavu/DejaVuSans.ttf")
find_program(MEW4G_PYTHON3 NAMES python3 REQUIRED)
set(MEW4G_FONT_GEN_DIR "${CMAKE_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${MEW4G_FONT_GEN_DIR}")
set(MEW4G_EMBEDDED_FONT_HDR "${MEW4G_FONT_GEN_DIR}/embedded_font.h")
add_custom_command(
    OUTPUT "${MEW4G_EMBEDDED_FONT_HDR}"
    COMMAND "${MEW4G_PYTHON3}" "${CMAKE_SOURCE_DIR}/tools/embed_binary.py"
            "${MEW4G_FALLBACK_FONT_TTF}" "${MEW4G_EMBEDDED_FONT_HDR}"
            mew4g_fallback_font_ttf
    DEPENDS "${MEW4G_FALLBACK_FONT_TTF}"
            "${CMAKE_SOURCE_DIR}/tools/embed_binary.py"
    COMMENT "Embedding fallback font ${MEW4G_FALLBACK_FONT_TTF}")
add_custom_target(mew4g_embedded_font DEPENDS "${MEW4G_EMBEDDED_FONT_HDR}")

set(SOURCES
    src/main.cpp
    src/core/log.cpp
    src/core/arena.cpp
    src/core/heap.cpp
    src/core/teb.cpp
    src/core/guest_thread.cpp
    src/core/sdl_thread.cpp
    src/core/sync.cpp
    src/core/early_init.cpp
    src/core/guest_stack.S
    src/core/crt_helpers.S
    src/core/profiler.cpp
    src/core/handles.cpp
    src/core/strings.cpp
    src/core/unicode.cpp
    src/core/time.cpp
    src/core/frame_limit.cpp
    src/core/wait_wake.cpp
    src/pe/image.cpp
    src/pe/loader.cpp
    src/pe/pe_path.cpp
    src/pe/resource.cpp
    src/loader/asi_loader.cpp
    src/module/module.cpp
    src/module/stubs.cpp
    src/generated/mew4g_exports.cpp
    src/generated/mew4g_stubs.S
    src/vfs/vfs.cpp
    src/bridge/ui_bridge.cpp
    src/bridge/gamepad.cpp
    src/bridge/gl_context.cpp
    src/bridge/audio_out.cpp
    src/bridge/host_thread.cpp
    src/bridge/vk_bridge.cpp
    src/bridge/gfx_backend.cpp
    src/bridge/redbook.cpp
    src/bridge/vulkan_surface.cpp
    src/win32/user32/window_state.cpp
    src/win32/user32/input.cpp
    src/win32/user32/window.cpp
    src/win32/user32/input_events.cpp
    src/win32/user32/rawinput_dialog.cpp
    src/win32/user32/menu.cpp
    src/win32/user32/window_query.cpp
    src/win32/user32/icons.cpp
    src/win32/user32/dialog.cpp
    src/win32/user32/misc.cpp
    src/win32/user32/exports.cpp
    src/win32/kernel32/thread.cpp
    src/win32/kernel32/fibers.cpp
    src/win32/kernel32/toolhelp.cpp
    src/win32/xinput.cpp
    src/win32/sockets.cpp
    src/win32/advapi32.cpp
    src/win32/registry_yaml.cpp
    third_party/mini-yaml/yaml/Yaml.cpp
    src/win32/advapi_crypto.cpp
    src/win32/advapi_security.cpp
    src/win32/services.cpp
    src/win32/dinput8.cpp
    src/win32/shell32.cpp
    src/win32/comctl32.cpp
    src/win32/kernelbase.cpp
    src/win32/kernel32/file_find.cpp
    src/win32/kernel32/time_extra.cpp
    src/win32/winmm.cpp
    src/win32/kernel32/exceptions.cpp
    src/win32/waveout.cpp
    src/win32/opengl32.cpp
    src/win32/d3d_bridge.cpp
    src/win32/d3dcompiler_stub.cpp
    src/win32/crt_extras.cpp
    src/win32/xact.cpp
    src/win32/xaudio.cpp
    src/win32/ole32.cpp
    src/win32/kernel32/sysinfo.cpp
    src/win32/guest_env.cpp
    src/win32/kernel32/process_extra.cpp
    src/win32/psapi.cpp
    src/win32/kernel32/profile.cpp
    src/win32/oleaut32.cpp
    src/win32/shlwapi.cpp
    src/win32/ntdll_compat.cpp
    src/win32/mmdevice.cpp
    src/win32/wasapi.cpp
    src/win32/openal_driver.cpp
    src/win32/dsound/dsound.cpp
    src/win32/gdi/gdi.cpp
    src/win32/gdi/surface.cpp
    src/win32/gdi/bitmap.cpp
    src/win32/gdi/drawing.cpp
    src/win32/gdi/text.cpp
    src/win32/gdi/font.cpp
    src/win32/gdi/region.cpp
    src/win32/gdi/palette.cpp
    src/win32/gdi/metafile.cpp
    src/win32/kernel32/common.cpp
    src/win32/kernel32/file.cpp
    src/win32/kernel32/file_notify.cpp
    src/win32/kernel32/mapping.cpp
    src/win32/kernel32/io_completion.cpp
    src/win32/kernel32/pipes.cpp
    src/win32/kernel32/process.cpp
    src/win32/kernel32/memory.cpp
    src/win32/kernel32/time.cpp
    src/win32/kernel32/timer.cpp
    src/win32/kernel32/strings.cpp
    src/win32/kernel32/console.cpp
    src/win32/kernel32/locale.cpp
    src/win32/kernel32/surface.cpp
    src/win32/kernel32/threadpool.cpp
    src/win32/kernel32/exports.cpp
    src/win32/msvcrt.cpp
    src/win32/ucrt.cpp
    src/win32/gdiplus.cpp
    src/win32/msvcrt_eh.cpp
    src/win32/msvcrt_eh.S
    src/win32/msvcrt_ci.S
    src/win32/comdlg32.cpp
    src/win32/imm32.cpp
    src/win32/netapi32.cpp
    src/win32/wininet.cpp
    src/win32/winhttp.cpp
    src/win32/wldap32.cpp
    src/win32/idn.cpp
    src/win32/normaliz.cpp
    src/win32/iphlpapi.cpp
    src/win32/bcrypt.cpp
    src/win32/mswsock.cpp
    src/win32/crypt32_extras.cpp
    src/win32/msacm.cpp
    src/win32/version.cpp
    src/win32/wintrust.cpp
    src/win32/imagehlp.cpp
    src/win32/rpcrt4.cpp
    src/win32/mf.cpp
    src/win32/vfw.cpp
    src/win32/wmvcore.cpp
    src/win32/galaxy_api.cpp
    src/win32/ghost_storage.cpp
    src/win32/setupapi.cpp
    src/win32/powrprof.cpp
    src/win32/sensapi.cpp
    src/win32/wtsapi32.cpp
    src/win32/secur32.cpp
)

# dsoal is compiled directly into the runtime rather than shipped as a PE DLL.
# It is pinned to the last C implementation; upstream master has since been
# rewritten in C++ and no longer matches these compat headers.
# The compat headers in src/win32/dsound/compat provide the Windows SDK surface it
# needs; -fshort-wchar gives it 16-bit WCHAR and -mstackrealign makes its
# stdcall exports safe to call from guests with 4-byte stack alignment.
if(MEW4G_ENABLE_OPENAL AND MEW4G_ENABLE_DSOAL)
add_library(dsoal STATIC
    third_party/dsoal/buffer.c
    third_party/dsoal/capture.c
    third_party/dsoal/debug.c
    third_party/dsoal/dsound8.c
    third_party/dsoal/dsound_main.c
    third_party/dsoal/duplex.c
    third_party/dsoal/eax.c
    third_party/dsoal/primary.c
    third_party/dsoal/propset.c
    third_party/dsoal/voiceman.c
)
target_include_directories(dsoal PRIVATE
    ${CMAKE_SOURCE_DIR}/src/win32/dsound/compat
    ${CMAKE_SOURCE_DIR}/third_party/dsoal
    ${CMAKE_SOURCE_DIR}/third_party/dsoal/include
    ${CMAKE_SOURCE_DIR}/third_party/dsoal/include/AL
)
target_compile_definitions(dsoal PRIVATE
    COBJMACROS _WIN32 WINVER=0x0600 WIN32_WINNT=0x0600
)
target_compile_options(dsoal PRIVATE
    -m32 -msse2 -mfpmath=sse -fno-math-errno -fshort-wchar -mstackrealign
    -fno-strict-aliasing -fno-stack-protector -fno-exceptions -w
)
set_target_properties(dsoal PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
endif() # MEW4G_ENABLE_OPENAL AND MEW4G_ENABLE_DSOAL

# The vendored kcat/openal-soft fork is the backend dsoal talks to. It is built
# as a static library and linked straight into the runtime: there is no
# libopenal.so to find, load, or version-skew against, and EAXSet/EAXGet are
# ordinary symbols instead of extension lookups.
set(_mew4g_saved_c_flags "${CMAKE_C_FLAGS}")
set(_mew4g_saved_cxx_flags "${CMAKE_CXX_FLAGS}")
set(_mew4g_saved_c_flags_debug "${CMAKE_C_FLAGS_DEBUG}")
set(_mew4g_saved_cxx_flags_debug "${CMAKE_CXX_FLAGS_DEBUG}")
# Key 32-bit code generation (and the matching force_align_arg_pointer exports)
# off CMAKE_SIZEOF_VOID_P, which CMake probed before -m32 was added.
set(CMAKE_SIZEOF_VOID_P 4)
if(NOT EXISTS "${SDL3_DIR}/SDL3Config.cmake")
    # pkg-config on this host reports the 64-bit libdir; the vendored audio
    # libraries need the 32-bit CMake package to match the runtime.
    set(SDL3_DIR "/usr/lib/i386-linux-gnu/cmake/SDL3" CACHE PATH "" FORCE)
endif()

if(MEW4G_ENABLE_OPENAL)
set(ALSOFT_EAX ON CACHE BOOL "" FORCE)
# OpenAL is a playback backend for the SDL audio bridge only. Compile just its
# SDL3 backend; the always-present Null backend remains as a fail-safe.
set(ALSOFT_BACKEND_SDL3 ON CACHE BOOL "" FORCE)
set(ALSOFT_REQUIRE_SDL3 ON CACHE BOOL "" FORCE)
set(ALSOFT_BACKEND_SDL2 OFF CACHE BOOL "" FORCE)
set(ALSOFT_BACKEND_PIPEWIRE OFF CACHE BOOL "" FORCE)
set(ALSOFT_BACKEND_PULSEAUDIO OFF CACHE BOOL "" FORCE)
set(ALSOFT_BACKEND_ALSA OFF CACHE BOOL "" FORCE)
set(ALSOFT_BACKEND_OSS OFF CACHE BOOL "" FORCE)
set(ALSOFT_BACKEND_JACK OFF CACHE BOOL "" FORCE)
set(ALSOFT_BACKEND_PORTAUDIO OFF CACHE BOOL "" FORCE)
set(ALSOFT_BACKEND_WAVE OFF CACHE BOOL "" FORCE)
set(ALSOFT_BACKEND_SOLARIS OFF CACHE BOOL "" FORCE)
set(ALSOFT_BACKEND_SNDIO OFF CACHE BOOL "" FORCE)
set(ALSOFT_BACKEND_COREAUDIO OFF CACHE BOOL "" FORCE)
set(ALSOFT_BACKEND_OBOE OFF CACHE BOOL "" FORCE)
set(ALSOFT_BACKEND_OPENSL OFF CACHE BOOL "" FORCE)
set(ALSOFT_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ALSOFT_UTILS OFF CACHE BOOL "" FORCE)
set(ALSOFT_TESTS OFF CACHE BOOL "" FORCE)
set(ALSOFT_INSTALL OFF CACHE BOOL "" FORCE)
set(ALSOFT_UPDATE_BUILD_VERSION OFF CACHE BOOL "" FORCE)
set(ALSOFT_ENABLE_MODULES OFF CACHE BOOL "" FORCE)
set(LIBTYPE STATIC CACHE STRING "" FORCE)
# Debug info in this subproject trips a dwarf2out ICE in GCC 16, and we do not
# need it for a vendored dependency.
# Keep the toolchain's sysroot/libc++ flags when OpenAL resets the global
# flags (fmt and the rest of the vendored C++ must see musl + libc++).
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS_INIT} -m32 -fno-pie -Os")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS_INIT} -m32 -fno-pie -Os")
set(CMAKE_C_FLAGS_DEBUG "-g0")
set(CMAKE_CXX_FLAGS_DEBUG "-g0")
if(MEW4G_STATIC_MUSL)
    # RTKit propagates RLIMIT_RTTIME to every thread and would drag musl's
    # thread machinery into the link; the runtime sets scheduling directly.
    set(ALSOFT_RTKIT OFF CACHE BOOL "" FORCE)
endif()
add_subdirectory(third_party/openal-soft EXCLUDE_FROM_ALL)
target_include_directories(OpenAL PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_options(OpenAL PRIVATE -mstackrealign)
endif() # MEW4G_ENABLE_OPENAL

# FAudio is the XAudio2 implementation, built as a static library.
if(MEW4G_ENABLE_FAUDIO)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_FAUDIO_TESTS OFF CACHE BOOL "" FORCE)
set(FAUDIO_BUILD_UTILS OFF CACHE BOOL "" FORCE)
set(FAUDIO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FAUDIO_INSTALL OFF CACHE BOOL "" FORCE)
set(BUILD_UTILS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_SDL3 ON CACHE BOOL "" FORCE)
set(XNASONG OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/FAudio-26.10 EXCLUDE_FROM_ALL)
target_include_directories(FAudio-static PRIVATE ${CMAKE_SOURCE_DIR}/src)
if(MEW4G_ENABLE_XWMA)
    target_compile_definitions(FAudio-static PRIVATE HAVE_WMADEC=1 MEW4G_FFMPEG_WMA=1)
    target_sources(FAudio-static PRIVATE ${CMAKE_SOURCE_DIR}/third_party/xwma_ffmpeg.c)
endif()
endif() # MEW4G_ENABLE_FAUDIO
set(CMAKE_C_FLAGS "${_mew4g_saved_c_flags}")
set(CMAKE_CXX_FLAGS "${_mew4g_saved_cxx_flags}")
set(CMAKE_C_FLAGS_DEBUG "${_mew4g_saved_c_flags_debug}")
set(CMAKE_CXX_FLAGS_DEBUG "${_mew4g_saved_cxx_flags_debug}")

# SDL3_mixer provides FLAC decoding for winmm redbook (CD-audio) playback.
# Use the vendored dr_flac decoder and skip every optional codec so the only
# extra dependency is the SDL3 library we already link.
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(SDLMIXER_TESTS OFF CACHE BOOL "" FORCE)
set(SDLMIXER_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDLMIXER_INSTALL OFF CACHE BOOL "" FORCE)
set(SDLMIXER_VENDORED ON CACHE BOOL "" FORCE)
set(SDLMIXER_DEPS_SHARED OFF CACHE BOOL "" FORCE)
set(SDLMIXER_AIFF OFF CACHE BOOL "" FORCE)
set(SDLMIXER_WAVE OFF CACHE BOOL "" FORCE)
set(SDLMIXER_VOC OFF CACHE BOOL "" FORCE)
set(SDLMIXER_AU OFF CACHE BOOL "" FORCE)
set(SDLMIXER_FLAC ON CACHE BOOL "" FORCE)
set(SDLMIXER_FLAC_LIBFLAC OFF CACHE BOOL "" FORCE)
set(SDLMIXER_FLAC_DRFLAC ON CACHE BOOL "" FORCE)
set(SDLMIXER_GME OFF CACHE BOOL "" FORCE)
set(SDLMIXER_MOD OFF CACHE BOOL "" FORCE)
set(SDLMIXER_MP3 OFF CACHE BOOL "" FORCE)
set(SDLMIXER_MIDI OFF CACHE BOOL "" FORCE)
set(SDLMIXER_OPUS OFF CACHE BOOL "" FORCE)
set(SDLMIXER_VORBIS_STB OFF CACHE BOOL "" FORCE)
set(SDLMIXER_VORBIS_VORBISFILE OFF CACHE BOOL "" FORCE)
set(SDLMIXER_WAVPACK OFF CACHE BOOL "" FORCE)
if(MEW4G_ENABLE_REDBOOK)
add_subdirectory(third_party/SDL_mixer EXCLUDE_FROM_ALL)
endif() # MEW4G_ENABLE_REDBOOK

# FreeType is built from the vendored 2.15.0 tree and linked statically.
unset(ZLIB_FOUND CACHE)
unset(ZLIB_FOUND)
set(ZLIB_FOUND FALSE)
set(FT_DISABLE_ZLIB TRUE CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 TRUE CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG TRUE CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ TRUE CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI TRUE CACHE BOOL "" FORCE)
set(FT_DISABLE_HVF TRUE CACHE BOOL "" FORCE)
add_subdirectory(third_party/freetype-2.15.0 EXCLUDE_FROM_ALL)

# LibTomCrypt and the vendored LibTomMath provider implement cryptographic operations.
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/libtommath EXCLUDE_FROM_ALL)
# Wire the in-tree target directly instead of searching for an installed package.
set(WITH_LTM OFF CACHE BOOL "" FORCE)
set(WITH_TFM OFF CACHE BOOL "" FORCE)
set(WITH_GMP OFF CACHE BOOL "" FORCE)
set(WITH_PTHREAD OFF CACHE BOOL "" FORCE)
# Global CMAKE_INTERPROCEDURAL_OPTIMIZATION covers libtomcrypt too; avoid
# its redundant nested IPO probe, which drops cross-toolchain variables.
set(COMPILE_LTO OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/libtomcrypt EXCLUDE_FROM_ALL)
target_compile_definitions(libtomcrypt PUBLIC LTM_DESC USE_LTM)
target_link_libraries(libtomcrypt PUBLIC libtommath)

# Share one FFmpeg build between the optional WMV reader, the AVI writer and
# xWMA audio. It always comes from the vendored third_party/FFmpeg-n9.1 tree;
# system FFmpeg packages are never used.
if(MEW4G_ENABLE_WMV OR MEW4G_ENABLE_AVIFILE OR (MEW4G_ENABLE_FAUDIO AND MEW4G_ENABLE_XWMA))
    include(ExternalProject)
    find_program(MEW4G_MAKE NAMES gmake make REQUIRED)
    set(MEW4G_FFMPEG_SOURCE "${CMAKE_SOURCE_DIR}/third_party/FFmpeg-n9.1")
    set(MEW4G_FFMPEG_BUILD "${CMAKE_BINARY_DIR}/ffmpeg-static")
    if(MEW4G_STATIC_MUSL)
        set(_mew4g_ffmpeg_cflags "${CMAKE_C_FLAGS_INIT} -Os")
        set(_mew4g_ffmpeg_ldflags "${CMAKE_C_FLAGS_INIT} -static -no-pie")
    else()
        set(_mew4g_ffmpeg_cflags "-m32 -fno-pie -Os")
        set(_mew4g_ffmpeg_ldflags "-m32 -no-pie")
    endif()
    set(_mew4g_ffmpeg_lto)
    if(MEW4G_ENABLE_LTO)
        set(_mew4g_ffmpeg_lto --enable-lto)
    endif()
    # FFmpeg's hand-written x86 kernels are what make WMV3/VC-1 decoding and
    # swscale fast; --disable-x86asm left only the inline-asm fallbacks, which
    # is several times slower. They need nasm, so keep the old behaviour when
    # it is not installed. FFmpeg's runtime CPU detection still selects the
    # best level, so the binary keeps running on CPUs without SSE2/AVX.
    find_program(MEW4G_NASM NAMES nasm)
    if(MEW4G_NASM)
        set(_mew4g_ffmpeg_asm "--x86asmexe=${MEW4G_NASM}")
    else()
        message(STATUS "nasm not found: FFmpeg is built without its SIMD assembly")
        set(_mew4g_ffmpeg_asm --disable-x86asm)
    endif()
    set(_mew4g_ffmpeg_media --disable-avformat --disable-swresample --disable-swscale)
    set(_mew4g_ffmpeg_features)
    set(_mew4g_ffmpeg_decoders "wmav2,wmapro")
    set(_mew4g_ffmpeg_libs "${MEW4G_FFMPEG_BUILD}/libavcodec/libavcodec.a"
                          "${MEW4G_FFMPEG_BUILD}/libavutil/libavutil.a")
    if(MEW4G_ENABLE_WMV OR MEW4G_ENABLE_AVIFILE)
        # Both need the mux/demux core and swscale; the AVI writer opens its
        # output through the file protocol.
        set(_mew4g_ffmpeg_media --enable-avformat --enable-swscale
            --enable-protocol=file)
        set(_mew4g_ffmpeg_libs "${MEW4G_FFMPEG_BUILD}/libavformat/libavformat.a"
            "${MEW4G_FFMPEG_BUILD}/libavcodec/libavcodec.a"
            "${MEW4G_FFMPEG_BUILD}/libswscale/libswscale.a"
            "${MEW4G_FFMPEG_BUILD}/libavutil/libavutil.a")
    endif()
    if(MEW4G_ENABLE_AVIFILE)
        # avifil32 writes AVI with MJPEG (the default our AVISaveOptions
        # picks) or uncompressed frames when the guest asks for BI_RGB.
        list(APPEND _mew4g_ffmpeg_features
            --enable-muxer=avi --enable-encoder=mjpeg,rawvideo)
    endif()
    if(MEW4G_ENABLE_WMV)
        list(APPEND _mew4g_ffmpeg_features --enable-swresample --enable-demuxer=asf)
        set(_mew4g_ffmpeg_decoders "wmv1,wmv2,wmv3,vc1,wmav1,wmav2,wmapro,wmalossless")
        set(_mew4g_ffmpeg_libs "${MEW4G_FFMPEG_BUILD}/libavformat/libavformat.a"
            "${MEW4G_FFMPEG_BUILD}/libavcodec/libavcodec.a"
            "${MEW4G_FFMPEG_BUILD}/libswresample/libswresample.a"
            "${MEW4G_FFMPEG_BUILD}/libswscale/libswscale.a"
            "${MEW4G_FFMPEG_BUILD}/libavutil/libavutil.a")
    endif()
    if(MEW4G_FFMPEG_EXTRA_DECODERS)
        string(APPEND _mew4g_ffmpeg_decoders ",${MEW4G_FFMPEG_EXTRA_DECODERS}")
    endif()
    ExternalProject_Add(mew4g_ffmpeg
        SOURCE_DIR "${MEW4G_FFMPEG_SOURCE}" BINARY_DIR "${MEW4G_FFMPEG_BUILD}"
        DOWNLOAD_COMMAND ""
        CONFIGURE_COMMAND "${MEW4G_FFMPEG_SOURCE}/configure"
            --cc=${CMAKE_C_COMPILER} --arch=x86 --target-os=linux
            "--extra-cflags=${_mew4g_ffmpeg_cflags}" "--extra-ldflags=${_mew4g_ffmpeg_ldflags}"
            --disable-everything --disable-programs --disable-doc
            --enable-small --disable-network --disable-autodetect --disable-pthreads
            --disable-w32threads --disable-os2threads ${_mew4g_ffmpeg_asm}
            --disable-shared --enable-static ${_mew4g_ffmpeg_lto}
            --disable-avdevice --disable-avfilter
            "--enable-decoder=${_mew4g_ffmpeg_decoders}"
            ${_mew4g_ffmpeg_media} ${_mew4g_ffmpeg_features}
        BUILD_COMMAND "${MEW4G_MAKE}" -j4 BUILD_ALWAYS TRUE INSTALL_COMMAND ""
        BUILD_BYPRODUCTS ${_mew4g_ffmpeg_libs})
    if(MEW4G_ENABLE_FAUDIO AND MEW4G_ENABLE_XWMA)
        add_dependencies(FAudio-static mew4g_ffmpeg)
        target_include_directories(FAudio-static PRIVATE "${MEW4G_FFMPEG_BUILD}" "${MEW4G_FFMPEG_SOURCE}")
        target_link_libraries(FAudio-static PUBLIC ${_mew4g_ffmpeg_libs} m)
        if(MEW4G_STATIC_MUSL)
            target_compile_definitions(FAudio-static PRIVATE MEW4G_STATIC_MUSL=1 _GNU_SOURCE)
        endif()
    endif()
    if(MEW4G_ENABLE_WMV OR MEW4G_ENABLE_AVIFILE)
        set(MEW4G_WMV_INCLUDE_DIRS "${MEW4G_FFMPEG_BUILD}" "${MEW4G_FFMPEG_SOURCE}")
    endif()
endif()

if(MEW4G_STATIC_MUSL)
    list(APPEND SOURCES
        src/loader/static_dlopen.cpp
        src/bridge/sdl_dlopen.cpp
        "${MEW4G_SDL_ASM}"
        "${MEW4G_SDL_C}"
        "${MEW4G_VK_ASM}"
        "${MEW4G_VK_C}")
    set_source_files_properties("${MEW4G_SDL_ASM}" "${MEW4G_VK_ASM}" PROPERTIES LANGUAGE ASM)
endif()

if(MEW4G_ENABLE_STEAM)
    list(APPEND SOURCES
        src/win32/steam_bridge.cpp
        src/generated/steam_bridge_generated.cpp
        src/generated/steam_bridge_generated.S
        src/generated/steam_legacy_generated.cpp
        src/generated/steam_legacy_generated.S)
endif()

set(MEW4G_CONFIG_DEFS)
if(NOT MEW4G_ENABLE_OPENAL)
    list(APPEND MEW4G_CONFIG_DEFS MEW4G_NO_OPENAL)
endif()
if(NOT MEW4G_ENABLE_DSOAL OR NOT MEW4G_ENABLE_OPENAL)
    list(APPEND MEW4G_CONFIG_DEFS MEW4G_NO_DSOAL)
endif()
if(NOT MEW4G_ENABLE_FAUDIO)
    list(APPEND MEW4G_CONFIG_DEFS MEW4G_NO_FAUDIO)
endif()
if(NOT MEW4G_ENABLE_STEAM)
    list(APPEND MEW4G_CONFIG_DEFS MEW4G_NO_STEAM)
endif()
if(NOT MEW4G_ENABLE_GALAXY)
    list(APPEND MEW4G_CONFIG_DEFS MEW4G_NO_GALAXY)
endif()
if(NOT MEW4G_ENABLE_REDBOOK)
    list(APPEND MEW4G_CONFIG_DEFS MEW4G_NO_REDBOOK)
endif()
if(NOT MEW4G_ENABLE_WMV)
    list(APPEND MEW4G_CONFIG_DEFS MEW4G_NO_WMV)
endif()
if(NOT MEW4G_ENABLE_AVIFILE)
    list(APPEND MEW4G_CONFIG_DEFS MEW4G_NO_AVIFILE)
endif()
if(MEW4G_DISABLE_DXVK)
    list(APPEND MEW4G_CONFIG_DEFS MEW4G_DISABLE_DXVK)
endif()
if(MEW4G_ENABLE_DXVK_DXGI)
    list(APPEND MEW4G_CONFIG_DEFS MEW4G_DXVK_DXGI)
endif()
if(MEW4G_ENABLE_DXVK_D3D11)
    list(APPEND MEW4G_CONFIG_DEFS MEW4G_DXVK_D3D11)
endif()
if(MEW4G_ENABLE_DXVK_D3D9)
    list(APPEND MEW4G_CONFIG_DEFS MEW4G_DXVK_D3D9)
endif()
if(MEW4G_ENABLE_DXVK_D3D8)
    list(APPEND MEW4G_CONFIG_DEFS MEW4G_DXVK_D3D8)
endif()
if(MEW4G_ENABLE_DXVK_DDRAW)
    list(APPEND MEW4G_CONFIG_DEFS MEW4G_DXVK_DDRAW)
endif()
if(MEW4G_ENABLE_DXGL)
    list(APPEND MEW4G_CONFIG_DEFS MEW4G_DXGL)
endif()
if(MEW4G_ENABLE_LEGACY_DX AND MEW4G_ENABLE_DXVK_DDRAW)
    list(APPEND SOURCES src/win32/ddraw_native.cpp)
    list(APPEND MEW4G_CONFIG_DEFS MEW4G_LEGACY_DX)
endif()

set(MEW4G_AUDIO_LIBS)
if(MEW4G_ENABLE_WMV OR MEW4G_ENABLE_AVIFILE)
    list(APPEND MEW4G_AUDIO_LIBS ${_mew4g_ffmpeg_libs} m)
endif()
if(MEW4G_ENABLE_FAUDIO)
    list(APPEND MEW4G_AUDIO_LIBS FAudio-static)
endif()
if(MEW4G_ENABLE_DSOAL AND MEW4G_ENABLE_OPENAL)
    list(APPEND MEW4G_AUDIO_LIBS dsoal OpenAL::OpenAL)
endif()
if(MEW4G_ENABLE_REDBOOK)
    list(APPEND MEW4G_AUDIO_LIBS SDL3_mixer::SDL3_mixer)
endif()

# ---------------------------------------------------------------------------
# Static registry (src/static_registry.txt, tools/static_registry.py)
#
# The table is generated at configure time and compiled into the runtime, which
# re-applies it after every registry load. Editing the spec triggers a
# reconfigure (CMAKE_CONFIGURE_DEPENDS), so no extra step is needed.
# ---------------------------------------------------------------------------
set(MEW4G_STATIC_REGISTRY_CPP "${CMAKE_BINARY_DIR}/generated/static_registry_data.cpp")
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/generated")
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/static_registry.py"
                "${CMAKE_SOURCE_DIR}/src/static_registry.txt"
                "${MEW4G_STATIC_REGISTRY_CPP}"
        RESULT_VARIABLE _mew4g_static_registry_result
        OUTPUT_VARIABLE _mew4g_static_registry_out
        ERROR_VARIABLE _mew4g_static_registry_err)
    if(NOT _mew4g_static_registry_result EQUAL 0)
        message(FATAL_ERROR "static registry: ${_mew4g_static_registry_err}")
    endif()
    message(STATUS "${_mew4g_static_registry_out}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 "${CMAKE_SOURCE_DIR}/src/static_registry.txt"
                 "${CMAKE_SOURCE_DIR}/tools/static_registry.py")
else()
    message(WARNING "Python3 not found: the static registry table is empty")
    file(WRITE "${MEW4G_STATIC_REGISTRY_CPP}"
         "/* Python3 was not found when this build was configured. */\n"
         "#include \"win32/static_registry.h\"\n"
         "const Mew4gStaticRegValue g_mew4g_static_registry[] = "
         "{{nullptr, nullptr, nullptr, nullptr}};\n"
         "const u32 g_mew4g_static_registry_count = 0;\n")
endif()

# Unicode tables, case mapping and normalization for the wide-character APIs
# (src/core/unicode.cpp). Built in-tree: the static-musl configuration cannot
# use a host package, and the library is a single translation unit plus tables.
set(MEW4G_UTF8PROC_DIR "${CMAKE_SOURCE_DIR}/third_party/utf8proc-2.12.0")
# utf8proc.c #includes utf8proc_data.c, so the tables are not a separate TU.
add_library(mew4g_utf8proc STATIC "${MEW4G_UTF8PROC_DIR}/utf8proc.c")
target_include_directories(mew4g_utf8proc PUBLIC "${MEW4G_UTF8PROC_DIR}")
target_compile_options(mew4g_utf8proc PRIVATE -w)

add_executable(mew4g ${SOURCES} "${MEW4G_STATIC_REGISTRY_CPP}")
target_link_libraries(mew4g PRIVATE mew4g_utf8proc)
target_compile_definitions(mew4g PRIVATE
    MEW4G_GIT_HASH="${MEW4G_GIT_HASH}"
    _FILE_OFFSET_BITS=64)


# The Steamworks bridge (steam_api.dll built-in) is opt-in
# (MEW4G_ENABLE_STEAM): games that ship their own steam_api.dll load it from
# disk instead.

# The runtime finds its libraries through the loader's normal search path; a
# build-tree RUNPATH pointing at the host's 32-bit library directory is noise
# (and wrong once the binary is moved elsewhere).
set_target_properties(mew4g PROPERTIES SKIP_BUILD_RPATH TRUE)

# registry_yaml.cpp and mini-yaml throw/catch internally; the rest of the
# runtime is -fno-exceptions, so re-enable EH/RTTI for just these TUs. The
# throw sites never cross into -fno-exceptions callers: both entry points
# catch everything and return bool.
set_source_files_properties(src/win32/registry_yaml.cpp
    PROPERTIES COMPILE_OPTIONS "-fexceptions;-frtti")
set_source_files_properties(third_party/mini-yaml/yaml/Yaml.cpp
    PROPERTIES COMPILE_OPTIONS "-fexceptions;-frtti;-w")

if(MEW4G_ENABLE_WMV OR MEW4G_ENABLE_AVIFILE)
    add_dependencies(mew4g mew4g_ffmpeg)
endif()

target_include_directories(mew4g PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/third_party/dxvk-native-sarek/include
    ${CMAKE_SOURCE_DIR}/third_party/mini-yaml
    ${MEW4G_WMV_INCLUDE_DIRS}
    ${CMAKE_SOURCE_DIR}/third_party/openal-soft/include
    ${SDL3_INCLUDE_DIRS}
    ${CMAKE_SOURCE_DIR}/third_party/freetype-2.15.0/include
)

# The native DirectDraw core uses DXVK's native COM headers, not the Win32
# headers elsewhere: D7VK calls these exact vtables.
if(MEW4G_ENABLE_LEGACY_DX AND MEW4G_ENABLE_DXVK_DDRAW)
    set_source_files_properties(src/win32/ddraw_native.cpp PROPERTIES
        INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/third_party/dxvk-native-sarek/include;${CMAKE_SOURCE_DIR}/third_party/dxvk-native-sarek/include/native;${CMAKE_SOURCE_DIR}/third_party/dxvk-native-sarek/include/native/windows;${CMAKE_SOURCE_DIR}/third_party/dxvk-native-sarek/include/native/directx"
        COMPILE_OPTIONS "-fshort-wchar;-D_WIN32_WINNT=0xa00;-DNOMINMAX")
endif()

target_link_directories(mew4g PRIVATE
    ${SDL3_LIBRARY_DIRS}
)

set(DXVK_STATIC_LIBS)
if(NOT MEW4G_DISABLE_DXVK)
if(MEW4G_STATIC_MUSL)
    set(DXVK_STATIC_DIR "${CMAKE_SOURCE_DIR}/third_party/dxvk-native-sarek/build32-musl/src")
else()
    set(DXVK_STATIC_DIR "${CMAKE_SOURCE_DIR}/third_party/dxvk-native-sarek/build32/src")
endif()
if(MEW4G_ENABLE_DXVK_DXGI)
    list(APPEND DXVK_STATIC_LIBS "${DXVK_STATIC_DIR}/dxgi/libdxvk_dxgi_static.a")
endif()
if(MEW4G_ENABLE_DXVK_D3D11)
    list(APPEND DXVK_STATIC_LIBS "${DXVK_STATIC_DIR}/d3d11/libdxvk_d3d11_static.a")
endif()
if(MEW4G_ENABLE_DXVK_D3D9)
    list(APPEND DXVK_STATIC_LIBS "${DXVK_STATIC_DIR}/d3d9/libdxvk_d3d9_static.a")
endif()
if(MEW4G_ENABLE_DXVK_D3D8)
    list(APPEND DXVK_STATIC_LIBS "${DXVK_STATIC_DIR}/d3d8/libdxvk_d3d8_static.a")
endif()
if(MEW4G_ENABLE_DXVK_DDRAW)
    list(APPEND DXVK_STATIC_LIBS "${DXVK_STATIC_DIR}/ddraw/libdxvk_ddraw_static.a")
endif()
list(APPEND DXVK_STATIC_LIBS
    "${DXVK_STATIC_DIR}/dxvk/libdxvk.a"
    "${DXVK_STATIC_DIR}/util/libutil.a"
    "${DXVK_STATIC_DIR}/wsi/libwsi.a"
    "${DXVK_STATIC_DIR}/vulkan/libvkcommon.a"
    "${DXVK_STATIC_DIR}/spirv/libspirv.a"
    "${DXVK_STATIC_DIR}/loader/libloader.a")
# The DXBC compiler is part of the D3D11 (and D3D10) layer, and DXSO belongs to
# D3D9; neither tree is configured when its layer is disabled.
if(MEW4G_ENABLE_DXVK_D3D11)
    list(APPEND DXVK_STATIC_LIBS "${DXVK_STATIC_DIR}/dxbc/libdxbc.a")
endif()
if(MEW4G_ENABLE_DXVK_D3D9)
    list(APPEND DXVK_STATIC_LIBS "${DXVK_STATIC_DIR}/dxso/libdxso.a")
endif()

# The OpenGL backend archives have all their defined symbols prefixed by
# tools/prefix_dxgl_symbols.py so they can be linked next to the Vulkan
# backend in the same executable without colliding C++ class names.
if(MEW4G_ENABLE_DXGL)
    if(MEW4G_STATIC_MUSL)
        set(DXVK_DXGL_STATIC_DIR "${CMAKE_SOURCE_DIR}/third_party/dxvk-native-sarek/build32-musl/dxgl-static")
    else()
        set(DXVK_DXGL_STATIC_DIR "${CMAKE_SOURCE_DIR}/third_party/dxvk-native-sarek/build32/dxgl-static")
    endif()
    if(MEW4G_ENABLE_DXVK_D3D11)
        list(APPEND DXVK_STATIC_LIBS
            "${DXVK_DXGL_STATIC_DIR}/libdxbc_gl.a"
            "${DXVK_DXGL_STATIC_DIR}/libdxvk_d3d11_gl_static.a")
    endif()
    if(MEW4G_ENABLE_DXVK_D3D9)
        list(APPEND DXVK_STATIC_LIBS
            "${DXVK_DXGL_STATIC_DIR}/libdxso_gl.a"
            "${DXVK_DXGL_STATIC_DIR}/libdxvk_d3d9_gl_static.a")
    endif()
    if(MEW4G_ENABLE_DXVK_DXGI)
        list(APPEND DXVK_STATIC_LIBS
            "${DXVK_DXGL_STATIC_DIR}/libdxvk_dxgi_gl_static.a")
    endif()
    list(APPEND DXVK_STATIC_LIBS "${DXVK_DXGL_STATIC_DIR}/libdxgl.a")
endif()

# Declare all archives as byproducts so Ninja can build a fresh tree without
# pre-existing DXVK libraries. The target runs on each build to let Meson
# track changes to its own sources and configuration.
add_custom_target(mew4g_dxvk
    COMMAND ${CMAKE_COMMAND} -E env
        MEW4G_STATIC_MUSL=${MEW4G_STATIC_MUSL}
        MUSL_SYSROOT=${MUSL_SYSROOT} LIBCXX_INCLUDE=${LIBCXX_INCLUDE}
        MEW4G_ENABLE_LTO=${MEW4G_ENABLE_LTO}
        MEW4G_ENABLE_DXVK_DXGI=${MEW4G_ENABLE_DXVK_DXGI}
        MEW4G_ENABLE_DXVK_D3D11=${MEW4G_ENABLE_DXVK_D3D11}
        MEW4G_ENABLE_DXVK_D3D9=${MEW4G_ENABLE_DXVK_D3D9}
        MEW4G_ENABLE_DXVK_D3D8=${MEW4G_ENABLE_DXVK_D3D8}
        MEW4G_ENABLE_DXVK_DDRAW=${MEW4G_ENABLE_DXVK_DDRAW}
        MEW4G_ENABLE_DXGL=${MEW4G_ENABLE_DXGL}
        sh ${CMAKE_SOURCE_DIR}/tools/build_dxvk.sh
    BYPRODUCTS ${DXVK_STATIC_LIBS}
    USES_TERMINAL VERBATIM)
add_dependencies(mew4g mew4g_dxvk)
endif() # NOT MEW4G_DISABLE_DXVK

if(MEW4G_STATIC_MUSL)
    # The vendored audio libraries are built with their SDL3 backend and export
    # an interface dependency on SDL3. In this configuration SDL is provided by
    # the generated wrappers, not by a link-time library.
    foreach(_sdl_tgt FAudio-static SDL3_mixer::SDL3_mixer OpenAL::OpenAL)
        if(TARGET ${_sdl_tgt})
            get_target_property(_sdl_alias ${_sdl_tgt} ALIASED_TARGET)
            if(_sdl_alias)
                set(_sdl_real ${_sdl_alias})
            else()
                set(_sdl_real ${_sdl_tgt})
            endif()
            get_target_property(_sdl_libs ${_sdl_real} INTERFACE_LINK_LIBRARIES)
            if(_sdl_libs)
                set(_sdl_filtered "")
                foreach(_sdl_lib ${_sdl_libs})
                    if(NOT _sdl_lib MATCHES "SDL3")
                        list(APPEND _sdl_filtered ${_sdl_lib})
                    endif()
                endforeach()
                set_target_properties(${_sdl_real} PROPERTIES
                    INTERFACE_LINK_LIBRARIES "${_sdl_filtered}")
            endif()
        endif()
    endforeach()
    target_link_libraries(mew4g PRIVATE
        # Keep the audio archives in the same group as the graphics archives.
        # With LTO the linker can emit references to static-library members
        # after that archive was already scanned (alc.cpp.o's alcEvent*
        # references are defined in events.cpp.o), so a group makes ld rescan
        # them instead of reporting undefined references.
        -Wl,--start-group
        ${MEW4G_AUDIO_LIBS}
        ${DXVK_STATIC_LIBS}
        -Wl,--end-group
        -Wl,--allow-multiple-definition
        freetype
        libtomcrypt
        # The unwinder must be grouped with libc++/libc++abi: their first
        # references to _Unwind_* arise while libc++abi is processed, i.e.
        # after a standalone libunwind.a, and would otherwise fall through to
        # the driver's libgcc_eh (whose FDE finder needs glibc's
        # _dl_find_object, absent from musl).
        -Wl,--start-group "${MUSL_SYSROOT}/lib/libunwind.a" c++ c++abi -Wl,--end-group
        pthread m)
    if(MEW4G_ENABLE_WMV OR (MEW4G_ENABLE_FAUDIO AND MEW4G_ENABLE_XWMA))
        target_link_options(mew4g PRIVATE -Wl,--wrap=sched_getaffinity)
    endif()
    if(MEW4G_ENABLE_LTO)
        # GCC's LTO backend can introduce libc calls only after archive member
        # selection; retain the corresponding musl objects before LTO runs.
        foreach(_sym strcasecmp realloc strrchr isspace isalpha sscanf strncat
                     sincosf strcat fputs sprintf fputc _exit isxdigit
                     isupper ispunct islower iscntrl strspn strcspn strcpy strstr)
            target_link_options(mew4g PRIVATE "-Wl,-u,${_sym}")
        endforeach()
    endif()
    # libunwind locates FDEs through PT_GNU_EH_FRAME; for static executables
    # the linker only emits the sorted .eh_frame_hdr index when asked.
    # Force the unwinder accessors undefined up front so they resolve from
    # LLVM libunwind: LTO appends its call-graph partitions after every
    # archive, so the C personality's references would otherwise fall through
    # to the driver's libgcc_eh, whose FDE finder needs glibc's
    # _dl_find_object (absent from musl).
    target_link_options(mew4g PRIVATE -Wl,--eh-frame-hdr
        -Wl,-u,_Unwind_GetDataRelBase -Wl,-u,_Unwind_GetIPInfo
        -Wl,-u,_Unwind_GetLanguageSpecificData -Wl,-u,_Unwind_GetRegionStart
        -Wl,-u,_Unwind_GetTextRelBase -Wl,-u,_Unwind_SetGR -Wl,-u,_Unwind_SetIP)
    target_compile_definitions(mew4g PRIVATE
        _GNU_SOURCE MEW4G_STATIC_MUSL MEW4G_STUB_EMBEDDED ${MEW4G_CONFIG_DEFS})
    target_include_directories(mew4g PRIVATE
        "${CMAKE_BINARY_DIR}" "${MEW4G_GEN_DIR}" "${LIBCXX_INCLUDE}")
    add_dependencies(mew4g mew4g_musl_generated)
else()
    target_link_libraries(mew4g PRIVATE
        # Keep the audio archives in the same group as the graphics archives.
        # With LTO the linker can emit references to static-library members
        # after that archive was already scanned (alc.cpp.o's alcEvent*
        # references are defined in events.cpp.o), so a group makes ld rescan
        # them instead of reporting undefined references.
        -Wl,--start-group
        ${MEW4G_AUDIO_LIBS}
        ${DXVK_STATIC_LIBS}
        -Wl,--end-group
        -Wl,--allow-multiple-definition
        freetype
        libtomcrypt
        ${SDL3_LIBRARIES}
        pthread dl m)
    target_compile_definitions(mew4g PRIVATE _GNU_SOURCE ${MEW4G_CONFIG_DEFS})
endif()

target_compile_definitions(mew4g PRIVATE MEW4G_HAS_EMBEDDED_FONT)
target_include_directories(mew4g PRIVATE "${MEW4G_FONT_GEN_DIR}")
add_dependencies(mew4g mew4g_embedded_font)

if(MEW4G_DXVK_PSO_FILE)
    if(MEW4G_DISABLE_DXVK)
        message(FATAL_ERROR "MEW4G_DXVK_PSO_FILE requires DXVK")
    endif()
    get_filename_component(_mew4g_pso_file "${MEW4G_DXVK_PSO_FILE}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    if(NOT EXISTS "${_mew4g_pso_file}" OR IS_DIRECTORY "${_mew4g_pso_file}")
        message(FATAL_ERROR "PSO capture file not found: ${_mew4g_pso_file}")
    endif()
    # Embed with .incbin so the capture does not become a huge C initializer.
    set(_mew4g_pso_asm "${CMAKE_BINARY_DIR}/generated/embedded_pso.S")
    add_custom_command(OUTPUT "${_mew4g_pso_asm}"
        COMMAND "${MEW4G_PYTHON3}" "${CMAKE_SOURCE_DIR}/tools/embed_binary.py"
            "${_mew4g_pso_file}" "${_mew4g_pso_asm}" mew4g_embedded_pso asm
        DEPENDS "${_mew4g_pso_file}" "${CMAKE_SOURCE_DIR}/tools/embed_binary.py"
        COMMENT "Embedding DXVK PSO capture")
    set_source_files_properties("${_mew4g_pso_asm}" PROPERTIES LANGUAGE ASM)
    target_sources(mew4g PRIVATE "${_mew4g_pso_asm}")
    add_custom_target(mew4g_embedded_pso DEPENDS "${_mew4g_pso_asm}")
    add_dependencies(mew4g mew4g_embedded_pso)
    target_compile_definitions(mew4g PRIVATE MEW4G_HAS_EMBEDDED_PSO)
endif()

enable_testing()

add_executable(pe_relocations_test tests/unit/pe_relocations_test.cpp src/pe/image.cpp)
target_include_directories(pe_relocations_test PRIVATE src)
add_test(NAME pe_relocations COMMAND pe_relocations_test)

add_executable(fp_state_test tests/unit/fp_state_test.cpp)
target_include_directories(fp_state_test PRIVATE src)
target_link_libraries(fp_state_test PRIVATE m)
add_test(NAME fp_state COMMAND fp_state_test)

add_executable(i18n_test tests/unit/i18n_test.cpp src/core/strings.cpp src/core/unicode.cpp)
target_include_directories(i18n_test PRIVATE src)
target_link_libraries(i18n_test PRIVATE mew4g_utf8proc)
add_test(NAME i18n COMMAND i18n_test)

if(MEW4G_ENABLE_STEAM)
    add_executable(steam_bridge_abi_test tests/unit/steam_bridge_abi_test.cpp
        src/generated/steam_bridge_generated.S)
    add_test(NAME steam_bridge_abi COMMAND steam_bridge_abi_test)
endif()

# Fixtures are built by tests/fixtures/build.sh with mingw-w64.
if(EXISTS "${CMAKE_SOURCE_DIR}/tests/fixtures/hello.exe")
    add_test(NAME hello
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/hello.exe)
    set_tests_properties(hello PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "hello from PE")

    add_test(NAME plugin
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/host.exe)
    set_tests_properties(plugin PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "plugin ok")

    if(MEW4G_ENABLE_WMV AND EXISTS "${CMAKE_SOURCE_DIR}/tests/fixtures/wmv.exe")
        find_program(MEW4G_TEST_FFMPEG ffmpeg)
        if(MEW4G_TEST_FFMPEG)
            add_test(NAME wmv_negotiation
                COMMAND ${CMAKE_COMMAND} -E env SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
                    sh ${CMAKE_SOURCE_DIR}/tests/fixtures/wmv.sh $<TARGET_FILE:mew4g>
                    ${CMAKE_SOURCE_DIR}/tests/fixtures/wmv.exe ${MEW4G_TEST_FFMPEG}
                    ${CMAKE_BINARY_DIR}/wmv-negotiation)
            set_tests_properties(wmv_negotiation PROPERTIES
                PASS_REGULAR_EXPRESSION "wmv negotiation ok" TIMEOUT 30)
            if(EXISTS "${CMAKE_SOURCE_DIR}/tests/fixtures/fpu_audio.exe")
                add_test(NAME fpu_audio
                    COMMAND ${CMAKE_COMMAND} -E env SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
                        sh ${CMAKE_SOURCE_DIR}/tests/fixtures/fpu_audio.sh $<TARGET_FILE:mew4g>
                        ${CMAKE_SOURCE_DIR}/tests/fixtures/fpu_audio.exe ${MEW4G_TEST_FFMPEG}
                        ${CMAKE_BINARY_DIR}/fpu-audio)
                set_tests_properties(fpu_audio PROPERTIES
                    PASS_REGULAR_EXPRESSION "fpu audio ok" TIMEOUT 30)
            endif()
        endif()
    endif()

    add_test(NAME vfs
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/file.exe)
    set_tests_properties(vfs PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "vfs ok")

    add_test(NAME file_locks
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/lockfile.exe)
    set_tests_properties(file_locks PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "lockfile ok")

    add_test(NAME threads
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/threads.exe)
    set_tests_properties(threads PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "threads ok")

    add_test(NAME fibers_toolhelp
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/fibers.exe)
    set_tests_properties(fibers_toolhelp PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "fibers toolhelp ok")

    add_test(NAME file_change
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/filechange.exe)
    set_tests_properties(file_change PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "filechange ok")

    add_test(NAME pipes_mailslot
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/pipes.exe)
    set_tests_properties(pipes_mailslot PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "pipes mailslot ok")

    add_test(NAME threadwin
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/threadwin.exe)
    set_tests_properties(threadwin PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "threadwin ok")

    add_test(NAME sockets
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/sockets.exe)
    set_tests_properties(sockets PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "sockets ok")

    add_test(NAME registry
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/registry.exe)
    set_tests_properties(registry PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "registry ok")

    add_test(NAME shell
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/shell.exe)
    set_tests_properties(shell PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "shell ok")

    add_test(NAME comctl
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/comctl.exe)
    set_tests_properties(comctl PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "comctl ok")

    add_test(NAME crypto
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/crypto.exe)
    set_tests_properties(crypto PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "crypto ok")

    add_test(NAME dinput
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/dinput.exe)
    set_tests_properties(dinput PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "dinput ok")

    add_test(NAME abi_stubs
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/stubs.exe)
    set_tests_properties(abi_stubs PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "stub ok")

    add_test(NAME findtime
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/findtime.exe)
    set_tests_properties(findtime PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "findtime ok")

    # RIFF/mmio stream API: write a WAV, then parse it with mmioOpenA,
    # mmioDescend, mmioRead, mmioSeek, mmioAscend and mmioClose.
    add_test(NAME mmio
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/mmio.exe)
    set_tests_properties(mmio PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "mmio ok")

    add_test(NAME msvcrt_compat
        COMMAND ${CMAKE_COMMAND} -E env SDL_VIDEODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/loadmsvcrt.exe)
    set_tests_properties(msvcrt_compat PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "msvcrt ok")

    # WinHTTP (both synchronous and async status-callback driven, against a
    # deterministic libcurl stub), getnameinfo, event logging, OpenThread and
    # mmioCreateChunk.
    add_test(NAME wininet
        COMMAND ${CMAKE_COMMAND} -E env SDL_VIDEODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/services.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/wininet.exe)
    set_tests_properties(wininet PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "wininet ok")

    add_test(NAME services
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/services.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/services.exe)
    set_tests_properties(services PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "services ok")

    add_test(NAME controls
        COMMAND ${CMAKE_COMMAND} -E env SDL_VIDEODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/controls.exe)
    set_tests_properties(controls PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "controls ok")

    add_test(NAME security
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/security.exe)
    set_tests_properties(security PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "security ok")

    add_test(NAME dib
        COMMAND ${CMAKE_COMMAND} -E env SDL_VIDEODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/dib.exe)
    set_tests_properties(dib PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "dib ok")

    add_test(NAME stack_alignment
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/align.exe)
    set_tests_properties(stack_alignment PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "align ok")

    add_test(NAME absolute_dll
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/absload.exe)
    set_tests_properties(absolute_dll PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "absload ok")

    add_test(NAME loadlibrary_ex
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/libex.exe)
    set_tests_properties(loadlibrary_ex PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "libex ok")

    # DLL_PROCESS_DETACH must still run when the process exits with a DLL
    # loaded; the wrapper inspects the marker the DLL wrote after the runtime
    # exited.
    if(EXISTS "${CMAKE_SOURCE_DIR}/tests/fixtures/dlldetach.exe")
        add_test(NAME dll_threads
            COMMAND ${CMAKE_COMMAND} -E env SDL_VIDEODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/dlldetach.exe)
        set_tests_properties(dll_threads PROPERTIES
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            PASS_REGULAR_EXPRESSION "dlldetach ok")
    endif()

    if(EXISTS "${CMAKE_SOURCE_DIR}/tests/fixtures/dllexit.exe")
        add_test(NAME dll_notify
            COMMAND ${CMAKE_COMMAND} -E env SDL_VIDEODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/dllnotify.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/dllexit.exe)
        set_tests_properties(dll_notify PROPERTIES
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            PASS_REGULAR_EXPRESSION "dllnotify ok")
    endif()

    add_test(NAME resources
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/resources.exe)
    set_tests_properties(resources PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "resources ok")

    add_test(NAME exception_filter
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/exception.exe)
    set_tests_properties(exception_filter PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "exception filter ok")

    add_test(NAME timer
        COMMAND ${CMAKE_COMMAND} -E env SDL_VIDEODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/timer.exe)
    set_tests_properties(timer PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "timer ok")

    add_test(NAME ole
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/ole.exe)
    set_tests_properties(ole PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "ole ok")

    add_test(NAME seh
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/seh.exe)
    set_tests_properties(seh PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "seh ok")

    add_test(NAME file_info
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/fileinfo.exe)
    set_tests_properties(file_info PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "fileinfo ok")

    add_test(NAME hard_fault
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/hardfault.exe)
    set_tests_properties(hard_fault PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "hardfault filter ok")

    add_test(NAME seh_resume
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/sehresume.exe)
    set_tests_properties(seh_resume PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "sehresume handler ok")

    add_test(NAME hard_fault_resume
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/hardresume.exe)
    set_tests_properties(hard_fault_resume PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "hardresume handler ok")

    add_test(NAME sysinfo
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/sysinfo.exe)
    set_tests_properties(sysinfo PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "sysinfo ok")

    # Private heap release must not slow down as the live block count grows;
    # the fixture holds 50k blocks and bounds the release of all of them.
    add_test(NAME heap_release_scaling
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/heapscale.exe)
    set_tests_properties(heap_release_scaling PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        TIMEOUT 120
        PASS_REGULAR_EXPRESSION "heapscale ok")

    add_test(NAME collation
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/collate.exe)
    set_tests_properties(collation PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "collate ok")

    add_test(NAME sysinfo_cpus
        COMMAND sh ${CMAKE_SOURCE_DIR}/tests/fixtures/sysinfo_cpus.sh
                $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/sysinfo.exe)
    set_tests_properties(sysinfo_cpus PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "sysinfo cpus ok")

    add_test(NAME file_locks_cross_process
        COMMAND sh ${CMAKE_SOURCE_DIR}/tests/fixtures/lockcross.sh
                $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/lockcross.exe)
    set_tests_properties(file_locks_cross_process PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "lockcross ok"
        TIMEOUT 60)

    add_test(NAME process_info
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/proc.exe)
    set_tests_properties(process_info PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "proc ok")

    add_test(NAME shapes
        COMMAND ${CMAKE_COMMAND} -E env SDL_VIDEODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/shapes.exe)
    set_tests_properties(shapes PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "shapes ok")

    add_test(NAME dinput_com
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/dinputcom.exe)
    set_tests_properties(dinput_com PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "dinputcom ok")

    add_test(NAME rtl_unwind
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/rtlunwind.exe)
    set_tests_properties(rtl_unwind PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "rtlunwind ok")

    add_test(NAME psapi
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/psapi.exe)
    set_tests_properties(psapi PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "psapi ok")

    add_test(NAME imagelist
        COMMAND ${CMAKE_COMMAND} -E env SDL_VIDEODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/imagelist.exe)
    set_tests_properties(imagelist PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "imagelist ok")

    add_test(NAME oleaut
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/oleauto.exe)
    set_tests_properties(oleaut PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "oleauto ok")

    add_test(NAME file_mapping
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/mapping.exe)
    set_tests_properties(file_mapping PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "mapping ok")

    add_test(NAME sockets_advanced
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/sockets2.exe)
    set_tests_properties(sockets_advanced PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "sockets2 ok")

    add_test(NAME shlwapi
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/shlwapi.exe)
    set_tests_properties(shlwapi PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "shlwapi ok")

    add_test(NAME security_advanced
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/security2.exe)
    set_tests_properties(security_advanced PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "security2 ok")

    add_test(NAME ole_advanced
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/ole2.exe)
    set_tests_properties(ole_advanced PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "ole2 ok")

    add_test(NAME rtl_unwind_resume
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/rtlunwindresume.exe)
    set_tests_properties(rtl_unwind_resume PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

    add_test(NAME wsa_events
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/wsaevent.exe)
    set_tests_properties(wsa_events PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "wsaevent ok")

    if(EXISTS "${CMAKE_SOURCE_DIR}/tests/fixtures/msvceh.exe")
        add_test(NAME msvc_cpp_eh
            COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/msvceh.exe)
        set_tests_properties(msvc_cpp_eh PROPERTIES
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

        if(MEW4G_CFG_BUILTIN_MSVCRT)
            add_test(NAME msvc_cpp_eh_builtin
                COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/msvceh.exe)
            set_tests_properties(msvc_cpp_eh_builtin PROPERTIES
                WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
        endif()
    endif()

    if(MEW4G_CFG_VIRTUAL_GAMEPAD AND MEW4G_CFG_DINPUT_GAMEPAD)
        add_test(NAME dinput_devices
            COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/dinput2.exe)
        set_tests_properties(dinput_devices PROPERTIES
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            PASS_REGULAR_EXPRESSION "dinput2 ok")
    endif()

    # Without a controller nothing may be reported as attached: no joystick in
    # EnumDevices, no phantom DirectInput device, and XInput slots return
    # ERROR_DEVICE_NOT_CONNECTED.
    add_test(NAME dinput_no_gamepad
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/dinput4.exe)
    set_tests_properties(dinput_no_gamepad PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "dinput4 ok")

    add_test(NAME sdl_thread_constraint
        COMMAND ${CMAKE_SOURCE_DIR}/tests/unit/check_main_thread_constraint.sh)
    set_tests_properties(sdl_thread_constraint PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "main-thread constraint ok")

    if(MEW4G_CFG_VIRTUAL_GAMEPAD AND MEW4G_CFG_DINPUT_GAMEPAD)
        add_test(NAME dinput_gamepad
            COMMAND ${CMAKE_COMMAND} -E env SDL_VIDEODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/dinput3.exe)
        set_tests_properties(dinput_gamepad PROPERTIES
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            PASS_REGULAR_EXPRESSION "dinput3 ok")
    endif()

    add_test(NAME wgl
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/wgl.exe)
    set_tests_properties(wgl PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "wgl ok")

    # Two contexts in one WGL share group, the second made current on a
    # worker thread; the texture created by the first must be visible.
    add_test(NAME wgl_share
        COMMAND ${CMAKE_COMMAND} -E env SDL_VIDEODRIVER=x11 MEW4G_FORCE_GL=1 sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/wglshare.exe)
    set_tests_properties(wgl_share PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "wglshare ok|wglshare skipped")

    add_test(NAME profile_ini
        COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/profile.exe)
    set_tests_properties(profile_ini PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "profile ok")

    if(NOT MEW4G_DISABLE_DXVK AND MEW4G_ENABLE_DXVK_DXGI AND MEW4G_ENABLE_DXVK_D3D11 AND MEW4G_ENABLE_DXVK_D3D9 AND MEW4G_ENABLE_DXVK_D3D8 AND MEW4G_ENABLE_DXVK_DDRAW AND EXISTS "${CMAKE_SOURCE_DIR}/third_party/dxvk-native-sarek/build32/src/d3d11/libdxvk_d3d11_static.a")
        add_test(NAME dxvk_builtin
            COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/dxvk.exe)
        set_tests_properties(dxvk_builtin PROPERTIES
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            PASS_REGULAR_EXPRESSION "dxvk ok")
    endif()

    if(NOT MEW4G_DISABLE_DXVK AND MEW4G_ENABLE_LEGACY_DX AND MEW4G_ENABLE_DXVK_DDRAW AND MEW4G_ENABLE_DXVK_D3D9 AND EXISTS "${CMAKE_SOURCE_DIR}/tests/fixtures/ddraw.exe")
        add_test(NAME ddraw_legacy
            COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/ddraw.exe)
        set_tests_properties(ddraw_legacy PROPERTIES
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            PASS_REGULAR_EXPRESSION "ddraw ok")
    endif()

    if(MEW4G_ENABLE_STEAM AND EXISTS "${CMAKE_SOURCE_DIR}/tests/fixtures/steam.exe")
        add_test(NAME steam
            COMMAND ${CMAKE_COMMAND} -E env sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/steam.exe)
        set_tests_properties(steam PROPERTIES
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            PASS_REGULAR_EXPRESSION "steam ok")
    endif()

    if(MEW4G_ENABLE_FAUDIO AND EXISTS "${CMAKE_SOURCE_DIR}/tests/fixtures/xaudio.exe")
        add_test(NAME xaudio
            COMMAND ${CMAKE_COMMAND} -E env SDL_AUDIODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/xaudio.exe)
        set_tests_properties(xaudio PROPERTIES
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            PASS_REGULAR_EXPRESSION "xaudio ok")
    endif()

    if(EXISTS "${CMAKE_SOURCE_DIR}/tests/fixtures/waitabletimer.exe")
        add_test(NAME waitable_timer
            COMMAND ${CMAKE_COMMAND} -E env SDL_VIDEODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/waitabletimer.exe)
        set_tests_properties(waitable_timer PROPERTIES
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            PASS_REGULAR_EXPRESSION "wtimer ok")
    endif()

    if(EXISTS "${CMAKE_SOURCE_DIR}/tests/fixtures/waveout.exe")
        add_test(NAME waveout
            COMMAND ${CMAKE_COMMAND} -E env SDL_AUDIODRIVER=dummy SDL_VIDEODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/waveout.exe)
        set_tests_properties(waveout PROPERTIES
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            PASS_REGULAR_EXPRESSION "waveout ok")
    endif()

    if(EXISTS "${CMAKE_SOURCE_DIR}/tests/fixtures/wasapi.exe")
        add_test(NAME wasapi
            COMMAND ${CMAKE_COMMAND} -E env SDL_AUDIODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/wasapi.exe)
        set_tests_properties(wasapi PROPERTIES
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            PASS_REGULAR_EXPRESSION "wasapi ok")
    endif()

    add_test(NAME window
        COMMAND ${CMAKE_COMMAND} -E env SDL_VIDEODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/window.exe)
    set_tests_properties(window PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "window ok")

    # Headless run: the bundled OpenAL uses its null backend so no real audio
    # hardware is needed, but the EAX extension is still advertised.
    if(MEW4G_ENABLE_OPENAL AND MEW4G_ENABLE_DSOAL)
        add_test(NAME dsound
            COMMAND ${CMAKE_COMMAND} -E env ALSOFT_DRIVERS=null SDL_VIDEODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/dsound.exe)
        set_tests_properties(dsound PROPERTIES
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            PASS_REGULAR_EXPRESSION "dsound ok")
    endif()

    add_test(NAME gdi_text
        COMMAND ${CMAKE_COMMAND} -E env SDL_VIDEODRIVER=dummy sh ${CMAKE_SOURCE_DIR}/tests/fixtures/run.sh $<TARGET_FILE:mew4g> ${CMAKE_SOURCE_DIR}/tests/fixtures/text.exe)
    set_tests_properties(gdi_text PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PASS_REGULAR_EXPRESSION "text ok")
endif()

# The runtime must not use musl's pthread implementation at all: threads,
# mutexes, condition variables, once and TLS come from SDL (see
# src/core/sync.h). Fail the build if any musl pthread symbol slips in.
add_custom_command(TARGET mew4g POST_BUILD
    COMMAND sh "${CMAKE_SOURCE_DIR}/tools/check_no_musl_pthread.sh" "$<TARGET_FILE:mew4g>"
    VERBATIM)

if(MEW4G_STATIC_MUSL)
    add_executable(mew4g-static-probe
        src/loader/static_dlopen.cpp
        src/bridge/sdl_dlopen.cpp
        src/core/log.cpp
        src/core/sync.cpp
            tools/static_probe.cpp
        "${MEW4G_SDL_ASM}"
        "${MEW4G_SDL_C}")
    add_dependencies(mew4g-static-probe mew4g_musl_generated)
    target_include_directories(mew4g-static-probe PRIVATE
        "${CMAKE_SOURCE_DIR}/src"
        "${CMAKE_BINARY_DIR}"
        "${MEW4G_GEN_DIR}"
        "${LIBCXX_INCLUDE}"
        "${CMAKE_SOURCE_DIR}/third_party/libcxx/include"
        ${SDL3_INCLUDE_DIRS})
    target_compile_definitions(mew4g-static-probe PRIVATE
        _GNU_SOURCE MEW4G_STATIC_MUSL MEW4G_STUB_EMBEDDED MEW4G_PROBE_NO_TEB)
    # The probe exercises the C++ unwinder.
    target_compile_options(mew4g-static-probe PRIVATE -fexceptions)
    # libunwind finds FDEs through PT_GNU_EH_FRAME; the linker only emits the
    # sorted .eh_frame_hdr index when asked to for static executables.
    # Same -u pre-seeding as mew4g: keep the unwinder on LLVM libunwind and
    # off the driver's libgcc_eh (see above).
    target_link_options(mew4g-static-probe PRIVATE -Wl,--eh-frame-hdr
        -Wl,-u,_Unwind_GetDataRelBase -Wl,-u,_Unwind_GetIPInfo
        -Wl,-u,_Unwind_GetLanguageSpecificData -Wl,-u,_Unwind_GetRegionStart
        -Wl,-u,_Unwind_GetTextRelBase -Wl,-u,_Unwind_SetGR -Wl,-u,_Unwind_SetIP)
    target_link_libraries(mew4g-static-probe PRIVATE
        -Wl,--start-group "${MUSL_SYSROOT}/lib/libunwind.a" c++ c++abi -Wl,--end-group
        m pthread)
    target_link_directories(mew4g-static-probe PRIVATE "${MUSL_SYSROOT}/lib")
    set_target_properties(mew4g-static-probe PROPERTIES SKIP_BUILD_RPATH TRUE)

    enable_testing()
    add_test(NAME static_probe COMMAND $<TARGET_FILE:mew4g-static-probe>)
    set_tests_properties(static_probe PROPERTIES
        PASS_REGULAR_EXPRESSION "probe: done")
endif()
