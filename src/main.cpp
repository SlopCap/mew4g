#include "core/arena.h"
#include "core/guest_thread.h"
#include "core/frame_limit.h"
#include "core/log.h"
#include "core/profiler.h"
#include "core/teb.h"
#include "core/time.h"
#include "mew4g_dxvk.h"
#include "module/module.h"
#include "generated/mew4g_exports.h"
#include "loader/asi_loader.h"
#include "pe/loader.h"
#include "pe/pe_path.h"
#include "pe/resource.h"
#include "win32/kernel32.h"
#include "win32/user32.h"
#include "win32/thread.h"
#include "win32/kernel32/fibers.h"
#include "win32/kernel32/toolhelp.h"
#include "win32/xinput.h"
#include "win32/sockets.h"
#include "win32/advapi32.h"
#include "win32/advapi_crypto.h"
#include "win32/advapi_security.h"
#include "win32/services.h"
#include "win32/dinput8.h"
#include "win32/shell32.h"
#include "win32/comctl32.h"
#include "win32/kernelbase.h"
#include "win32/kernel32/file_find.h"
#include "win32/kernel32/time_extra.h"
#include "win32/winmm.h"
#include "win32/kernel32/exceptions.h"
#include "win32/ole32.h"
#include "win32/opengl32.h"
#include "win32/d3d_bridge.h"
#ifdef MEW4G_STATIC_MUSL
#include "loader/static_dlopen.h"
#include "bridge/sdl_dlopen.h"
extern "C" int __mew4g_tls_pool_init(void);
#endif
extern "C" u32 MEW4GAPI GetModuleFileNameA(u32 hModule, char* buf, u32 size);
#include "win32/xaudio.h"
#include "win32/msvcrt.h"
#include "win32/ucrt.h"
#include "win32/gdiplus.h"
#include "win32/comdlg32.h"
#include "win32/imm32.h"
#include "win32/netapi32.h"
#include "win32/wininet.h"
#include "win32/winhttp.h"
#include "win32/wldap32.h"
#include "win32/normaliz.h"
#include "win32/iphlpapi.h"
#include "win32/bcrypt.h"
#include "win32/mswsock.h"
#include "win32/crypt32_extras.h"
#include "win32/msacm.h"
#include "win32/version.h"
#include "win32/wintrust.h"
#include "win32/imagehlp.h"
#include "win32/rpcrt4.h"
#include "win32/mf.h"
#include "win32/vfw.h"
#include "win32/wmvcore.h"
#include "win32/galaxy_api.h"
#include "win32/steam_bridge.h"
#include "win32/setupapi.h"
#include "win32/powrprof.h"
#include "win32/sensapi.h"
#include "win32/secur32.h"
#include "win32/wtsapi32.h"
#include "win32/kernel32/sysinfo.h"
#include "win32/kernel32/process_extra.h"
#include "win32/psapi.h"
#include "win32/kernel32/profile.h"
#include "win32/oleaut32.h"
#include "win32/shlwapi.h"
#include "win32/ntdll_compat.h"
#include "win32/mmdevice.h"
#include "win32/openal_driver.h"
#include "win32/dsound/dsound.h"
#include "win32/gdi/gdi.h"
#include "bridge/ui_bridge.h"
#include "bridge/gfx_backend.h"
#include "bridge/gamepad.h"
#include "bridge/redbook.h"
#include "vfs/vfs.h"
#include "config.h"

#ifdef MEW4G_HAS_EMBEDDED_PSO
extern "C" const unsigned char mew4g_embedded_pso[];
extern "C" const unsigned char mew4g_embedded_pso_end[];
#endif

#include <SDL3/SDL.h>

#ifndef MEW4G_GIT_HASH
#define MEW4G_GIT_HASH "unknown"
#endif

#include <stdio.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <limits.h>
#include <sys/mman.h>
#include <strings.h>

static bool mkdir_p(const char* path) {
    char tmp[PATH_MAX];
    usize n = strlen(path);
    if (n == 0 || n >= sizeof(tmp))
        return false;
    memcpy(tmp, path, n + 1);
    for (usize i = 1; i < n; i++) {
        if (tmp[i] == '/') {
            tmp[i] = 0;
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
                return false;
            tmp[i] = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
        return false;
    return true;
}

static const char* basename_of(const char* path) {
    const char* slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static void dirname_of(const char* path, char* out, usize cap) {
    usize n = strlen(path);
    while (n > 0 && path[n - 1] != '/')
        n--;
    if (n == 0) {
        // Bare file name: the directory is the current working directory.
        snprintf(out, cap, ".");
        return;
    }
    if (n >= cap)
        n = cap - 1;
    memcpy(out, path, n);
    out[n] = 0;
    if (n > 1 && out[n - 1] == '/')
        out[n - 1] = 0;
}

static LogLevel parse_level(const char* s) {
    if (!s) return LOG_INFO;
    if (!strcasecmp(s, "trace")) return LOG_TRACE;
    if (!strcasecmp(s, "debug")) return LOG_DEBUG;
    if (!strcasecmp(s, "info")) return LOG_INFO;
    if (!strcasecmp(s, "warn")) return LOG_WARN;
    if (!strcasecmp(s, "error")) return LOG_ERROR;
    if (!strcasecmp(s, "none")) return LOG_NONE;
    return LOG_INFO;
}

static bool host_file(const char* path) {
    struct stat st;
    return path && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

// Resolve a Windows-style relative path below `root` case-insensitively so
// MEW4G_EXE ("Freedom.exe") matches mixed-case files on Linux ("Freedom.Exe").
static bool host_file_ci(const char* root, const char* rel, char* out, usize cap) {
    if (!root || !rel || !*rel || !out || !cap)
        return false;
    snprintf(out, cap, "%s/%s", root, rel);
    if (host_file(out))
        return true;
    char cur[PATH_MAX];
    snprintf(cur, sizeof(cur), "%s", root);
    const char* p = rel;
    while (*p) {
        while (*p == '/' || *p == '\\')
            p++;
        if (!*p)
            break;
        const char* end = p;
        while (*end && *end != '/' && *end != '\\')
            end++;
        usize len = (usize)(end - p);
        char comp[256];
        if (len >= sizeof(comp))
            return false;
        memcpy(comp, p, len);
        comp[len] = 0;
        DIR* d = opendir(cur);
        if (!d)
            return false;
        const char* matched = nullptr;
        char found[256];
        struct dirent* ent;
        while ((ent = readdir(d)) != nullptr) {
            if (strcasecmp(ent->d_name, comp) == 0) {
                snprintf(found, sizeof(found), "%s", ent->d_name);
                matched = found;
                break;
            }
        }
        closedir(d);
        if (!matched)
            return false;
        usize cur_len = strlen(cur);
        if (cur_len + 1 + strlen(matched) + 1 >= sizeof(cur))
            return false;
        cur[cur_len] = '/';
        memcpy(cur + cur_len + 1, matched, strlen(matched) + 1);
        p = end;
    }
    if (!host_file(cur))
        return false;
    snprintf(out, cap, "%s", cur);
    return true;
}

static bool host_dir(const char* path) {
    struct stat st;
    return path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

// SDL_GetPrefPath returns a path with a trailing separator.
static void strip_trailing_slashes(char* path) {
    usize n = strlen(path);
    while (n > 1 && path[n - 1] == '/')
        path[--n] = 0;
}

// The prefix is either the directory SDL_GetPrefPath(org, app) reports or,
// when MEW4G_PREFIX_MODE selects it, <startup cwd>/<MEW4G_PREFIX_FALLBACK_DIR>.
// SDL_GetPrefPath failure (or empty org/app) always falls back to userfiles.
static void resolve_prefix(const char* startup_cwd, char* out, usize cap) {
    const char* org = MEW4G_PREF_PATH_ORG;
    const char* app = MEW4G_PREF_PATH_APP;
    if (MEW4G_PREFIX_MODE == MEW4G_PREFIX_MODE_SDL && org && *org && app && *app) {
        char* pref = SDL_GetPrefPath(org, app);
        if (pref) {
            snprintf(out, cap, "%s", pref);
            SDL_free(pref);
            strip_trailing_slashes(out);
            return;
        }
    }
    snprintf(out, cap, "%s/%s", startup_cwd, MEW4G_PREFIX_FALLBACK_DIR);
}

struct GuestRun {
    const char* exe;
    const char* configured_args;
    int guest_argc;
    char** guest_argv;
    bool load_failed;
};

static void set_guest_command_line(const char* exe_path, const char* configured_args,
                                   int guest_argc, char** guest_argv) {
    char cmdline[2048];
    cmdline[0] = 0;
    auto append_arg = [&](const char* arg) {
        if (!arg) return;
        auto put = [&](char ch) {
            usize len = strlen(cmdline);
            if (len + 1 < sizeof(cmdline)) {
                cmdline[len] = ch;
                cmdline[len + 1] = 0;
            }
        };
        if (cmdline[0]) put(' ');
        bool quote = !arg[0];
        for (const char* p = arg; *p; ++p)
            if (*p == ' ' || *p == '\t' || *p == '"') quote = true;
        if (quote) put('"');
        while (*arg) {
            usize slashes = 0;
            while (*arg == '\\') { ++slashes; ++arg; }
            if (quote && (*arg == '"' || !*arg)) slashes *= 2;
            while (slashes--) put('\\');
            if (*arg == '"') put('\\');
            if (*arg) put(*arg++);
        }
        if (quote) put('"');
    };
    append_arg(exe_path);
    if (configured_args && configured_args[0]) {
        strncat(cmdline, " ", sizeof(cmdline) - strlen(cmdline) - 1);
        strncat(cmdline, configured_args, sizeof(cmdline) - strlen(cmdline) - 1);
    }
    for (int i = 0; i < guest_argc && i < 32; i++)
        append_arg(guest_argv[i]);
    kernel32_set_command_line(cmdline);
}

static void* guest_main(void* arg) {
    thread_main_started();
    GuestRun* run = (GuestRun*)arg;
    // Populate command line before loading the EXE and its static DLLs so
    // GetCommandLineA/W and PEB->ProcessParameters are valid in DllMain.
    char initial_exe[1024] = "";
    if (!vfs_guest_path(run->exe, initial_exe, sizeof(initial_exe)))
        snprintf(initial_exe, sizeof(initial_exe), "%s", run->exe);
    set_guest_command_line(initial_exe, run->configured_args, run->guest_argc, run->guest_argv);

    Module* main_module = loader_load_exe(run->exe);
    if (!main_module) {
        LOG_ERROR("failed to load %s", run->exe);
        run->load_failed = true;
        return (void*)1;
    }
    LOG_INFO("loaded %s at %08x entry=%08x", main_module->name, main_module->base,
             main_module->base + main_module->entry_rva);
    // Refresh command line with GetModuleFileNameA(0) in case MEW4G_PE_PATH
    // mapped the executable to a different guest path.
    char exe_path[1024] = "";
    if (GetModuleFileNameA(0, exe_path, sizeof(exe_path)) > 0 &&
        strcmp(exe_path, initial_exe) != 0) {
        set_guest_command_line(exe_path, run->configured_args, run->guest_argc, run->guest_argv);
    }
    loader_run_exe(main_module, 0, nullptr);
    return (void*)(uptr)guest_thread_exit_code();
}

int main(int argc, char** argv) {
    // Split the configured executable and its argument prefix at compile time.
    char pe_exe_path[PATH_MAX];
    const char* orig_exe = mew4g_configured_exe.path;
    const char* exe = orig_exe;
    const char* configured_args = mew4g_configured_exe.args;
    int guest_argc = argc - 1;
    char** guest_argv = argv + 1;

    char startup_cwd[PATH_MAX];
    if (!getcwd(startup_cwd, sizeof(startup_cwd)))
        snprintf(startup_cwd, sizeof(startup_cwd), ".");

    // The game root is the C:\gamedir mount. Normalize it first, or relative
    // paths below it (..\TdGame\Config\...) resolve against a bogus root.
    // MEW4G_GAMEDIR_HOST is relative to the startup directory, so launching
    // from the game root with "." or from a subdirectory with ".." mounts the
    // same tree.
    char game_dir_abs[PATH_MAX];
    const char* game_dir = nullptr;
    if (MEW4G_GAMEDIR_HOST[0]) {
        snprintf(game_dir_abs, sizeof(game_dir_abs), "%s/%s", startup_cwd,
                 MEW4G_GAMEDIR_HOST);
        char resolved[PATH_MAX];
        if (realpath(game_dir_abs, resolved))
            memcpy(game_dir_abs, resolved, strlen(resolved) + 1);
        game_dir = game_dir_abs;
    }

    // MEW4G_PE_PATH is the one user-facing search path left. Its contents
    // behave as if they were in the startup directory: the loader searches it
    // first, an executable outside the game root is found there, and
    // GetModuleFileNameA reports the files as C:\gamedir\<startup dir>.
    char pe_path_abs[PATH_MAX];
    const char* pe_path = getenv("MEW4G_PE_PATH");
    if (pe_path && *pe_path && realpath(pe_path, pe_path_abs))
        pe_path = pe_path_abs;

    // MEW4G_PE_PATH is queried first for every PE load ending in .dll or
    // .exe, including the main executable. If it does not contain the file,
    // fall back to resolving the executable the way a Windows launcher hands
    // it over: an absolute path is used as-is and a relative path is resolved
    // below the game root first, so "Binaries/Game.exe" names
    // C:\gamedir\Binaries\Game.exe and the whole tree stays visible.
    // MEW4G_GAMEDIR_HOST is the game root, never the executable's
    // subdirectory: pointing it at Binaries\ would hide the rest of the game.
    bool exe_from_pe_path = false;
    char pe_exe_lookup[PATH_MAX];
    if (pe_path_lookup(orig_exe, pe_exe_lookup, sizeof(pe_exe_lookup))) {
        snprintf(pe_exe_path, sizeof(pe_exe_path), "%s", pe_exe_lookup);
        exe = pe_exe_path;
        exe_from_pe_path = true;
    } else if (exe[0] != '/') {
        if (game_dir && host_file_ci(game_dir, exe, pe_exe_path, sizeof(pe_exe_path)))
            exe = pe_exe_path;
        // A name that is not below the game root is still resolved from the
        // directory mew4g was started in, as if the executable had been
        // launched from there directly.
    }

    // Resolve the guest executable to an absolute host path: relative module
    // paths would otherwise be interpreted against the guest cwd, which is not
    // the shell cwd, and GetModuleFileNameA would report the wrong directory.
    char exe_abs[PATH_MAX];
    if (realpath(exe, exe_abs)) {
        snprintf(pe_exe_path, sizeof(pe_exe_path), "%s", exe_abs);
        exe = pe_exe_path;
    }
    char exe_dir[PATH_MAX];
    dirname_of(exe, exe_dir, sizeof(exe_dir));

    if (MEW4G_PROFILE)
        profiler_init();

    // MEW4G_LOG_LEVEL overrides the build-time level for a single run, which is
    // what makes it possible to capture input/window diagnostics on a real
    // desktop without rebuilding.
    const char* level_env = getenv("MEW4G_LOG_LEVEL");
    log_set_level(parse_level(level_env && *level_env ? level_env : MEW4G_LOG_LEVEL));
    fprintf(stderr, "mew4g %s\n", MEW4G_GIT_HASH);
    LOG_INFO("mew4g starting");
    frame_limit_init();

    if (!arena_init(&g_arena, kArenaBase, kArenaSizeMax)) {
        // Some hosts already have something mapped inside the larger range
        // (preloaded libraries, a sanitizer runtime). Keep the old size as a
        // fallback rather than refusing to start.
        LOG_WARN("arena: %u MiB reservation failed, retrying with %u MiB",
                 kArenaSizeMax / (1024 * 1024), kArenaSizeMin / (1024 * 1024));
        if (!arena_init(&g_arena, kArenaBase, kArenaSizeMin))
            return 1;
    }

    // The host binary is non-PIE and lives below the guest arena (kMainElfBase).
    if (!teb_init_process(0))
        return 1;
    TEB* loader_teb = (TEB*)arena_alloc(&g_arena, sizeof(TEB), kPageSize, 0,
                                        PROT_READ | PROT_WRITE);
#ifdef MEW4G_STATIC_MUSL
    // A static constructor may have bound a bootstrap TEB (see
    // src/core/early_init.cpp); release it so the real TEB reuses the slot.
    teb_unbind_current();
#endif
    if (!loader_teb || !teb_bind_thread(loader_teb, teb_peb(), 0, 0, 0)) {
        LOG_ERROR("failed to bind loader TEB");
        return 1;
    }
#ifdef MEW4G_STATIC_MUSL
    // Reserve the pool every host-created thread takes its musl TCB from.
    __mew4g_tls_pool_init();
    if (!mew4g_static_dlopen_init(argv)) {
        LOG_ERROR("failed to bootstrap the host dynamic linker");
        return 1;
    }
    if (TEB* t = teb_current()) {
        t->host_gs_sel = mew4g_static_host_gs();
        t->musl_gs_sel = mew4g_static_musl_gs();
    }
    if (!sdl_dlopen_init())
        return 1;
#endif
    // Resolve the userfiles prefix before any DXVK initialization, so neither
    // the log nor the shader cache falls back to the game directory.
    char prefix_path[PATH_MAX];
    resolve_prefix(startup_cwd, prefix_path, sizeof(prefix_path));
    if (!mkdir_p(prefix_path)) {
        LOG_ERROR("prefix: cannot create %s: %s", prefix_path, strerror(errno));
        return 1;
    }
    char prefix_abs[PATH_MAX];
    if (realpath(prefix_path, prefix_abs))
        memcpy(prefix_path, prefix_abs, strlen(prefix_abs) + 1);
    LOG_INFO("prefix: %s", prefix_path);

    // Must run before d3d_init() registers the built-in D3D modules: the
    // OpenGL fallback makes the loader pick the WineD3D d3d9.dll instead.
    gfx_backend_init(exe);
    // The WineD3D fallback can boot a different executable
    // (MEW4G_GL_FALLBACK_EXE, for games whose DX9 and DX10/11 builds are
    // separate files). Everything below uses `exe`, so switch here, before the
    // VFS and the loader see it.
    if (const char* fallback_exe = gfx_backend_alternate_exe()) {
        snprintf(pe_exe_path, sizeof(pe_exe_path), "%s", fallback_exe);
        exe = pe_exe_path;
        configured_args = mew4g_configured_gl_exe.args;
        dirname_of(exe, exe_dir, sizeof(exe_dir));
        LOG_INFO("booting the OpenGL fallback executable %s", exe);
    }

#ifndef MEW4G_DISABLE_DXVK
    const void* pso_data = nullptr;
    size_t pso_size = 0;
#ifdef MEW4G_HAS_EMBEDDED_PSO
    pso_data = mew4g_embedded_pso;
    pso_size = size_t(mew4g_embedded_pso_end - mew4g_embedded_pso);
#endif
    char pso_capture_path[PATH_MAX] = {};
#if MEW4G_DXVK_PSO_CAPTURE
    int pso_path_len = snprintf(pso_capture_path, sizeof(pso_capture_path),
                                "%s/mew4g-pso.bin", startup_cwd);
    if (pso_path_len < 0 || (size_t)pso_path_len >= sizeof(pso_capture_path)) {
        LOG_ERROR("PSO capture: startup path is too long");
        return 1;
    }
#endif
    Mew4gDxvkConfig dxvk_config = {};
    dxvk_config.size = sizeof(dxvk_config);
    dxvk_config.exe_name = basename_of(exe);
    dxvk_config.exe_path = exe;
    dxvk_config.log_path = prefix_path;
    dxvk_config.state_cache_path = prefix_path;
    dxvk_config.config = MEW4G_DXVK_CONFIG;
    dxvk_config.shader_compilation = MEW4G_DXVK_SHADER_COMPILATION;
    dxvk_config.pso_data = pso_data;
    dxvk_config.pso_size = pso_size;
    dxvk_config.pso_capture_path =
        pso_capture_path[0] ? pso_capture_path : nullptr;
    mew4g_dxvk_configure(&dxvk_config);
#endif
    // The Windows command line must start with the guest executable path.
    // Passing the host argv[0] made Chrome Engine derive its root directory
    // from a Linux path and abort engine creation.

    u32 fs_self = 0;
    __asm__ __volatile__("movl %%fs:0x18, %0" : "=r"(fs_self));
    LOG_DEBUG("loader TEB %p fs self %08x", loader_teb, fs_self);
    module_init();
    mew4g_register_builtins();
    kernel32_init();
    thread_init();
    fibers_init();
    toolhelp_init();
    xinput_init();
    sockets_init();
    advapi32_init();
    crypto_init();
    security_init();
    services_init();
    dinput8_init();
    gdiplus_init();
    ucrt_init();
    shell32_init();
    comctl32_init();
    kernelbase_init();
    file_find_init();
    resource_init();
    time_extra_init();
    winmm_init();
    exceptions_init();
    exceptions_install_signal_handlers();
    ole32_init();
    opengl32_init();
    sysinfo_init();
    process_init();
    psapi_init();
    profile_init();
    oleaut32_init();
    shlwapi_init();
    ntdll_compat_init();
    mmdevice_init();
    openal_driver_init();
    user32_init();
    gdi32_init();
    d3d_init();
    xaudio_init();
    // msvcrt is provided by the game or Wine when present; the builtin fallback
    // lacks MSVC C++ EH and should not shadow a real msvcrt.dll.
    comdlg32_init();
    imm32_init();
    netapi32_init();
    wininet_init();
    winhttp_init();
    wldap32_init();
    normaliz_init();
    iphlpapi_init();
    bcrypt_init();
    mswsock_init();
    crypt32_extras_init();
    msacm_init();
    version_init();
    wintrust_init();
    imagehlp_init();
    faultrep_init();
    rpcrt4_init();
    vfw_init();
    wmvcore_init();
    galaxy_api_init();
    mf_init();
    setupapi_init();
    powrprof_init();
    sensapi_init();
    secur32_init();
    wtsapi32_init();
    module_forward_api_sets();

    char prefix_sys32[1024];
    char prefix_windows[1024];
    char prefix_drive[1024];
    snprintf(prefix_drive, sizeof(prefix_drive), "%s/drive_c", prefix_path);
    snprintf(prefix_windows, sizeof(prefix_windows), "%s/windows", prefix_drive);
    snprintf(prefix_sys32, sizeof(prefix_sys32), "%s/system32", prefix_windows);
    mkdir_p(prefix_sys32);
    mkdir_p(prefix_windows);
    if (!vfs_init(prefix_path, game_dir))
        return 1;
    // PE files loaded from MEW4G_PE_PATH sit outside the C:\gamedir tree but
    // must be reported where the guest path says they are, otherwise engines
    // and DLLs that derive paths from GetModuleFileNameA look in the wrong
    // place (even when only sidecar DLLs, not the EXE itself, live in
    // MEW4G_PE_PATH).
    if (pe_path && *pe_path) {
        char logical_host[PATH_MAX];
        char arg_dir[PATH_MAX] = ".";
        if (orig_exe[0] != '/')
            dirname_of(orig_exe, arg_dir, sizeof(arg_dir));
        bool have = false;
        if (exe_from_pe_path) {
            if (strcmp(arg_dir, ".") != 0) {
                // Prefer the game-root-relative directory, then the startup
                // directory (launching from the game root with ".." mounts its
                // parent, so the executable's directory is relative to the
                // startup directory).
                if (game_dir) {
                    snprintf(logical_host, sizeof(logical_host), "%s/%s", game_dir, arg_dir);
                    have = host_dir(logical_host);
                }
                if (!have) {
                    snprintf(logical_host, sizeof(logical_host), "%s/%s", startup_cwd, arg_dir);
                    have = host_dir(logical_host);
                }
            }
        } else if (host_dir(exe_dir)) {
            snprintf(logical_host, sizeof(logical_host), "%s", exe_dir);
            have = true;
        }
        bool logical_is_exe_dir = have;
        if (!have)
            snprintf(logical_host, sizeof(logical_host), "%s", startup_cwd);
        char logical_real[PATH_MAX];
        const char* logical = realpath(logical_host, logical_real) ? logical_real
                                                                  : startup_cwd;
        char logical_win[1024];
        if (vfs_guest_path(logical, logical_win, sizeof(logical_win))) {
            vfs_add_guest_alias(pe_path, logical_win);
            // A structured PE tree (for example <pe>/Binaries/game.exe, as
            // staged by the fixtures) mirrors the executable's subdirectory.
            // Map that host subdirectory directly to the logical executable
            // directory so GetModuleFileName reports ...\Binaries\game.exe
            // instead of ...\Binaries\Binaries\game.exe.
            if (logical_is_exe_dir && strcmp(arg_dir, ".") != 0) {
                char pe_sub[PATH_MAX];
                int n = snprintf(pe_sub, sizeof(pe_sub), "%s/%s", pe_path, arg_dir);
                if (n > 0 && (usize)n < sizeof(pe_sub) && host_dir(pe_sub))
                    vfs_add_guest_alias(pe_sub, logical_win);
            }
        }
    }
    {
        // A Windows launch starts the process in the executable's directory,
        // not in the game root, so map that directory through C:\\gamedir.
        // Relative file access, the PEB CurrentDirectory and
        // GetModuleFileNameA then agree with the launcher.
        char exe_dir_win[1024];
        if (vfs_guest_path(exe_dir, exe_dir_win, sizeof(exe_dir_win))) {
            if (!vfs_set_cwd(exe_dir_win))
                LOG_WARN("vfs: cannot start in %s", exe_dir_win);
        } else {
            LOG_WARN("vfs: %s is outside the mount, starting in %s", exe_dir,
                     vfs_cwd());
        }
    }
    advapi32_reload_registry();

    loader_init();
    dsound_init();
    // MEW4G_PE_PATH is searched first: its contents behave as if they were in
    // the startup directory.
    if (pe_path && *pe_path)
        loader_add_search_dir(pe_path);
    loader_add_search_dir(exe_dir);
    loader_add_search_dir(prefix_sys32);
    loader_add_search_dir(prefix_windows);
    loader_add_search_dir(".");
    if (game_dir)
        loader_add_search_dir(game_dir);

    // ASI plugins are scanned below the game root and the executable's
    // directory on the first load of a configured trigger DLL.
    asi_loader_init(game_dir, exe_dir);

    msvcrt_init_fallback(exe_dir);
#ifndef MEW4G_NO_STEAM
    steam_api_init(exe_dir);
#endif

    // Host-side initialization is done on the loader thread. Release its FS
    // selector so guest threads do not exhaust the limited GDT TLS entries.
    // The static-musl build keeps it: the SDL wrappers need the main thread's
    // TEB to find the host TLS selector.
#ifndef MEW4G_STATIC_MUSL
    teb_unbind_current();
#endif

    GuestRun run = {exe, configured_args, guest_argc, guest_argv, false};
    GuestThread thread;
    ui_bridge_init();
    ui_bridge_set_event_handler(user32_on_sdl_event);
    ui_bridge_ensure_sdl();
    gamepad_update();
    if (!guest_thread_create(1024 * 1024, guest_main, &run, &thread, true))
        return 1;
    while (!guest_thread_process_exited()) {
        ui_bridge_pump();
        user32_release_pending_windows();
        user32_pump_timers();
        gamepad_update();
        if (guest_thread_process_exited())
            break;
        // Wake immediately for UI-bridge calls/SDL events, and at the next
        // timer or gamepad poll deadline otherwise.
        ui_bridge_wait(user32_next_timer_ms(10));
    }
    guest_thread_arm_exit_watchdog(guest_thread_exit_code(), 2);
    // Unblock any guest thread waiting in ui_bridge_call() before joining.
    ui_bridge_begin_shutdown();
    if (!guest_thread_join(&thread))
        return 1;
    ui_bridge_pump();
    redbook_shutdown();
    user32_release_orphaned_windows();
    ui_bridge_shutdown();

    advapi32_shutdown();
    if (run.load_failed)
        return 1;
    u32 code = guest_thread_exit_code();
    LOG_INFO("mew4g exiting with code %u", code);
    loader_dump_modules();
    arena_dump(&g_arena);
#ifdef MEW4G_STATIC_MUSL
    // The guest process is gone and every subsystem has been shut down. Skip
    // the C++ static destructors: this runtime is a container for the Win32
    // process, and running host/libc++ teardown after the guest exits only
    // unmasks teardown-order bugs.
    _exit((int)code);
#else
    return (int)code;
#endif
}
