# mew4g

**M**ostly **E**nough **W**indows for **G**ames: Clippy's Revenge.

A small, clean-room Win32 runtime for Linux. It loads 32-bit PE executables and
DLLs into a low guest address space, implements the Win32 APIs games actually
call, and runs guest code on its own thread while SDL stays on the main thread.

- PE32 loader with imports, exports, delay imports, TLS, relocations and SEH.
- Built-in kernel32, user32, gdi32, advapi32, ws2_32, dinput8, dsound, wasapi,
  xaudio2 and more.
- Graphics through a statically linked DXVK-Sarek (D3D8/9/10/11, DXGI,
  DirectDraw), with its built-in dxgl OpenGL backend and an optional WineD3D
  fallback.
- Audio through dsoal/OpenAL Soft, FAudio and SDL3, with optional redbook
  (CD-audio) playback.
- A disk VFS that maps a Windows `C:` drive and a `C:\gamedir` mount onto host
  directories.

Detailed design notes live in [`docs/architecture.md`](docs/architecture.md).

## Build

The toolchain must produce 32-bit binaries. On my machine the GCC 16
multilib C++ headers are missing, so use `gcc-14`/`g++-14`:

```sh
cmake --preset default
cmake --build --preset default
```

Equivalent explicit form:

```sh
cmake -S . -B build -G Ninja \
      -DCMAKE_BUILD_TYPE=Debug \
      -DCMAKE_C_COMPILER=gcc-14 \
      -DCMAKE_CXX_COMPILER=g++-14
cmake --build build
```

Requirements:

- A 32-bit-capable GCC (`gcc-14`/`g++-14`), CMake ≥ 3.20 and Ninja.
- 32-bit SDL3 development headers and libraries.
- `python3` for the generated GL/registry/wrapper sources.

Everything else is vendored and built from `third_party/` as static libraries:
OpenAL Soft, dsoal, FAudio, FFmpeg, SDL3_mixer, FreeType, LibTomCrypt and
DXVK-Sarek.
DXVK's static archives are prebuilt. Rebuild them (and regenerate any missing
API layers) with:

```sh
./tools/build_dxvk.sh
```

With `MEW4G_ENABLE_DXGL` enabled (the default), the script also builds the
OpenGL backend archives and stores their symbol-prefixed copies in
`build32*/dxgl-static/`.

### Build options

All runtime behaviour is configured in [`src/config.h`](src/config.h): log
level, prefix location, the `C:\gamedir` host directory, fullscreen scaling,
DLL overrides and feature toggles. There are no command-line options. The
`default` and `musl` configure presets in
[`CMakePresets.json`](CMakePresets.json) cover the two supported toolchains.

#### CMake options

Audio:

| Option | Default | Description |
| --- | --- | --- |
| `MEW4G_ENABLE_OPENAL` | `ON` | OpenAL Soft backend (`openal32`) |
| `MEW4G_ENABLE_DSOAL` | `ON` | DirectSound/EAX through dsoal; requires `MEW4G_ENABLE_OPENAL` |
| `MEW4G_ENABLE_FAUDIO` | `ON` | XAudio2/3DAudio/FX through FAudio |
| `MEW4G_ENABLE_XWMA` | `OFF` | FFmpeg-backed xWMA decoding in FAudio |
| `MEW4G_ENABLE_REDBOOK` | `OFF` | CD-audio (redbook) playback through SDL3_mixer |

Video and FFmpeg:

| Option | Default | Description |
| --- | --- | --- |
| `MEW4G_ENABLE_WMV` | `OFF` | FFmpeg-backed `wmvcore.dll` movie player |
| `MEW4G_ENABLE_AVIFILE` | `OFF` | FFmpeg-backed `avifil32` AVI writer |
| `MEW4G_FFMPEG_EXTRA_DECODERS` | empty | Comma-separated extra FFmpeg decoders (e.g. `msmpeg4v3`) |

FFmpeg is always built from the vendored `third_party/FFmpeg-n9.1` tree; system
FFmpeg packages are never used. Enabling any of these options compiles it into
the runtime.

Graphics:

| Option | Default | Description |
| --- | --- | --- |
| `MEW4G_DISABLE_DXVK` | `OFF` | Skip building/linking DXVK and select WineD3D/OpenGL |
| `MEW4G_ENABLE_DXVK_DXGI` | `ON` | DXVK DXGI layer |
| `MEW4G_ENABLE_DXVK_D3D11` | `ON` | DXVK D3D11 (and D3D10) layer |
| `MEW4G_ENABLE_DXVK_D3D9` | `ON` | DXVK D3D9 layer |
| `MEW4G_ENABLE_DXVK_D3D8` | `ON` | DXVK D3D8 layer; requires `MEW4G_ENABLE_DXVK_D3D9` |
| `MEW4G_ENABLE_DXVK_DDRAW` | `ON` | DXVK DirectDraw layer; requires `MEW4G_ENABLE_DXVK_D3D9` |
| `MEW4G_ENABLE_DXGL` | `ON` | Built-in DXVK-Sarek OpenGL backend (dxgl); requires `MEW4G_ENABLE_DXVK_D3D9` or `MEW4G_ENABLE_DXVK_D3D11` |
| `MEW4G_ENABLE_LEGACY_DX` | `OFF` | Native DirectDraw (`ddraw_.dll`) core for legacy DirectDraw / D3D3-7; disabling leaves `ddraw.dll` without a proxied backend (stub behavior) |

The DXVK shader compilation method and options are set in `src/config.h`
(`MEW4G_DXVK_SHADER_COMPILATION`, `MEW4G_DXVK_CONFIG`) and passed to DXVK at
startup; DXVK does not read its options from the host environment or a
`dxvk.conf` file.

### Capturing Vulkan pipelines

Set `MEW4G_DXVK_PSO_CAPTURE` to `1` in `src/config.h` and rebuild. Play the
scenes and use the graphics settings you want to capture; successfully compiled
pipelines are appended to `mew4g-pso.bin` in the startup working directory.
Capture has runtime overhead. Delete or move an old capture before recording a
fresh one; successive runs otherwise append to it. Exit cleanly and keep the file
until the build finishes.

Set the capture flag back to `0`, then configure with
`-DMEW4G_DXVK_PSO_FILE=/absolute/path/to/mew4g-pso.bin` and rebuild. Clear the
CMake option to omit the baked capture. On each Vulkan device creation, matching
captured pipelines are compiled before the device is returned to the game.
This is independent of the selected shader compilation method; uncaptured
pipelines still use that method. Capture does not apply to the OpenGL fallback.

Captures store GPU- and driver-independent SPIR-V shaders and pipeline state,
which are compiled for the user's GPU and driver at startup. Pipelines that use
formats or shader capabilities unsupported on another GPU are skipped and fall
back to normal compilation. Captures are tied to a compatible DXVK build. Warmup
can add substantial startup time and memory use. Capture more gameplay and
settings to improve coverage, but missing or unsupported pipelines can still
cause artifacts or stutters. Capture files contain translated game shaders;
check your rights before distributing them.

Other:

| Option | Default | Description |
| --- | --- | --- |
| `MEW4G_ENABLE_STEAM` | `OFF` | Built-in `steam_api.dll` bridge to `libsteam_api.so` |
| `MEW4G_ENABLE_GALAXY` | `ON` | `galaxy.dll` (GOG Galaxy SDK) and `ghost_api.dll` implementations |
| `MEW4G_ENABLE_LTO` | `OFF` | Link-time optimization for the runtime and dependencies |

`MEW4G_DISABLE_DXVK` only overrides the layer options for the configured
build tree: the cached per-layer choices stay as they were, so re-enabling DXVK
restores the previous selection. Disabling DXVK also disables the built-in
dxgl backend and selects WineD3D/OpenGL even if Vulkan is available; provide
the WineD3D `d3d9.dll` and `wined3d.dll` next to the guest executable, or
configure DLL overrides.

With `MEW4G_ENABLE_DXGL=ON`, the OpenGL path runs DXVK-Sarek's dxgl backend
inside the runtime and does not need WineD3D DLLs. Configure with
`-DMEW4G_ENABLE_DXGL=OFF` to restore the WineD3D pair fallback.

#### Static musl build

`cmake --preset musl` builds a fully static binary against musl, libc++,
libc++abi and libunwind, calling host SDL3 through generated wrappers
(`tools/gen_sdl_wrappers.py`). Its cache variables:

| Variable | Default | Description |
| --- | --- | --- |
| `MEW4G_STATIC_MUSL` | `OFF` | Static-musl mode; forced `ON` by `cmake/i386-musl.cmake` |
| `MUSL_SYSROOT` | `toolchain/i386-musl` | i386 musl sysroot built by `tools/build_musl_i386.sh` |
| `LIBCXX_INCLUDE` | `build/libcxx-musl/include` | Generated libc++ include directory |

### Runtime environment variables

These apply to a single run and override the build-time settings where they
overlap. A non-empty value other than `0` counts as true for the switches.

| Variable | Description |
| --- | --- |
| `MEW4G_LOG_LEVEL` | Log level for this run: `trace`, `debug`, `info`, `warn`, `error` or `none` |
| `MEW4G_PE_PATH` | Absolute directory queried first for every `.dll`/`.exe` load (imports, explicit paths, built-ins, and the main/fallback executable); if the file is absent there, normal resolution is used. Its contents are presented as if they lived in the startup directory |
| `MEW4G_FORCE_VK`, `MEW4G_FORCE_VULKAN` | Force the DXVK (Vulkan) backend |
| `MEW4G_FORCE_GL`, `MEW4G_FORCE_OPENGL` | Force the OpenGL backend (built-in dxgl when enabled, otherwise WineD3D) |
| `MEW4G_PRIMARY_DISPLAY` | Zero-based SDL display index for the guest's primary display; invalid indices fall back to SDL's primary |
| `MEW4G_UNCAP_FPS` | Bypass `MEW4G_FRAME_LIMIT`; the game's own limiter and vsync still apply |

## Run

```sh
./build/mew4g [args...]
```

The guest executable is selected at build time with `MEW4G_EXE` in
`src/config.h`; any command-line arguments are forwarded to the guest.

The prefix is `SDL_GetPrefPath(MEW4G_PREF_PATH_ORG, MEW4G_PREF_PATH_APP)` by
default, falling back to `<startup dir>/userfiles`; set `MEW4G_PREFIX_MODE` in
`src/config.h` to always use `userfiles`. `C:\gamedir` is the game root and
maps to the startup directory unless `MEW4G_GAMEDIR_HOST` says otherwise;
`MEW4G_EXE` is the executable's path below it (`Binaries/Game.exe`), and the
guest starts in that directory, like a Windows launch.

The D3D backend is detected at startup: DXVK (Vulkan) when an accelerated
Vulkan device is present, otherwise OpenGL — the built-in dxgl backend when
`MEW4G_ENABLE_DXGL` is on, or WineD3D when dxgl is disabled. The runtime
environment variables above override the build-time settings, and DXVK logs
and shader caches are stored in the resolved prefix directory.

## Test

Fixtures are built with `i686-w64-mingw32-gcc`:

```sh
./tests/fixtures/build.sh
# optional: the MSVC-ABI C++ EH fixture
./tests/fixtures/build_msvc_eh.sh
ctest --test-dir build --output-on-failure
```

## Thanks

mew4g stands on the shoulders of these projects:

- [SDL3](https://www.libsdl.org/) — windowing, input and audio.
- [DXVK-Sarek](https://github.com/pythonlover02/DXVK-Sarek) (based on [DXVK](https://github.com/doitsujin/dxvk)) — D3D8/9/11, DXGI, DirectDraw and the dxgl OpenGL backend.
- [OpenAL Soft](https://openal-soft.org/) and [DSOAL](https://github.com/kcat/dsoal) — audio playback and DirectSound/EAX.
- [FAudio](https://github.com/FNA-XNA/FAudio) — XAudio2, 3DAudio and audio effects.
- [FFmpeg](https://ffmpeg.org/) — optional xWMA and Windows Media Video decoding.
- [mini-yaml](https://github.com/jimmiebergmann/mini-yaml) — YAML parsing for the registry.
- [SDL3_mixer](https://github.com/libsdl-org/SDL_mixer) — FLAC playback for redbook audio.
- [FreeType](https://freetype.org/) — font rendering.
- [DejaVu Fonts](https://dejavu-fonts.github.io/) — `DejaVuSans.ttf` embedded as the fallback GDI font (`third_party/dejavu/DejaVuSans.ttf`).
- [LibTomCrypt](https://www.libtom.net/LibTomCrypt/) — hashes, HMAC, RC4 and base64.
- [musl](https://musl.libc.org/) — the static libc used by the musl build.
- [LLVM](https://llvm.org/) — the libc++, libc++abi and libunwind runtimes used by the musl build.
- [Steamworks SDK](https://partner.steamgames.com/) — headers for the optional `steam_api.dll` bridge.
