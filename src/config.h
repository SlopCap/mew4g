#pragma once

// ---------------------------------------------------------------------------
// mew4g build-time configuration.
//
// Everything in this file is read at compile time. The runtime no longer takes
// command-line options. Runtime environment overrides are MEW4G_FORCE_VK,
// MEW4G_FORCE_VULKAN, MEW4G_FORCE_GL, MEW4G_FORCE_OPENGL, MEW4G_PE_PATH,
// MEW4G_PRIMARY_DISPLAY and MEW4G_UNCAP_FPS.
// Edit this file and rebuild.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Guest executable
// ---------------------------------------------------------------------------

// The PE to run, as a path below MEW4G_GAMEDIR_HOST (the game root): use
// "Binaries/Game.exe" for an executable in a subdirectory, never a bare name
// with the subdirectory set as MEW4G_GAMEDIR_HOST. This is baked in at build
// time: mew4g no longer takes the executable as a command-line argument. Any
// arguments passed on the command line are forwarded to the guest as-is.
// Arguments following .exe are prepended to those arguments. A name that is
// not below the game root is resolved from the startup directory and then
// MEW4G_PE_PATH, and an absolute path is used as-is. The executable's
// directory below C:\gamedir becomes the guest's initial current directory,
// matching a Windows launch; the mount root stays the whole game tree.
#define MEW4G_EXE "game.exe"

// Reserve less guest address space so DXVK and its driver have room for assets.
#define MEW4G_ARENA_SIZE 0x60000000u

// ---------------------------------------------------------------------------
// Prefix (the Windows drive_c/windows/registry.yaml tree)
// ---------------------------------------------------------------------------

// Fields handed to SDL_GetPrefPath(org, app). The returned directory is the
// prefix. Set either value to nullptr or "" to skip SDL_GetPrefPath entirely;
// the prefix then falls back to <startup cwd>/MEW4G_PREFIX_FALLBACK_DIR.
#define MEW4G_PREF_PATH_ORG "mew4g"
#define MEW4G_PREF_PATH_APP "mew4g"

// Where the prefix lives.
//   MEW4G_PREFIX_MODE_SDL        SDL_GetPrefPath(org, app), falling back to
//                                <startup cwd>/<MEW4G_PREFIX_FALLBACK_DIR>.
//   MEW4G_PREFIX_MODE_USERFILES  always <startup cwd>/<MEW4G_PREFIX_FALLBACK_DIR>,
//                                ignoring the org/app fields above.
#define MEW4G_PREFIX_MODE_SDL       0
#define MEW4G_PREFIX_MODE_USERFILES 1

#define MEW4G_PREFIX_MODE MEW4G_PREFIX_MODE_SDL

// userfiles directory (relative to the startup working directory). It is the
// active prefix in MEW4G_PREFIX_MODE_USERFILES and the fallback in
// MEW4G_PREFIX_MODE_SDL.
#define MEW4G_PREFIX_FALLBACK_DIR "userfiles"

// ---------------------------------------------------------------------------
// VFS
// ---------------------------------------------------------------------------

// Host directory mounted as C:\gamedir: the game root, so every game file,
// including the executable's subdirectories, must live below it. Relative to
// the startup working directory: use "." for the directory mew4g was started
// from, or ".." for its parent. An empty string disables the mount. MEW4G_EXE
// is the executable's path below this root, and that path's directory becomes
// the guest's initial current directory.
#define MEW4G_GAMEDIR_HOST "."

// ---------------------------------------------------------------------------
// Fullscreen scaling
// ---------------------------------------------------------------------------

// Fullscreen windows can either stretch the guest swap chain to cover the
// whole display (possibly changing its aspect ratio) or keep the guest aspect
// ratio and add black bars - pillarbox when the guest is narrower than the
// display, letterbox when it is wider.
#define MEW4G_FULLSCREEN_SCALING_STRETCH   0
#define MEW4G_FULLSCREEN_SCALING_LETTERBOX 1

// Active mode. This applies to the Vulkan (DXVK) and OpenGL swap chains, which
// present through the SDL window, and to software/GDI windows.
#define MEW4G_FULLSCREEN_SCALING MEW4G_FULLSCREEN_SCALING_LETTERBOX

// Advertise the modes SDL reports for the display plus a list of common desktop
// resolutions (4:3, 5:4, 16:9 and 16:10) that some displays omit. The two lists
// are merged without duplicate sizes. Only fallback entries that fit within the
// current display are exposed, so a game never sees a mode larger than the
// desktop. Set to 0 to advertise SDL's mode list only.
#define MEW4G_FEASIBLE_RESOLUTIONS 1

// Always report a 60 Hz refresh rate for every enumerated and current display
// mode (user32 EnumDisplaySettings* and DXVK/D3D/DXGI). Useful for older games
// that freak out when high or fractional refresh rates are advertised.
// Keeping it on doesn't mean it caps to 60 FPS, it's just a preventive measure
// which most of the times is harmless.
#define MEW4G_FORCE_60HZ_MODES 1

// Keep fullscreen windows in desktop fullscreen when the window loses focus
// (e.g. on Alt-Tab) instead of letting the game's exclusive-fullscreen focus-
// loss handler drop the window to bordered windowed mode. Explicit in-game
// switches to windowed mode while the window has focus still work normally.
#define MEW4G_KEEP_FULLSCREEN_ON_FOCUS_LOSS 1

// ---------------------------------------------------------------------------
// Runtime behaviour
// ---------------------------------------------------------------------------

// Log level used at startup: trace|debug|info|warn|error|none.
#define MEW4G_LOG_LEVEL "info"

// Discard guest stdout/stderr/console writes instead of printing them to the
// host terminal (matches Windows GUI apps with no attached console).
#define MEW4G_HIDE_GUEST_STDIO 0

// Frame rate cap in frames per second, applied to both the DXVK (Vulkan) and
// the WGL/OpenGL present paths. 0 or less leaves the frame rate uncapped.
// This is a hard cap on presents; the guest's own vsync setting still applies
// on top of it, so an in-game 30 FPS cap plus a 60 FPS limit yields 30 FPS.
// MEW4G_UNCAP_FPS=1 bypasses this limiter, not game pacing or vsync.
#define MEW4G_FRAME_LIMIT 0

// Collect a startup/exit profiler trace.
#define MEW4G_PROFILE 0

// Comma/semicolon separated DLL overrides. A name listed here is not registered
// as a builtin, so the loader resolves the real PE from the game search path.
// Syntax: "d3d9", "d3d9=native", "d3d9=builtin".
#define MEW4G_DLL_OVERRIDES ""

// Built-in ASI loader, equivalent to dropping an Ultimate-ASI-Loader proxy DLL
// next to the game. .asi plugins are loaded from each scan root (the game root
// and the executable's directory) and from its scripts, plugins and update
// subfolders, one level of subfolders deep, in alphabetical order. Each plugin
// loads with the current directory set to its folder and receives an
// InitializeASI call when it exports one. Set to 0 to disable.
#define MEW4G_ASI_LOADER 0

// Comma/semicolon separated DLL names that start the ASI scan when the guest
// loads one of them. This replaces the proxy DLL of a Windows ASI loader setup:
// games differ in which DLL they load first (d3d9, dinput8, version, winmm,
// dsound, ...), so name the one this game uses. In mew4g's builtins this is the
// moment the game first references that DLL, i.e. the equivalent of the proxy
// DLL's DllMain. "*" (or "exe") loads the plugins right after the executable
// instead, for games that never load a proxy DLL.
#define MEW4G_ASI_TRIGGER_DLLS "dinput8"

// Expose SDL gamepads as a virtual gamepad/joystick.
#define MEW4G_VIRTUAL_GAMEPAD 0

// Also enumerate SDL gamepads through DirectInput. XInput is the default path:
// UE3 switches away from it as soon as a DirectInput joystick is enumerated.
#define MEW4G_DINPUT_GAMEPAD 0

// Use the built-in msvcrt implementation even when the prefix has a real
// msvcrt.dll.
#define MEW4G_BUILTIN_MSVCRT 0

// Answer MessageBox calls with IDOK instead of showing a window.
#define MEW4G_NO_MESSAGE_BOX 0

// Disable the automatic OpenGL fallback. When 1, mew4g stays on Vulkan (DXVK)
// even when the probe finds no accelerated device, i.e. the only available
// provider is a CPU/software one (llvmpipe, lavapipe). That is usually better
// than dropping to OpenGL, which on the WineD3D path needs a
// d3d9.dll/wined3d.dll pair and may fail anyway when the host has no usable GL
// driver. The built-in dxgl path does not need those DLLs.
// MEW4G_FORCE_GL still selects the OpenGL backend explicitly, bypassing both
// the probe and this switch.
#define MEW4G_DISABLE_GL_FALLBACK 0

// Alternate executable for the OpenGL backend. Whenever mew4g runs through
// OpenGL - the built-in dxgl backend when built with MEW4G_ENABLE_DXGL, or
// WineD3D otherwise - either because the Vulkan probe found no accelerated
// device or because MEW4G_FORCE_GL was set, it boots this executable instead
// of MEW4G_EXE. Games that ship one executable per D3D version (a DX9 build
// next to the DX10/11 one) need the DX9 one here. A name without a path is
// looked up next to the original executable, then in the startup directory.
// Empty keeps the same executable.
#define MEW4G_GL_FALLBACK_EXE ""

#ifdef __cplusplus
// Split the configured literal at a .exe suffix during compilation, leaving
// the argument text intact for the Windows command-line parser.
template <unsigned N> struct Mew4gConfiguredExe {
    char path[N] = {};
    char args[N] = {};
    constexpr explicit Mew4gConfiguredExe(const char (&text)[N]) {
        unsigned begin = text[0] == '"' ? 1 : 0;
        unsigned end = N - 1;
        for (unsigned i = begin; i + 3 < N - 1; ++i) {
            if (text[i] == '.' && (text[i+1] == 'e' || text[i+1] == 'E') &&
                (text[i+2] == 'x' || text[i+2] == 'X') &&
                (text[i+3] == 'e' || text[i+3] == 'E') &&
                (text[i+4] == 0 || text[i+4] == ' ' || text[i+4] == '\t' ||
                 (begin && text[i+4] == '"'))) {
                end = i + 4;
                break;
            }
        }
        for (unsigned i = begin; i < end; ++i)
            path[i - begin] = text[i];
        unsigned a = end;
        if (begin && text[a] == '"') ++a;
        while (text[a] == ' ' || text[a] == '\t') ++a;
        for (unsigned i = 0; a + i < N; ++i)
            args[i] = text[a + i];
    }
};
inline constexpr Mew4gConfiguredExe mew4g_configured_exe{MEW4G_EXE};
inline constexpr Mew4gConfiguredExe mew4g_configured_gl_exe{MEW4G_GL_FALLBACK_EXE};
#endif

// Read back and log the centre pixel after OpenGL buffer swaps.
#define MEW4G_GL_READBACK 0

// ---------------------------------------------------------------------------
// WGL hidden drawables
// ---------------------------------------------------------------------------

// WGL and GLX allow several contexts, on different threads, to be current on
// the same window; EGL allows a window surface to be current on one thread
// only. By default every WGL context therefore gets a private hidden drawable.
// Enabling this pool creates hidden drawables on demand on the SDL main thread
// and hands contexts seats on them: when all existing seats are taken a new
// drawable is created, and released drawables stay available for reuse.
// MEW4G_WGL_POOL_SEATS is how many contexts one pooled drawable may host. It
// must stay 1 on EGL (native Wayland); GLX/WGL tolerate more.
#define MEW4G_WGL_POOLED_DRAWABLES 0
#define MEW4G_WGL_POOL_SEATS 1

// Log waits that park a guest thread for a long time.
#define MEW4G_DIAG_WAITS 0

// 32-bit libsteam_api.so to load. When empty the usual locations are probed.
#define MEW4G_STEAM_API_PATH ""

// Helper executable for the static-musl dlopen bootstrap. Only used when no
// embedded helper was compiled in.
#define MEW4G_STATIC_DLOPEN_STUB ""

// DXVK shader compilation method: "dyasync", "async" or "none". Passed to
// DXVK at startup with the rest of the runtime configuration; changing it
// only requires rebuilding the runtime.
#define MEW4G_DXVK_SHADER_COMPILATION "dyasync"

// Built-in DXVK configuration options in standard dxvk.conf "key = value"
// syntax, separated by newlines or ';'. Parsed at startup by DXVK without
// reading any dxvk.conf from disk (and without recompiling DXVK when edited).
// Leave empty for DXVK defaults.
//
// Common options:
//   d3d9.floatEmulation = Strict | True | False
//   d3d9.lenientClear = True | False
//   d3d9.deferSurfaceCreation = True | False
//   d3d9.maxFrameLatency = 1
//   d3d9.maxAvailableMemory = 2048
//   d3d9.samplerAnisotropy = 16
//   d3d9.invariantPosition = True | False
//   d3d9.strictPow = True | False
//   d3d9.cachedDynamicBuffers = True | False
//   d3d9.seamlessCubes = True | False
//   d3d9.supportDFFormats = False
//   d3d9.forceSwapchainMSAA = 4
//   d3d11.cachedDynamicResources = a | v | i | c
//   d3d11.invariantPosition = True | False
//   d3d11.relaxedBarriers = True | False
//   d3d11.maxFeatureLevel = 11_0 | 10_1 | 10_0
//   dxgi.maxFrameRate = 60
//   dxgi.syncInterval = 0 | 1
//   dxgi.customVendorId = 10de | 1002 | 8086
//   dxgi.customDeviceId = ...
//   dxgi.hideNvidiaGpu = True | False
//   dxgi.hideIntelGpu = True | False
//   dxgi.hideAmdGpu = True | False
//   dxgi.deferSurfaceCreation = True | False
//   ddraw.forceLegacyPresent = True | False
//   dxvk.numCompilerThreads = 0
//   dxvk.tearFree = True | False
//
// Example:
//   #define MEW4G_DXVK_CONFIG "d3d9.deferSurfaceCreation = True; d3d9.maxFrameLatency = 1"
#define MEW4G_DXVK_CONFIG ""

// Capture successfully compiled Vulkan pipelines to mew4g-pso.bin in the
// startup directory. Disable after recording and rebuild to ship the capture.
#define MEW4G_DXVK_PSO_CAPTURE 0
