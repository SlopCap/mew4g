// steam_api.dll -> libsteam_api.so bridge.
//
// The guest is Win32/x86 (MSVC thiscall for interface vtables, cdecl for the
// flat API).  libsteam_api.so is a Linux/i386 SysV library.  Generated
// assembly thunks translate between the two, while the wrapper objects carry
// the real host interface pointer next to a guest-callable vtable.

#include "config.h"
#include "win32/steam_bridge.h"
#include "generated/steam_bridge_generated.h"
#include "generated/steam_legacy_generated.h"
#include "core/fp_state.h"
#include "core/log.h"
#include "core/symtab.h"
#include "core/sync.h"
#include "module/module.h"
#include "vfs/vfs.h"

#ifdef MEW4G_STATIC_MUSL
#include "bridge/sdl_dlopen.h"
#include "loader/static_dlopen.h"
#endif

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define STEAM_CALL __attribute__((force_align_arg_pointer))

namespace {

using InitFn = bool (*)();
using VoidFn = void (*)();
using BoolFn = bool (*)();
using BoolU32Fn = bool (*)(u32);
using IntFn = int (*)();
using StrFn = const char* (*)();
using ContextInitFn = void* (*)(void*);
using CreateInterfaceFn = void* (*)(const char*);
using FindIfaceFn = void* (*)(int, const char*);
using RegisterCallbackFn = void (*)(void*, int);
using RegisterCallResultFn = void (*)(void*, u64);
using UnregisterCallbackFn = void (*)(void*);
using UnregisterCallResultFn = void (*)(void*, u64);
using TryCatchFn = void (*)(bool);
using MiniDumpFn = void (*)(u32, void*, u32);
using StringFn = void (*)(const char*);
using AppIdFn = void (*)(u32);
using BreakpadFn = void (*)(const char*, const char*, const char*, bool, void*, void*);
using GameServerInitFn = bool (*)(u32, u16, u16, u16, u32, const char*);
using GetSteamIdFn = u64 (*)();

static void* g_host = nullptr;
static bool g_host_tried = false;
static char g_exe_dir[1024] = {};

static InitFn p_Init = nullptr;
static InitFn p_InitSafe = nullptr;
static VoidFn p_Shutdown = nullptr;
static VoidFn p_RunCallbacks = nullptr;
static BoolFn p_IsSteamRunning = nullptr;
static BoolU32Fn p_RestartAppIfNecessary = nullptr;
static StrFn p_GetSteamInstallPath = nullptr;
static VoidFn p_ReleaseCurrentThreadMemory = nullptr;
static IntFn p_GetHSteamUser = nullptr;
static IntFn p_GetHSteamPipe = nullptr;
static ContextInitFn p_ContextInit = nullptr;
static CreateInterfaceFn p_CreateInterface = nullptr;
static FindIfaceFn p_FindUserInterface = nullptr;
static FindIfaceFn p_FindGameServerInterface = nullptr;
static RegisterCallbackFn p_RegisterCallback = nullptr;
static RegisterCallResultFn p_RegisterCallResult = nullptr;
static UnregisterCallbackFn p_UnregisterCallback = nullptr;
static UnregisterCallResultFn p_UnregisterCallResult = nullptr;
static TryCatchFn p_SetTryCatchCallbacks = nullptr;
static MiniDumpFn p_WriteMiniDump = nullptr;
static StringFn p_SetMiniDumpComment = nullptr;
static BreakpadFn p_UseBreakpadCrashHandler = nullptr;
static AppIdFn p_SetBreakpadAppID = nullptr;
static GameServerInitFn p_GameServerInit = nullptr;
static GameServerInitFn p_GameServerInitSafe = nullptr;
static VoidFn p_GameServerShutdown = nullptr;
static VoidFn p_GameServerRunCallbacks = nullptr;
static IntFn p_GameServerGetHSteamUser = nullptr;
static IntFn p_GameServerGetHSteamPipe = nullptr;
static BoolFn p_GameServerBSecure = nullptr;
static GetSteamIdFn p_GameServerGetSteamID = nullptr;

static void* g_iface_objects[256] = {};
static int g_rs_iface_version = 0; // Parsed from steam_interfaces.txt if present
static int g_client_iface_version = 0;
static int g_user_iface_version = 0;
static int g_friends_iface_version = 0;
static int g_userstats_iface_version = 0;
static int g_utils_iface_version = 0;
static int g_matchmaking_iface_version = 0;
static void* (*p_HostSteamRemoteStorage)() = nullptr;
static void* (*p_HostSteamClient)() = nullptr;
static void* (*p_HostSteamUser)() = nullptr;
static void* (*p_HostSteamFriends)() = nullptr;
static void* (*p_HostSteamUserStats)() = nullptr;
static void* (*p_HostSteamUtils)() = nullptr;
static void* (*p_HostSteamMatchmaking)() = nullptr;
static void* g_rs012_obj[2] = {};
static void* g_client015_obj[2] = {};
static void* g_user017_obj[2] = {};
static void* g_friends014_obj[2] = {};
static void* g_userstats011_obj[2] = {};
static void* g_utils006_obj[2] = {};
static void* g_matchmaking008_obj[2] = {};

struct SteamHostGuard {
#ifdef MEW4G_STATIC_MUSL
    SteamHostGuard() { sdl_host_enter(); }
    ~SteamHostGuard() { sdl_host_leave(); }
#endif
};

// Reverse guard used when libsteam_api.so invokes a guest callback while %gs
// points to glibc's TCB: switch back to musl TLS for the guest/runtime call,
// then restore glibc TLS before returning into libsteam_api.so.
struct SteamGuestCallbackGuard {
#ifdef MEW4G_STATIC_MUSL
    SteamGuestCallbackGuard() { sdl_host_leave(); }
    ~SteamGuestCallbackGuard() { sdl_host_enter(); }
#endif
};

// CCallbackBase layout (12 bytes on both Win32 MSVC and Linux i386 SysV):
//   0x00: void** vtbl
//   0x04: u8     m_nCallbackFlags
//   0x08: i32    m_iCallback
// Note: MSVC emits overloaded virtuals of the same name in REVERSE declaration
// order in the vtable, whereas GCC/Itanium ABI emits them in declaration order:
//   Linux/GCC: [0]=Run(void*), [1]=Run(void*,bool,u64), [2]=GetCallbackSizeBytes()
//   Win32/MSVC:[0]=Run(void*,bool,u64), [1]=Run(void*), [2]=GetCallbackSizeBytes()
struct SteamCallbackBase {
    void** vtbl;
    u8 flags;
    i32 callback_id;
};

struct SteamCallbackProxy {
    void** vtbl;
    u8 flags;
    i32 callback_id;
    SteamCallbackBase* guest;
    u64 call_handle; // 0 for RegisterCallback, non-zero for RegisterCallResult
    SteamCallbackProxy* next;
};

static mew4g_mutex_t g_cb_lock = MEW4G_MUTEX_INITIALIZER;
static SteamCallbackProxy* g_cb_proxies = nullptr;

static void proxy_cb_run1(SteamCallbackProxy* self, void* pvParam) {
    SteamGuestCallbackGuard tls_guard;
    SteamCallbackBase* guest = self->guest;
    if (!guest || !guest->vtbl)
        return;
    guest->flags = self->flags;
    guest->callback_id = self->callback_id;
    using GuestRun1 = void(__attribute__((thiscall))*)(void*, void*);
    GuestCallFp fp;
    ((GuestRun1)guest->vtbl[1])(guest, pvParam);
}

static void proxy_cb_run3(SteamCallbackProxy* self, void* pvParam, bool bIOFailure,
                          u64 hSteamAPICall) {
    SteamGuestCallbackGuard tls_guard;
    SteamCallbackBase* guest = self->guest;
    if (!guest || !guest->vtbl)
        return;
    guest->flags = self->flags;
    guest->callback_id = self->callback_id;
    using GuestRun3 = void(__attribute__((thiscall))*)(void*, void*, bool, u64);
    GuestCallFp fp;
    ((GuestRun3)guest->vtbl[0])(guest, pvParam, bIOFailure, hSteamAPICall);
}

static i32 proxy_cb_get_size(SteamCallbackProxy* self) {
    SteamGuestCallbackGuard tls_guard;
    SteamCallbackBase* guest = self->guest;
    if (!guest || !guest->vtbl)
        return 0;
    using GuestGetSize = i32(__attribute__((thiscall))*)(void*);
    GuestCallFp fp;
    return ((GuestGetSize)guest->vtbl[2])(guest);
}

static void* g_cb_proxy_vtbl[] = {
    (void*)&proxy_cb_run1,
    (void*)&proxy_cb_run3,
    (void*)&proxy_cb_get_size,
};

static SteamCallbackProxy* cb_proxy_get_or_create(void* guest_cb, u64 call_handle) {
    SteamCallbackBase* guest = (SteamCallbackBase*)guest_cb;
    mew4g_mutex_lock(&g_cb_lock);
    for (SteamCallbackProxy* p = g_cb_proxies; p; p = p->next) {
        if (p->guest == guest && p->call_handle == call_handle) {
            p->flags = guest->flags;
            p->callback_id = guest->callback_id;
            mew4g_mutex_unlock(&g_cb_lock);
            return p;
        }
    }
    SteamCallbackProxy* p = (SteamCallbackProxy*)calloc(1, sizeof(SteamCallbackProxy));
    if (p) {
        p->vtbl = g_cb_proxy_vtbl;
        p->flags = guest->flags;
        p->callback_id = guest->callback_id;
        p->guest = guest;
        p->call_handle = call_handle;
        p->next = g_cb_proxies;
        g_cb_proxies = p;
    }
    mew4g_mutex_unlock(&g_cb_lock);
    return p;
}

static SteamCallbackProxy* cb_proxy_take(void* guest_cb, u64 call_handle) {
    SteamCallbackBase* guest = (SteamCallbackBase*)guest_cb;
    mew4g_mutex_lock(&g_cb_lock);
    for (SteamCallbackProxy** pp = &g_cb_proxies; *pp; pp = &(*pp)->next) {
        if ((*pp)->guest == guest && (*pp)->call_handle == call_handle) {
            SteamCallbackProxy* found = *pp;
            *pp = found->next;
            found->next = nullptr;
            mew4g_mutex_unlock(&g_cb_lock);
            return found;
        }
    }
    mew4g_mutex_unlock(&g_cb_lock);
    return nullptr;
}

static void* host_dlopen(const char* path, int flags) {
#ifdef MEW4G_STATIC_MUSL
    const Mew4gDlopen* host = mew4g_static_dlopen();
    if (!host || !host->dlopen)
        return nullptr;
    SteamHostGuard guard;
    return host->dlopen(path, flags);
#else
    return dlopen(path, flags);
#endif
}

static void* host_dlsym(void* handle, const char* name) {
#ifdef MEW4G_STATIC_MUSL
    const Mew4gDlopen* host = mew4g_static_dlopen();
    if (!host || !host->dlsym)
        return nullptr;
    SteamHostGuard guard;
    return host->dlsym(handle, name);
#else
    return dlsym(handle, name);
#endif
}

} // namespace

extern "C" unsigned long long steam_missing() {
    return 0;
}

extern "C" void* steam_iface_get(u32 index);

static void install_interface_hooks(void);

static void try_load(const char* path) {
    if (g_host || !path || !*path)
        return;
    g_host = host_dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (g_host)
        LOG_INFO("steam: loaded %s", path);
}

static void load_host() {
    if (g_host_tried)
        return;
    g_host_tried = true;

    if (MEW4G_STEAM_API_PATH[0])
        try_load(MEW4G_STEAM_API_PATH);

    if (!g_host) {
        char path[2048];
        if (g_exe_dir[0]) {
            snprintf(path, sizeof(path), "%s/libsteam_api.so", g_exe_dir);
            try_load(path);
        }
        try_load("libsteam_api.so");
        try_load("./libsteam_api.so");

        char win_path[] = "C:\\gamedir\\libsteam_api.so";
        char host[1024];
        if (vfs_resolve(win_path, host, sizeof(host), false))
            try_load(host);
    }

    if (!g_host) {
        const char* home = getenv("HOME");
        if (home) {
            char path[1024];
            snprintf(path, sizeof(path), "%s/.steam/steam/ubuntu12_32/libsteam_api.so", home);
            try_load(path);
            snprintf(path, sizeof(path), "%s/.steam/debian-installation/ubuntu12_32/libsteam_api.so", home);
            try_load(path);
        }
        try_load("/usr/lib/i386-linux-gnu/libsteam_api.so");
        try_load("/usr/lib32/libsteam_api.so");
    }

    if (!g_host) {
        LOG_WARN("steam: libsteam_api.so not found; Steam APIs will return failure");
        return;
    }

    auto sym = [](const char* name) { return host_dlsym(g_host, name); };
#define LOAD(fn, name) fn = (decltype(fn))sym(name)
    LOAD(p_Init, "SteamAPI_Init");
    LOAD(p_InitSafe, "SteamAPI_InitSafe");
    LOAD(p_Shutdown, "SteamAPI_Shutdown");
    LOAD(p_RunCallbacks, "SteamAPI_RunCallbacks");
    LOAD(p_IsSteamRunning, "SteamAPI_IsSteamRunning");
    LOAD(p_RestartAppIfNecessary, "SteamAPI_RestartAppIfNecessary");
    LOAD(p_GetSteamInstallPath, "SteamAPI_GetSteamInstallPath");
    LOAD(p_ReleaseCurrentThreadMemory, "SteamAPI_ReleaseCurrentThreadMemory");
    LOAD(p_GetHSteamUser, "SteamAPI_GetHSteamUser");
    LOAD(p_GetHSteamPipe, "SteamAPI_GetHSteamPipe");
    LOAD(p_ContextInit, "SteamInternal_ContextInit");
    LOAD(p_CreateInterface, "SteamInternal_CreateInterface");
    LOAD(p_FindUserInterface, "SteamInternal_FindOrCreateUserInterface");
    LOAD(p_FindGameServerInterface, "SteamInternal_FindOrCreateGameServerInterface");
    LOAD(p_RegisterCallback, "SteamAPI_RegisterCallback");
    LOAD(p_RegisterCallResult, "SteamAPI_RegisterCallResult");
    LOAD(p_UnregisterCallback, "SteamAPI_UnregisterCallback");
    LOAD(p_UnregisterCallResult, "SteamAPI_UnregisterCallResult");
    LOAD(p_SetTryCatchCallbacks, "SteamAPI_SetTryCatchCallbacks");
    LOAD(p_WriteMiniDump, "SteamAPI_WriteMiniDump");
    LOAD(p_SetMiniDumpComment, "SteamAPI_SetMiniDumpComment");
    LOAD(p_UseBreakpadCrashHandler, "SteamAPI_UseBreakpadCrashHandler");
    LOAD(p_SetBreakpadAppID, "SteamAPI_SetBreakpadAppID");
    LOAD(p_GameServerInit, "SteamInternal_GameServer_Init");
    LOAD(p_GameServerInitSafe, "SteamGameServer_InitSafe");
    LOAD(p_GameServerShutdown, "SteamGameServer_Shutdown");
    LOAD(p_GameServerRunCallbacks, "SteamGameServer_RunCallbacks");
    LOAD(p_GameServerGetHSteamUser, "SteamGameServer_GetHSteamUser");
    LOAD(p_GameServerGetHSteamPipe, "SteamGameServer_GetHSteamPipe");
    LOAD(p_GameServerBSecure, "SteamGameServer_BSecure");
    LOAD(p_GameServerGetSteamID, "SteamGameServer_GetSteamID");
    LOAD(p_HostSteamRemoteStorage, "SteamRemoteStorage");
    LOAD(p_HostSteamClient, "SteamClient");
    LOAD(p_HostSteamUser, "SteamUser");
    LOAD(p_HostSteamFriends, "SteamFriends");
    LOAD(p_HostSteamUserStats, "SteamUserStats");
    LOAD(p_HostSteamUtils, "SteamUtils");
    LOAD(p_HostSteamMatchmaking, "SteamMatchmaking");
#undef LOAD

    // Detect legacy Steamworks interface versions from steam_interfaces.txt so
    // older games (e.g. SDK 1.29) get version-exact vtable layouts rather than
    // the latest SDK's shifted slots.
    {
        const char* candidates[2] = {nullptr, "steam_interfaces.txt"};
        char path[2048];
        if (g_exe_dir[0]) {
            snprintf(path, sizeof(path), "%s/steam_interfaces.txt", g_exe_dir);
            candidates[0] = path;
        }
        for (const char* p : candidates) {
            if (!p) continue;
            FILE* f = fopen(p, "r");
            if (!f) continue;
            char line[256];
            while (fgets(line, sizeof(line), f)) {
                int ver = 0;
                if (sscanf(line, "STEAMREMOTESTORAGE_INTERFACE_VERSION%d", &ver) == 1 && ver > 0) {
                    g_rs_iface_version = ver;
                    LOG_INFO("steam: detected STEAMREMOTESTORAGE_INTERFACE_VERSION%03d", ver);
                } else if (sscanf(line, "SteamClient%d", &ver) == 1 && ver > 0) {
                    g_client_iface_version = ver;
                    LOG_INFO("steam: detected SteamClient%03d", ver);
                } else if (sscanf(line, "SteamUser%d", &ver) == 1 && ver > 0) {
                    g_user_iface_version = ver;
                    LOG_INFO("steam: detected SteamUser%03d", ver);
                } else if (sscanf(line, "SteamFriends%d", &ver) == 1 && ver > 0) {
                    g_friends_iface_version = ver;
                    LOG_INFO("steam: detected SteamFriends%03d", ver);
                } else if (sscanf(line, "STEAMUSERSTATS_INTERFACE_VERSION%d", &ver) == 1 && ver > 0) {
                    g_userstats_iface_version = ver;
                    LOG_INFO("steam: detected STEAMUSERSTATS_INTERFACE_VERSION%03d", ver);
                } else if (sscanf(line, "SteamUtils%d", &ver) == 1 && ver > 0) {
                    g_utils_iface_version = ver;
                    LOG_INFO("steam: detected SteamUtils%03d", ver);
                } else if (sscanf(line, "SteamMatchMaking%d", &ver) == 1 && ver > 0) {
                    g_matchmaking_iface_version = ver;
                    LOG_INFO("steam: detected SteamMatchMaking%03d", ver);
                }
            }
            fclose(f);
            break;
        }
    }

    for (u32 i = 0; i < g_steam_method_sym_count; i++) {
        void* fn = sym(g_steam_method_syms[i].name);
        *g_steam_method_syms[i].slot = fn ? fn : (void*)&steam_missing;
    }
    install_interface_hooks();

    for (u32 i = 0; i < g_steam_iface_count; i++) {
        const SteamIfaceDesc& iface = g_steam_ifaces[i];
        for (int ver = 30; ver >= 1 && !*iface.accessor_slot; ver--) {
            char name[128];
            snprintf(name, sizeof(name), "%s%03d", iface.accessor_prefix, ver);
            *iface.accessor_slot = sym(name);
        }
    }
}

static u32 iface_index_for_version(const char* version) {
    if (!version)
        return (u32)-1;
    char norm[256];
    usize n = 0;
    for (const char* p = version; *p && n + 1 < sizeof(norm); p++) {
        char c = *p;
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
            norm[n++] = c;
    }
    norm[n] = 0;

    u32 best = (u32)-1;
    usize best_len = 0;
    for (u32 i = 0; i < g_steam_iface_count; i++) {
        char key[128];
        usize kn = 0;
        for (const char* p = g_steam_ifaces[i].name; *p && kn + 1 < sizeof(key); p++) {
            char c = *p;
            if (c >= 'a' && c <= 'z')
                c = (char)(c - 'a' + 'A');
            key[kn++] = c;
        }
        key[kn] = 0;
        if (kn > best_len && strstr(norm, key)) {
            best = i;
            best_len = kn;
        }
    }
    return best;
}

static void* wrap_host_interface(u32 index, void* host_iface) {
    if (index >= g_steam_iface_count || !host_iface)
        return nullptr;
    if (!g_iface_objects[index]) {
        void** obj = (void**)calloc(1, 8);
        if (!obj)
            return nullptr;
        obj[0] = g_steam_ifaces[index].vtable;
        g_iface_objects[index] = obj;
    }
    ((void**)g_iface_objects[index])[1] = host_iface;
    LOG_DEBUG("steam: iface %s host=%p obj=%p vtbl=%p method0=%p",
              g_steam_ifaces[index].name, host_iface, g_iface_objects[index],
              g_steam_ifaces[index].vtable,
              ((void**)g_steam_ifaces[index].vtable)[0]);
    return g_iface_objects[index];
}

static u32 iface_by_name(const char* name);

// Legacy interfaces: older Steamworks SDK versions expose different vtable
// layouts than the latest flat header.  The host library creates an
// exact-version implementation object when asked for e.g. "SteamUser019";
// wrap it with the version-exact Windows vtable so guest thiscall dispatch
// reaches the right host method.  One wrapper object is kept per descriptor.
static mew4g_mutex_t g_legacy_iface_lock = MEW4G_MUTEX_INITIALIZER;
static void* g_legacy_iface_objects[256] = {};
static void* wrap_legacy_desc(const SteamLegacyIfaceDesc* desc, void* host_iface) {
    if (!desc || !host_iface)
        return nullptr;
    usize index = (usize)(desc - g_steam_legacy_ifaces);
    if (index >= ARRAY_SIZE(g_legacy_iface_objects))
        return nullptr;
    mew4g_mutex_lock(&g_legacy_iface_lock);
    if (!g_legacy_iface_objects[index]) {
        void** obj = (void**)calloc(1, 8);
        if (!obj) {
            mew4g_mutex_unlock(&g_legacy_iface_lock);
            return nullptr;
        }
        obj[0] = desc->vtable;
        g_legacy_iface_objects[index] = obj;
    }
    void* obj = g_legacy_iface_objects[index];
    ((void**)obj)[1] = host_iface;
    mew4g_mutex_unlock(&g_legacy_iface_lock);
    LOG_DEBUG("steam: legacy iface %s (%s) host=%p obj=%p vtbl=%p",
              desc->name, desc->version, host_iface, obj, desc->vtable);
    return obj;
}

static void* wrap_legacy_client017(void* raw_host);

static void* wrap_versioned_interface(const char* version, void* raw_host) {
    if (!raw_host)
        return nullptr;
    if (version && strcasecmp(version, "SteamClient017") == 0)
        return wrap_legacy_client017(raw_host);
    const SteamLegacyIfaceDesc* legacy = steam_legacy_find(version);
    if (legacy)
        return wrap_legacy_desc(legacy, raw_host);
    u32 index = iface_index_for_version(version);
    if (index >= g_steam_iface_count)
        return nullptr;
    return wrap_host_interface(index, raw_host);
}

static void* wrap_versioned_or_family(const char* family, const char* version,
                                      void* raw_host) {
    if (!raw_host)
        return nullptr;
    void* wrapped = wrap_versioned_interface(version, raw_host);
    if (wrapped)
        return wrapped;
    return wrap_host_interface(iface_by_name(family), raw_host);
}

extern "C" void* steam_iface_get(u32 index) {
    if (index >= g_steam_iface_count)
        return nullptr;
    load_host();
    if (!g_host)
        return nullptr;

    const SteamIfaceDesc& iface = g_steam_ifaces[index];
    void* host_iface = nullptr;
    if (*iface.accessor_slot) {
        typedef void* (*AccessorFn)();
        SteamHostGuard guard;
        host_iface = ((AccessorFn)*iface.accessor_slot)();
    }

    if (!host_iface && !*iface.accessor_slot &&
        p_CreateInterface && !strcasecmp(iface.name, "Client")) {
        char ver[64];
        for (int v = 30; v >= 1 && !host_iface; v--) {
            snprintf(ver, sizeof(ver), "SteamClient%03d", v);
            SteamHostGuard guard;
            host_iface = p_CreateInterface(ver);
        }
    }
    if (!host_iface && !*iface.accessor_slot &&
        p_FindUserInterface && p_GetHSteamUser) {
        char ver[128];
        for (int v = 30; v >= 1 && !host_iface; v--) {
            snprintf(ver, sizeof(ver), "STEAM%s_INTERFACE_VERSION%03d", iface.name, v);
            SteamHostGuard guard;
            host_iface = p_FindUserInterface(p_GetHSteamUser(), ver);
        }
    }
    return wrap_host_interface(index, host_iface);
}

// Interface name -> index into g_steam_ifaces, baked at compile time from the
// name list steam_bridge_generated.h emits. The table is read-only and folds
// case (Steam lookups are case-insensitive), so it needs no initialization.
static constexpr auto g_steam_iface_map =
    mew4g_static_map_build<true, g_steam_iface_name_count,
                            STEAM_IFACE_HASH_CAP>(g_steam_iface_names);

static u32 iface_by_name(const char* name) {
    u32 index;
    if (!mew4g_static_map_get<true>(g_steam_iface_map, g_steam_iface_names,
                                    name, &index))
        return (u32)-1;
    return index;
}

// ISteamClient methods that return another interface hand back a raw host
// ISteam* pointer.  Generated thunks must wrap it in the guest-callable
// wrapper object before returning it to Win32 code; otherwise the next virtual
// call lands on a host vtable (or a null slot).  Hook those flat methods after
// symbol resolution and wrap their results by interface index.
using SteamGetIface4Fn = void* (*)(void*, int, int, const char*);
using SteamGetIface3Fn = void* (*)(void*, int, const char*);
using SteamGetIface2Fn = void* (*)(void*, int);

static void* steam_call_iface4(void** orig, const char* iface, void* self,
                               int user, int pipe, const char* version) {
    SteamGuestCallbackGuard guest;
    void* raw = nullptr;
    if (*orig) {
        SteamHostGuard host;
        raw = ((SteamGetIface4Fn)*orig)(self, user, pipe, version);
    }
    return wrap_versioned_or_family(iface, version, raw);
}

static void* steam_call_iface3(void** orig, const char* iface, void* self,
                               int pipe, const char* version) {
    SteamGuestCallbackGuard guest;
    void* raw = nullptr;
    if (*orig) {
        SteamHostGuard host;
        raw = ((SteamGetIface3Fn)*orig)(self, pipe, version);
    }
    return wrap_versioned_or_family(iface, version, raw);
}

static void* steam_call_iface_generic(void** orig, void* self, int user,
                                      int pipe, const char* version) {
    SteamGuestCallbackGuard guest;
    void* raw = nullptr;
    if (*orig) {
        SteamHostGuard host;
        raw = ((SteamGetIface4Fn)*orig)(self, user, pipe, version);
    }
    return wrap_versioned_interface(version, raw);
}

static void* steam_call_iface2(void** orig, const char* iface, void* self,
                               int arg) {
    SteamGuestCallbackGuard guest;
    void* raw = nullptr;
    if (*orig) {
        SteamHostGuard host;
        raw = ((SteamGetIface2Fn)*orig)(self, arg);
    }
    return wrap_host_interface(iface_by_name(iface), raw);
}

#define STEAM_IFACE_HOOK4(name, iface)                                      \
    static void* g_orig_##name = nullptr;                                   \
    static void* __attribute__((force_align_arg_pointer))                   \
    steam_hook_##name(void* self, int user, int pipe, const char* version) {\
        return steam_call_iface4(&g_orig_##name, iface, self, user, pipe,   \
                                 version);                                  \
    }
#define STEAM_IFACE_HOOK3(name, iface)                                      \
    static void* g_orig_##name = nullptr;                                   \
    static void* __attribute__((force_align_arg_pointer))                   \
    steam_hook_##name(void* self, int pipe, const char* version) {          \
        return steam_call_iface3(&g_orig_##name, iface, self, pipe,         \
                                 version);                                  \
    }

STEAM_IFACE_HOOK4(get_user, "User")
STEAM_IFACE_HOOK4(get_game_server, "GameServer")
STEAM_IFACE_HOOK4(get_friends, "Friends")
STEAM_IFACE_HOOK3(get_utils, "Utils")
STEAM_IFACE_HOOK4(get_matchmaking, "Matchmaking")
STEAM_IFACE_HOOK4(get_matchmaking_servers, "MatchmakingServers")
STEAM_IFACE_HOOK4(get_user_stats, "UserStats")
STEAM_IFACE_HOOK4(get_game_server_stats, "GameServerStats")
STEAM_IFACE_HOOK4(get_apps, "Apps")
STEAM_IFACE_HOOK4(get_networking, "Networking")
STEAM_IFACE_HOOK4(get_remote_storage, "RemoteStorage")
STEAM_IFACE_HOOK4(get_screenshots, "Screenshots")
STEAM_IFACE_HOOK4(get_http, "HTTP")
STEAM_IFACE_HOOK4(get_controller, "Controller")
STEAM_IFACE_HOOK4(get_ugc, "UGC")
STEAM_IFACE_HOOK4(get_music, "Music")
STEAM_IFACE_HOOK4(get_html_surface, "HTMLSurface")
STEAM_IFACE_HOOK4(get_inventory, "Inventory")
STEAM_IFACE_HOOK4(get_video, "Video")
STEAM_IFACE_HOOK4(get_parental_settings, "ParentalSettings")
STEAM_IFACE_HOOK4(get_input, "Input")
STEAM_IFACE_HOOK4(get_parties, "Parties")
STEAM_IFACE_HOOK4(get_remote_play, "RemotePlay")

static void* g_orig_get_generic = nullptr;
static void* __attribute__((force_align_arg_pointer))
steam_hook_get_generic(void* self, int user, int pipe, const char* version) {
    return steam_call_iface_generic(&g_orig_get_generic, self, user, pipe,
                                    version);
}

static void* g_orig_create_fake_udp_port = nullptr;
static void* __attribute__((force_align_arg_pointer))
steam_hook_create_fake_udp_port(void* self, int idx) {
    return steam_call_iface2(&g_orig_create_fake_udp_port,
                             "NetworkingFakeUDPPort", self, idx);
}
#undef STEAM_IFACE_HOOK4
#undef STEAM_IFACE_HOOK3

static void hook_steam_method(const char* method, void* wrapper, void** orig) {
    for (u32 i = 0; i < g_steam_method_sym_count; i++) {
        if (strcmp(g_steam_method_syms[i].name, method) != 0)
            continue;
        *orig = *g_steam_method_syms[i].slot;
        *g_steam_method_syms[i].slot = wrapper;
        return;
    }
    LOG_WARN("steam: method %s missing from bridge table", method);
}

static void install_interface_hooks(void) {
#define HOOK(name, method)                                                   \
    hook_steam_method("SteamAPI_ISteamClient_" method,                       \
                      (void*)&steam_hook_##name, &g_orig_##name)
    HOOK(get_user, "GetISteamUser");
    HOOK(get_game_server, "GetISteamGameServer");
    HOOK(get_friends, "GetISteamFriends");
    HOOK(get_utils, "GetISteamUtils");
    HOOK(get_matchmaking, "GetISteamMatchmaking");
    HOOK(get_matchmaking_servers, "GetISteamMatchmakingServers");
    hook_steam_method("SteamAPI_ISteamClient_GetISteamGenericInterface",
                      (void*)&steam_hook_get_generic, &g_orig_get_generic);
    HOOK(get_user_stats, "GetISteamUserStats");
    HOOK(get_game_server_stats, "GetISteamGameServerStats");
    HOOK(get_apps, "GetISteamApps");
    HOOK(get_networking, "GetISteamNetworking");
    HOOK(get_remote_storage, "GetISteamRemoteStorage");
    HOOK(get_screenshots, "GetISteamScreenshots");
    HOOK(get_http, "GetISteamHTTP");
    HOOK(get_controller, "GetISteamController");
    HOOK(get_ugc, "GetISteamUGC");
    HOOK(get_music, "GetISteamMusic");
    HOOK(get_html_surface, "GetISteamHTMLSurface");
    HOOK(get_inventory, "GetISteamInventory");
    HOOK(get_video, "GetISteamVideo");
    HOOK(get_parental_settings, "GetISteamParentalSettings");
    HOOK(get_input, "GetISteamInput");
    HOOK(get_parties, "GetISteamParties");
    HOOK(get_remote_play, "GetISteamRemotePlay");
    hook_steam_method("SteamAPI_ISteamNetworkingSockets_CreateFakeUDPPort",
                      (void*)&steam_hook_create_fake_udp_port,
                      &g_orig_create_fake_udp_port);
#undef HOOK
}

// Version-exact ISteamRemoteStorage012 (pre-v013) thiscall -> SysV wrapper.
// Dispatches through the host object's own vtable so GetQuota(int32*, int32*)
// and slot offsets match STEAMREMOTESTORAGE_INTERFACE_VERSION012.
namespace rs012 {

template <typename Ret, int Slot, typename... Args>
static Ret __attribute__((thiscall, force_align_arg_pointer))
call_slot(void* self, Args... args) {
    void* host = ((void**)self)[1];
    using Fn = Ret (*)(void*, Args...);
    Fn fn = (*(Fn**)host)[Slot];
    SteamHostGuard guard;
    return fn(host, args...);
}

static void* g_vtable[] = {
    (void*)&call_slot<bool, 0, const char*, const void*, i32>,              // FileWrite
    (void*)&call_slot<i32, 1, const char*, void*, i32>,                     // FileRead
    (void*)&call_slot<bool, 2, const char*>,                                // FileForget
    (void*)&call_slot<bool, 3, const char*>,                                // FileDelete
    (void*)&call_slot<u64, 4, const char*>,                                 // FileShare
    (void*)&call_slot<bool, 5, const char*, u32>,                           // SetSyncPlatforms
    (void*)&call_slot<u64, 6, const char*>,                                 // FileWriteStreamOpen
    (void*)&call_slot<bool, 7, u64, const void*, i32>,                      // FileWriteStreamWriteChunk
    (void*)&call_slot<bool, 8, u64>,                                        // FileWriteStreamClose
    (void*)&call_slot<bool, 9, u64>,                                        // FileWriteStreamCancel
    (void*)&call_slot<bool, 10, const char*>,                               // FileExists
    (void*)&call_slot<bool, 11, const char*>,                               // FilePersisted
    (void*)&call_slot<i32, 12, const char*>,                                // GetFileSize
    (void*)&call_slot<i64, 13, const char*>,                                // GetFileTimestamp
    (void*)&call_slot<u32, 14, const char*>,                                // GetSyncPlatforms
    (void*)&call_slot<i32, 15>,                                             // GetFileCount
    (void*)&call_slot<const char*, 16, i32, i32*>,                          // GetFileNameAndSize
    (void*)&call_slot<bool, 17, i32*, i32*>,                                // GetQuota
    (void*)&call_slot<bool, 18>,                                            // IsCloudEnabledForAccount
    (void*)&call_slot<bool, 19>,                                            // IsCloudEnabledForApp
    (void*)&call_slot<void, 20, bool>,                                      // SetCloudEnabledForApp
    (void*)&call_slot<u64, 21, u64, u32>,                                   // UGCDownload
    (void*)&call_slot<bool, 22, u64, i32*, i32*>,                           // GetUGCDownloadProgress
    (void*)&call_slot<bool, 23, u64, u32*, char**, i32*, u64*>,             // GetUGCDetails
    (void*)&call_slot<i32, 24, u64, void*, i32, u32, u32>,                  // UGCRead
    (void*)&call_slot<i32, 25>,                                             // GetCachedUGCCount
    (void*)&call_slot<u64, 26, i32>,                                        // GetCachedUGCHandle
};

static void* g_vtable_002[] = {
    (void*)&call_slot<bool, 0, const char*, const void*, i32>,              // FileWrite
    (void*)&call_slot<i32, 1, const char*>,                                 // GetFileSize
    (void*)&call_slot<i32, 2, const char*, void*, i32>,                     // FileRead
    (void*)&call_slot<bool, 3, const char*>,                                // FileExists
    (void*)&call_slot<i32, 4>,                                              // GetFileCount
    (void*)&call_slot<const char*, 5, i32, i32*>,                           // GetFileNameAndSize
    (void*)&call_slot<bool, 6, i32*, i32*>,                                 // GetQuota
    (void*)&call_slot<bool, 7>,                                             // IsCloudEnabledForAccount
    (void*)&call_slot<bool, 8>,                                             // IsCloudEnabledForApp
    (void*)&call_slot<void, 9, bool>,                                       // SetCloudEnabledForApp
};

static void* g_vtable_004[] = {
    (void*)&call_slot<bool, 0, const char*, const void*, i32>,              // FileWrite
    (void*)&call_slot<i32, 1, const char*, void*, i32>,                     // FileRead
    (void*)&call_slot<bool, 2, const char*>,                                // FileForget
    (void*)&call_slot<bool, 3, const char*>,                                // FileDelete
    (void*)&call_slot<u64, 4, const char*>,                                 // FileShare
    (void*)&call_slot<bool, 5, const char*, u32>,                           // SetSyncPlatforms
    (void*)&call_slot<bool, 6, const char*>,                                // FileExists
    (void*)&call_slot<bool, 7, const char*>,                                // FilePersisted
    (void*)&call_slot<i32, 8, const char*>,                                 // GetFileSize
    (void*)&call_slot<i64, 9, const char*>,                                 // GetFileTimestamp
    (void*)&call_slot<u32, 10, const char*>,                                // GetSyncPlatforms
    (void*)&call_slot<i32, 11>,                                             // GetFileCount
    (void*)&call_slot<const char*, 12, i32, i32*>,                          // GetFileNameAndSize
    (void*)&call_slot<bool, 13, i32*, i32*>,                                // GetQuota
    (void*)&call_slot<bool, 14>,                                            // IsCloudEnabledForAccount
    (void*)&call_slot<bool, 15>,                                            // IsCloudEnabledForApp
    (void*)&call_slot<void, 16, bool>,                                      // SetCloudEnabledForApp
    (void*)&call_slot<u64, 17, u64>,                                        // UGCDownload
    (void*)&call_slot<bool, 18, u64, u32*, char**, i32*, u64*>,             // GetUGCDetails
    (void*)&call_slot<i32, 19, u64, void*, i32>,                            // UGCRead
    (void*)&call_slot<i32, 20>,                                             // GetCachedUGCCount
    (void*)&call_slot<u64, 21, i32>,                                        // GetCachedUGCHandle
};

} // namespace rs012

namespace legacy_steam {

struct SteamIdRet {
    u64 v;
};

template <typename Ret, int Slot, typename... Args>
static Ret __attribute__((thiscall, force_align_arg_pointer))
call_slot(void* self, Args... args) {
    void* host = ((void**)self)[1];
    using Fn = Ret (*)(void*, Args...);
    Fn fn = (*(Fn**)host)[Slot];
    SteamHostGuard guard;
    return fn(host, args...);
}

template <int Slot, typename... Args>
static u64* __attribute__((thiscall, force_align_arg_pointer))
call_slot_sret(void* self, u64* out, Args... args) {
    void* host = ((void**)self)[1];
    using Fn = SteamIdRet (*)(void*, Args...);
    Fn fn = (*(Fn**)host)[Slot];
    SteamIdRet r;
    {
        SteamHostGuard guard;
        r = fn(host, args...);
    }
    if (out)
        *out = r.v;
    return out;
}

static void __attribute__((thiscall, force_align_arg_pointer))
client_set_warning_hook_noop(void* self, void* fn) {
    (void)self;
    (void)fn;
}

template <int Slot>
static void* __attribute__((thiscall, force_align_arg_pointer))
client_get_iface4(void* self, i32 user, i32 pipe, const char* version) {
    void* host = ((void**)self)[1];
    using Fn = void* (*)(void*, i32, i32, const char*);
    Fn fn = (*(Fn**)host)[Slot];
    void* raw = nullptr;
    {
        SteamHostGuard guard;
        raw = fn(host, user, pipe, version);
    }
    return wrap_versioned_interface(version, raw);
}

template <int Slot>
static void* __attribute__((thiscall, force_align_arg_pointer))
client_get_iface3(void* self, i32 pipe, const char* version) {
    void* host = ((void**)self)[1];
    using Fn = void* (*)(void*, i32, const char*);
    Fn fn = (*(Fn**)host)[Slot];
    void* raw = nullptr;
    {
        SteamHostGuard guard;
        raw = fn(host, pipe, version);
    }
    return wrap_versioned_interface(version, raw);
}

static void __attribute__((thiscall, force_align_arg_pointer))
client_noop0(void* self) {
    (void)self;
}

static void* g_client017_vtbl[] = {
    (void*)&call_slot<i32, 0>,                                              // CreateSteamPipe
    (void*)&call_slot<bool, 1, i32>,                                        // BReleaseSteamPipe
    (void*)&call_slot<i32, 2, i32>,                                         // ConnectToGlobalUser
    (void*)&call_slot<i32, 3, i32*, u32>,                                   // CreateLocalUser
    (void*)&call_slot<void, 4, i32, i32>,                                   // ReleaseUser
    (void*)&client_get_iface4<5>,                                           // GetISteamUser
    (void*)&client_get_iface4<6>,                                           // GetISteamGameServer
    (void*)&call_slot<void, 7, u32, u16>,                                   // SetLocalIPBinding
    (void*)&client_get_iface4<8>,                                           // GetISteamFriends
    (void*)&client_get_iface3<9>,                                           // GetISteamUtils
    (void*)&client_get_iface4<10>,                                          // GetISteamMatchmaking
    (void*)&client_get_iface4<11>,                                          // GetISteamMatchmakingServers
    (void*)&client_get_iface4<12>,                                          // GetISteamGenericInterface
    (void*)&client_get_iface4<13>,                                          // GetISteamUserStats
    (void*)&client_get_iface4<14>,                                          // GetISteamGameServerStats
    (void*)&client_get_iface4<15>,                                          // GetISteamApps
    (void*)&client_get_iface4<16>,                                          // GetISteamNetworking
    (void*)&client_get_iface4<17>,                                          // GetISteamRemoteStorage
    (void*)&client_get_iface4<18>,                                          // GetISteamScreenshots
    (void*)&client_noop0,                                                   // RunFrame
    (void*)&call_slot<u32, 20>,                                             // GetIPCCallCount
    (void*)&client_set_warning_hook_noop,                                   // SetWarningMessageHook
    (void*)&call_slot<bool, 22>,                                            // BShutdownIfAllPipesClosed
    (void*)&client_get_iface4<23>,                                          // GetISteamHTTP
    (void*)&client_get_iface4<24>,                                          // GetISteamUnifiedMessages
    (void*)&client_get_iface4<25>,                                          // GetISteamController
    (void*)&client_get_iface4<26>,                                          // GetISteamUGC
    (void*)&client_get_iface4<27>,                                          // GetISteamAppList
    (void*)&client_get_iface4<28>,                                          // GetISteamMusic
    (void*)&client_get_iface4<29>,                                          // GetISteamMusicRemote
    (void*)&client_get_iface4<30>,                                          // GetISteamHTMLSurface
    (void*)&client_set_warning_hook_noop,                                   // deprecated callback hook
    (void*)&client_set_warning_hook_noop,                                   // deprecated callback hook
    (void*)&client_set_warning_hook_noop,                                   // deprecated callback hook
    (void*)&client_get_iface4<34>,                                          // GetISteamInventory
    (void*)&client_get_iface4<35>,                                          // GetISteamVideo
    (void*)&client_get_iface4<36>,                                          // GetISteamParentalSettings
};

static void* g_user015_vtbl[] = {
    (void*)&call_slot<i32, 0>,                                              // GetHSteamUser
    (void*)&call_slot<bool, 1>,                                             // BLoggedOn
    (void*)&call_slot_sret<2>,                                              // GetSteamID
    (void*)&call_slot<i32, 3, void*, i32, u64, u32, u16, bool>,             // InitiateGameConnection
    (void*)&call_slot<void, 4, u32, u16>,                                   // TerminateGameConnection
    (void*)&call_slot<void, 5, u64, i32, const char*>,                      // TrackAppUsageEvent
    (void*)&call_slot<bool, 6, char*, i32>,                                 // GetUserDataFolder
    (void*)&call_slot<void, 7>,                                             // StartVoiceRecording
    (void*)&call_slot<void, 8>,                                             // StopVoiceRecording
    (void*)&call_slot<u32, 9, u32*, u32*>,                                  // GetAvailableVoice
    (void*)&call_slot<u32, 10, bool, void*, u32, u32*, bool, void*, u32, u32*>, // GetVoice
    (void*)&call_slot<u32, 11, const void*, u32, void*, u32, u32*>,         // DecompressVoice
    (void*)&call_slot<u32, 12, void*, i32, u32*>,                           // GetAuthSessionTicket
    (void*)&call_slot<u32, 13, const void*, i32, u64>,                      // BeginAuthSession
    (void*)&call_slot<void, 14, u64>,                                       // EndAuthSession
    (void*)&call_slot<void, 15, u32>,                                       // CancelAuthTicket
    (void*)&call_slot<u32, 16, u64, u32>,                                   // UserHasLicenseForApp
    (void*)&call_slot<bool, 17>,                                            // BIsBehindNAT
    (void*)&call_slot<void, 18, u64, u32, u16>,                             // AdvertiseGame
    (void*)&call_slot<u64, 19, void*, i32>,                                 // RequestEncryptedAppTicket
    (void*)&call_slot<bool, 20, void*, i32, u32*>,                          // GetEncryptedAppTicket
};

static void* g_user017_vtbl[] = {
    (void*)&call_slot<i32, 0>,                                              // GetHSteamUser
    (void*)&call_slot<bool, 1>,                                             // BLoggedOn
    (void*)&call_slot_sret<2>,                                              // GetSteamID
    (void*)&call_slot<i32, 3, void*, i32, u64, u32, u16, bool>,             // InitiateGameConnection
    (void*)&call_slot<void, 4, u32, u16>,                                   // TerminateGameConnection
    (void*)&call_slot<void, 5, u64, i32, const char*>,                      // TrackAppUsageEvent
    (void*)&call_slot<bool, 6, char*, i32>,                                 // GetUserDataFolder
    (void*)&call_slot<void, 7>,                                             // StartVoiceRecording
    (void*)&call_slot<void, 8>,                                             // StopVoiceRecording
    (void*)&call_slot<u32, 9, u32*, u32*, u32>,                             // GetAvailableVoice
    (void*)&call_slot<u32, 10, bool, void*, u32, u32*, bool, void*, u32, u32*, u32>, // GetVoice
    (void*)&call_slot<u32, 11, const void*, u32, void*, u32, u32*, u32>,    // DecompressVoice
    (void*)&call_slot<u32, 12>,                                             // GetVoiceOptimalSampleRate
    (void*)&call_slot<u32, 13, void*, i32, u32*>,                           // GetAuthSessionTicket
    (void*)&call_slot<u32, 14, const void*, i32, u64>,                      // BeginAuthSession
    (void*)&call_slot<void, 15, u64>,                                       // EndAuthSession
    (void*)&call_slot<void, 16, u32>,                                       // CancelAuthTicket
    (void*)&call_slot<u32, 17, u64, u32>,                                   // UserHasLicenseForApp
    (void*)&call_slot<bool, 18>,                                            // BIsBehindNAT
    (void*)&call_slot<void, 19, u64, u32, u16>,                             // AdvertiseGame
    (void*)&call_slot<u64, 20, void*, i32>,                                 // RequestEncryptedAppTicket
    (void*)&call_slot<bool, 21, void*, i32, u32*>,                          // GetEncryptedAppTicket
    (void*)&call_slot<i32, 22, i32, bool>,                                  // GetGameBadgeLevel
    (void*)&call_slot<i32, 23>,                                             // GetPlayerSteamLevel
};

// MSVC emits overloaded virtual methods in reverse declaration order compared
// to GCC/Itanium ABI, so the host slot indices for GetStat, SetStat,
// GetUserStat, GetGlobalStat, and GetGlobalStatHistory are swapped in pairs.
static void* g_userstats011_vtbl[] = {
    (void*)&call_slot<bool, 0>,                                             // RequestCurrentStats
    (void*)&call_slot<bool, 2, const char*, float*>,                        // MSVC[1] GetStat(float*) -> GCC[2]
    (void*)&call_slot<bool, 1, const char*, i32*>,                          // MSVC[2] GetStat(int32*) -> GCC[1]
    (void*)&call_slot<bool, 4, const char*, float>,                         // MSVC[3] SetStat(float)  -> GCC[4]
    (void*)&call_slot<bool, 3, const char*, i32>,                           // MSVC[4] SetStat(int32)  -> GCC[3]
    (void*)&call_slot<bool, 5, const char*, float, double>,                 // UpdateAvgRateStat
    (void*)&call_slot<bool, 6, const char*, bool*>,                         // GetAchievement
    (void*)&call_slot<bool, 7, const char*>,                                // SetAchievement
    (void*)&call_slot<bool, 8, const char*>,                                // ClearAchievement
    (void*)&call_slot<bool, 9, const char*, bool*, u32*>,                   // GetAchievementAndUnlockTime
    (void*)&call_slot<bool, 10>,                                            // StoreStats
    (void*)&call_slot<i32, 11, const char*>,                                // GetAchievementIcon
    (void*)&call_slot<const char*, 12, const char*, const char*>,           // GetAchievementDisplayAttribute
    (void*)&call_slot<bool, 13, const char*, u32, u32>,                     // IndicateAchievementProgress
    (void*)&call_slot<u32, 14>,                                             // GetNumAchievements
    (void*)&call_slot<const char*, 15, u32>,                                // GetAchievementName
    (void*)&call_slot<u64, 16, u64>,                                        // RequestUserStats
    (void*)&call_slot<bool, 18, u64, const char*, float*>,                  // MSVC[17] GetUserStat(float*) -> GCC[18]
    (void*)&call_slot<bool, 17, u64, const char*, i32*>,                    // MSVC[18] GetUserStat(int32*) -> GCC[17]
    (void*)&call_slot<bool, 19, u64, const char*, bool*>,                   // GetUserAchievement
    (void*)&call_slot<bool, 20, u64, const char*, bool*, u32*>,             // GetUserAchievementAndUnlockTime
    (void*)&call_slot<bool, 21, bool>,                                      // ResetAllStats
    (void*)&call_slot<u64, 22, const char*, i32, i32>,                      // FindOrCreateLeaderboard
    (void*)&call_slot<u64, 23, const char*>,                                // FindLeaderboard
    (void*)&call_slot<const char*, 24, u64>,                                // GetLeaderboardName
    (void*)&call_slot<i32, 25, u64>,                                        // GetLeaderboardEntryCount
    (void*)&call_slot<i32, 26, u64>,                                        // GetLeaderboardSortMethod
    (void*)&call_slot<i32, 27, u64>,                                        // GetLeaderboardDisplayType
    (void*)&call_slot<u64, 28, u64, i32, i32, i32>,                         // DownloadLeaderboardEntries
    (void*)&call_slot<u64, 29, u64, u64*, i32>,                             // DownloadLeaderboardEntriesForUsers
    (void*)&call_slot<bool, 30, u64, i32, void*, i32*, i32>,                // GetDownloadedLeaderboardEntry
    (void*)&call_slot<u64, 31, u64, i32, i32, const i32*, i32>,             // UploadLeaderboardScore
    (void*)&call_slot<u64, 32, u64, u64>,                                   // AttachLeaderboardUGC
    (void*)&call_slot<u64, 33>,                                             // GetNumberOfCurrentPlayers
    (void*)&call_slot<u64, 34>,                                             // RequestGlobalAchievementPercentages
    (void*)&call_slot<i32, 35, char*, u32, float*, bool*>,                  // GetMostAchievedAchievementInfo
    (void*)&call_slot<i32, 36, i32, char*, u32, float*, bool*>,             // GetNextMostAchievedAchievementInfo
    (void*)&call_slot<bool, 37, const char*, float*>,                       // GetAchievementAchievedPercent
    (void*)&call_slot<u64, 38, i32>,                                        // RequestGlobalStats
    (void*)&call_slot<bool, 40, const char*, double*>,                      // MSVC[39] GetGlobalStat(double*) -> GCC[40]
    (void*)&call_slot<bool, 39, const char*, i64*>,                         // MSVC[40] GetGlobalStat(int64*)  -> GCC[39]
    (void*)&call_slot<i32, 42, const char*, double*, u32>,                  // MSVC[41] GetGlobalStatHistory(double*) -> GCC[42]
    (void*)&call_slot<i32, 41, const char*, i64*, u32>,                     // MSVC[42] GetGlobalStatHistory(int64*)  -> GCC[41]
};

static void* g_userstats009_vtbl[] = {
    (void*)&call_slot<bool, 0>,                                             // RequestCurrentStats
    (void*)&call_slot<bool, 2, const char*, float*>,                        // MSVC[1] GetStat(float*) -> GCC[2]
    (void*)&call_slot<bool, 1, const char*, i32*>,                          // MSVC[2] GetStat(int32*) -> GCC[1]
    (void*)&call_slot<bool, 4, const char*, float>,                         // MSVC[3] SetStat(float)  -> GCC[4]
    (void*)&call_slot<bool, 3, const char*, i32>,                           // MSVC[4] SetStat(int32)  -> GCC[3]
    (void*)&call_slot<bool, 5, const char*, float, double>,                 // UpdateAvgRateStat
    (void*)&call_slot<bool, 6, const char*, bool*>,                         // GetAchievement
    (void*)&call_slot<bool, 7, const char*>,                                // SetAchievement
    (void*)&call_slot<bool, 8, const char*>,                                // ClearAchievement
    (void*)&call_slot<bool, 9, const char*, bool*, u32*>,                   // GetAchievementAndUnlockTime
    (void*)&call_slot<bool, 10>,                                            // StoreStats
    (void*)&call_slot<i32, 11, const char*>,                                // GetAchievementIcon
    (void*)&call_slot<const char*, 12, const char*, const char*>,           // GetAchievementDisplayAttribute
    (void*)&call_slot<bool, 13, const char*, u32, u32>,                     // IndicateAchievementProgress
    (void*)&call_slot<u64, 14, u64>,                                        // RequestUserStats
    (void*)&call_slot<bool, 16, u64, const char*, float*>,                  // MSVC[15] GetUserStat(float*) -> GCC[16]
    (void*)&call_slot<bool, 15, u64, const char*, i32*>,                    // MSVC[16] GetUserStat(int32*) -> GCC[15]
    (void*)&call_slot<bool, 17, u64, const char*, bool*>,                   // GetUserAchievement
    (void*)&call_slot<bool, 18, u64, const char*, bool*, u32*>,             // GetUserAchievementAndUnlockTime
    (void*)&call_slot<bool, 19, bool>,                                      // ResetAllStats
    (void*)&call_slot<u64, 20, const char*, i32, i32>,                      // FindOrCreateLeaderboard
    (void*)&call_slot<u64, 21, const char*>,                                // FindLeaderboard
    (void*)&call_slot<const char*, 22, u64>,                                // GetLeaderboardName
    (void*)&call_slot<i32, 23, u64>,                                        // GetLeaderboardEntryCount
    (void*)&call_slot<i32, 24, u64>,                                        // GetLeaderboardSortMethod
    (void*)&call_slot<i32, 25, u64>,                                        // GetLeaderboardDisplayType
    (void*)&call_slot<u64, 26, u64, i32, i32, i32>,                         // DownloadLeaderboardEntries
    (void*)&call_slot<bool, 27, u64, i32, void*, i32*, i32>,                // GetDownloadedLeaderboardEntry
    (void*)&call_slot<u64, 28, u64, i32, i32, const i32*, i32>,             // UploadLeaderboardScore
    (void*)&call_slot<u64, 29, u64, u64>,                                   // AttachLeaderboardUGC
    (void*)&call_slot<u64, 30>,                                             // GetNumberOfCurrentPlayers
};

static void* g_friends009_vtbl[] = {
    (void*)&call_slot<const char*, 0>,                                      // GetPersonaName
    (void*)&call_slot<void, 1, const char*>,                                // SetPersonaName
    (void*)&call_slot<i32, 2>,                                              // GetPersonaState
    (void*)&call_slot<i32, 3, i32>,                                         // GetFriendCount
    (void*)&call_slot_sret<4, i32, i32>,                                    // GetFriendByIndex
    (void*)&call_slot<i32, 5, u64>,                                         // GetFriendRelationship
    (void*)&call_slot<i32, 6, u64>,                                         // GetFriendPersonaState
    (void*)&call_slot<const char*, 7, u64>,                                 // GetFriendPersonaName
    (void*)&call_slot<bool, 8, u64, void*>,                                 // GetFriendGamePlayed
    (void*)&call_slot<const char*, 9, u64, i32>,                            // GetFriendPersonaNameHistory
    (void*)&call_slot<bool, 10, u64, i32>,                                  // HasFriend
    (void*)&call_slot<i32, 11>,                                             // GetClanCount
    (void*)&call_slot_sret<12, i32>,                                        // GetClanByIndex
    (void*)&call_slot<const char*, 13, u64>,                                // GetClanName
    (void*)&call_slot<const char*, 14, u64>,                                // GetClanTag
    (void*)&call_slot<i32, 15, u64>,                                        // GetFriendCountFromSource
    (void*)&call_slot_sret<16, u64, i32>,                                   // GetFriendFromSourceByIndex
    (void*)&call_slot<bool, 17, u64, u64>,                                  // IsUserInSource
    (void*)&call_slot<void, 18, u64, bool>,                                 // SetInGameVoiceSpeaking
    (void*)&call_slot<void, 19, const char*>,                               // ActivateGameOverlay
    (void*)&call_slot<void, 20, const char*, u64>,                          // ActivateGameOverlayToUser
    (void*)&call_slot<void, 21, const char*>,                               // ActivateGameOverlayToWebPage
    (void*)&call_slot<void, 22, u32>,                                       // ActivateGameOverlayToStore
    (void*)&call_slot<void, 23, u64>,                                       // SetPlayedWith
    (void*)&call_slot<void, 24, u64>,                                       // ActivateGameOverlayInviteDialog
    (void*)&call_slot<i32, 25, u64>,                                        // GetSmallFriendAvatar
    (void*)&call_slot<i32, 26, u64>,                                        // GetMediumFriendAvatar
    (void*)&call_slot<i32, 27, u64>,                                        // GetLargeFriendAvatar
    (void*)&call_slot<bool, 28, u64, bool>,                                 // RequestUserInformation
    (void*)&call_slot<u64, 29, u64>,                                        // RequestClanOfficerList
    (void*)&call_slot_sret<30, u64>,                                        // GetClanOwner
    (void*)&call_slot<i32, 31, u64>,                                        // GetClanOfficerCount
    (void*)&call_slot_sret<32, u64, i32>,                                   // GetClanOfficerByIndex
    (void*)&call_slot<u32, 33>,                                             // GetUserRestrictions
    (void*)&call_slot<bool, 34, const char*, const char*>,                  // SetRichPresence
    (void*)&call_slot<void, 35>,                                            // ClearRichPresence
    (void*)&call_slot<const char*, 36, u64, const char*>,                   // GetFriendRichPresence
    (void*)&call_slot<i32, 37, u64>,                                        // GetFriendRichPresenceKeyCount
    (void*)&call_slot<const char*, 38, u64, i32>,                           // GetFriendRichPresenceKeyByIndex
    (void*)&call_slot<bool, 39, u64, const char*>,                          // InviteUserToGame
};

static void* g_friends014_vtbl[] = {
    (void*)&call_slot<const char*, 0>,                                      // GetPersonaName
    (void*)&call_slot<u64, 1, const char*>,                                 // SetPersonaName
    (void*)&call_slot<i32, 2>,                                              // GetPersonaState
    (void*)&call_slot<i32, 3, i32>,                                         // GetFriendCount
    (void*)&call_slot_sret<4, i32, i32>,                                    // GetFriendByIndex
    (void*)&call_slot<i32, 5, u64>,                                         // GetFriendRelationship
    (void*)&call_slot<i32, 6, u64>,                                         // GetFriendPersonaState
    (void*)&call_slot<const char*, 7, u64>,                                 // GetFriendPersonaName
    (void*)&call_slot<bool, 8, u64, void*>,                                 // GetFriendGamePlayed
    (void*)&call_slot<const char*, 9, u64, i32>,                            // GetFriendPersonaNameHistory
    (void*)&call_slot<const char*, 10, u64>,                                // GetPlayerNickname
    (void*)&call_slot<bool, 11, u64, i32>,                                  // HasFriend
    (void*)&call_slot<i32, 12>,                                             // GetClanCount
    (void*)&call_slot_sret<13, i32>,                                        // GetClanByIndex
    (void*)&call_slot<const char*, 14, u64>,                                // GetClanName
    (void*)&call_slot<const char*, 15, u64>,                                // GetClanTag
    (void*)&call_slot<bool, 16, u64, i32*, i32*, i32*>,                     // GetClanActivityCounts
    (void*)&call_slot<u64, 17, u64*, i32>,                                  // DownloadClanActivityCounts
    (void*)&call_slot<i32, 18, u64>,                                        // GetFriendCountFromSource
    (void*)&call_slot_sret<19, u64, i32>,                                   // GetFriendFromSourceByIndex
    (void*)&call_slot<bool, 20, u64, u64>,                                  // IsUserInSource
    (void*)&call_slot<void, 21, u64, bool>,                                 // SetInGameVoiceSpeaking
    (void*)&call_slot<void, 22, const char*>,                               // ActivateGameOverlay
    (void*)&call_slot<void, 23, const char*, u64>,                          // ActivateGameOverlayToUser
    (void*)&call_slot<void, 24, const char*>,                               // ActivateGameOverlayToWebPage
    (void*)&call_slot<void, 25, u32, i32>,                                  // ActivateGameOverlayToStore
    (void*)&call_slot<void, 26, u64>,                                       // SetPlayedWith
    (void*)&call_slot<void, 27, u64>,                                       // ActivateGameOverlayInviteDialog
    (void*)&call_slot<i32, 28, u64>,                                        // GetSmallFriendAvatar
    (void*)&call_slot<i32, 29, u64>,                                        // GetMediumFriendAvatar
    (void*)&call_slot<i32, 30, u64>,                                        // GetLargeFriendAvatar
    (void*)&call_slot<bool, 31, u64, bool>,                                 // RequestUserInformation
    (void*)&call_slot<u64, 32, u64>,                                        // RequestClanOfficerList
    (void*)&call_slot_sret<33, u64>,                                        // GetClanOwner
    (void*)&call_slot<i32, 34, u64>,                                        // GetClanOfficerCount
    (void*)&call_slot_sret<35, u64, i32>,                                   // GetClanOfficerByIndex
    (void*)&call_slot<u32, 36>,                                             // GetUserRestrictions
    (void*)&call_slot<bool, 37, const char*, const char*>,                  // SetRichPresence
    (void*)&call_slot<void, 38>,                                            // ClearRichPresence
    (void*)&call_slot<const char*, 39, u64, const char*>,                   // GetFriendRichPresence
    (void*)&call_slot<i32, 40, u64>,                                        // GetFriendRichPresenceKeyCount
    (void*)&call_slot<const char*, 41, u64, i32>,                           // GetFriendRichPresenceKeyByIndex
    (void*)&call_slot<void, 42, u64>,                                       // RequestFriendRichPresence
    (void*)&call_slot<bool, 43, u64, const char*>,                          // InviteUserToGame
    (void*)&call_slot<i32, 44>,                                             // GetCoplayFriendCount
    (void*)&call_slot_sret<45, i32>,                                        // GetCoplayFriend
    (void*)&call_slot<i32, 46, u64>,                                        // GetFriendCoplayTime
    (void*)&call_slot<u32, 47, u64>,                                        // GetFriendCoplayGame
};

static void* g_utils006_vtbl[] = {
    (void*)&call_slot<u32, 0>,                                              // GetSecondsSinceAppActive
    (void*)&call_slot<u32, 1>,                                              // GetSecondsSinceComputerActive
    (void*)&call_slot<u32, 2>,                                              // GetConnectedUniverse
    (void*)&call_slot<u32, 3>,                                              // GetServerRealTime
    (void*)&call_slot<const char*, 4>,                                      // GetIPCountry
    (void*)&call_slot<bool, 5, i32, u32*, u32*>,                            // GetImageSize
    (void*)&call_slot<bool, 6, i32, u8*, i32>,                              // GetImageRGBA
    (void*)&call_slot<bool, 7, u32*, u16*>,                                 // GetCSERIPPort
    (void*)&call_slot<u8, 8>,                                               // GetCurrentBatteryPower
    (void*)&call_slot<u32, 9>,                                              // GetAppID
    (void*)&call_slot<void, 10, i32>,                                       // SetOverlayNotificationPosition
    (void*)&call_slot<bool, 11, u64, bool*>,                                // IsAPICallCompleted
    (void*)&call_slot<i32, 12, u64>,                                        // GetAPICallFailureReason
    (void*)&call_slot<bool, 13, u64, void*, i32, i32, bool*>,               // GetAPICallResult
    (void*)&call_slot<void, 14>,                                            // RunFrame
    (void*)&call_slot<u32, 15>,                                             // GetIPCCallCount
    (void*)&client_set_warning_hook_noop,                                   // SetWarningMessageHook
    (void*)&call_slot<bool, 17>,                                            // IsOverlayEnabled
    (void*)&call_slot<bool, 18>,                                            // BOverlayNeedsPresent
    (void*)&call_slot<u64, 19, const char*>,                                // CheckFileSignature
    (void*)&call_slot<bool, 20, i32, i32, const char*, u32>,                // ShowGamepadTextInput
    (void*)&call_slot<u32, 21>,                                             // GetEnteredGamepadTextLength
    (void*)&call_slot<bool, 22, char*, u32>,                                // GetEnteredGamepadTextInput
    (void*)&call_slot<const char*, 23>,                                     // GetSteamUILanguage
    (void*)&call_slot<bool, 24>,                                            // IsSteamRunningInVR
};

static void* g_matchmaking008_vtbl[] = {
    (void*)&call_slot<i32, 0>,                                              // GetFavoriteGameCount
    (void*)&call_slot<bool, 1, i32, u32*, u32*, u16*, u16*, u32*, u32*>,    // GetFavoriteGame
    (void*)&call_slot<i32, 2, u32, u32, u16, u16, u32, u32>,                // AddFavoriteGame
    (void*)&call_slot<bool, 3, u32, u32, u16, u16, u32>,                    // RemoveFavoriteGame
    (void*)&call_slot<u64, 4>,                                              // RequestLobbyList
    (void*)&call_slot<void, 5, const char*, const char*, i32>,              // AddRequestLobbyListStringFilter
    (void*)&call_slot<void, 6, const char*, i32, i32>,                      // AddRequestLobbyListNumericalFilter
    (void*)&call_slot<void, 7, const char*, i32>,                           // AddRequestLobbyListNearValueFilter
    (void*)&call_slot<void, 8, i32>,                                        // AddRequestLobbyListFilterSlotsAvailable
    (void*)&call_slot<void, 9, i32>,                                        // AddRequestLobbyListDistanceFilter
    (void*)&call_slot<void, 10, i32>,                                       // AddRequestLobbyListResultCountFilter
    (void*)&call_slot_sret<11, i32>,                                        // GetLobbyByIndex
    (void*)&call_slot<u64, 12, i32, i32>,                                   // CreateLobby
    (void*)&call_slot<u64, 13, u64>,                                        // JoinLobby
    (void*)&call_slot<void, 14, u64>,                                       // LeaveLobby
    (void*)&call_slot<bool, 15, u64, u64>,                                  // InviteUserToLobby
    (void*)&call_slot<i32, 16, u64>,                                        // GetNumLobbyMembers
    (void*)&call_slot_sret<17, u64, i32>,                                   // GetLobbyMemberByIndex
    (void*)&call_slot<const char*, 18, u64, const char*>,                   // GetLobbyData
    (void*)&call_slot<bool, 19, u64, const char*, const char*>,             // SetLobbyData
    (void*)&call_slot<i32, 20, u64>,                                        // GetLobbyDataCount
    (void*)&call_slot<bool, 21, u64, i32, char*, i32, char*, i32>,          // GetLobbyDataByIndex
    (void*)&call_slot<bool, 22, u64, const char*>,                          // DeleteLobbyData
    (void*)&call_slot<const char*, 23, u64, u64, const char*>,              // GetLobbyMemberData
    (void*)&call_slot<void, 24, u64, const char*, const char*>,             // SetLobbyMemberData
    (void*)&call_slot<bool, 25, u64, const void*, i32>,                     // SendLobbyChatMsg
    (void*)&call_slot<i32, 26, u64, i32, u64*, void*, i32, i32*>,           // GetLobbyChatEntry
    (void*)&call_slot<bool, 27, u64>,                                       // RequestLobbyData
    (void*)&call_slot<void, 28, u64, u32, u16, u64>,                        // SetLobbyGameServer
    (void*)&call_slot<bool, 29, u64, u32*, u16*, u64*>,                     // GetLobbyGameServer
    (void*)&call_slot<bool, 30, u64, i32>,                                  // SetLobbyMemberLimit
    (void*)&call_slot<i32, 31, u64>,                                        // GetLobbyMemberLimit
    (void*)&call_slot<bool, 32, u64, i32>,                                  // SetLobbyType
    (void*)&call_slot<bool, 33, u64, bool>,                                 // SetLobbyJoinable
    (void*)&call_slot_sret<34, u64>,                                        // GetLobbyOwner
    (void*)&call_slot<bool, 35, u64, u64>,                                  // SetLobbyOwner
};

} // namespace legacy_steam

static void* wrap_legacy_client017(void* raw_host) {
    if (!raw_host)
        return nullptr;
    g_client015_obj[0] = legacy_steam::g_client017_vtbl;
    g_client015_obj[1] = raw_host;
    LOG_DEBUG("steam: legacy Client SteamClient017 host=%p obj=%p",
              raw_host, g_client015_obj);
    return g_client015_obj;
}

#define IFACE(name) steam_iface_get(iface_by_name(name))

extern "C" {

STEAM_CALL bool SteamAPI_Init() {
    load_host();
    if (!p_Init) return false;
    SteamHostGuard guard;
    return p_Init();
}
STEAM_CALL bool SteamAPI_InitSafe() {
    load_host();
    if (!p_InitSafe) return false;
    SteamHostGuard guard;
    return p_InitSafe();
}
STEAM_CALL void SteamAPI_Shutdown() { load_host(); if (p_Shutdown) { SteamHostGuard guard; p_Shutdown(); } }
STEAM_CALL void SteamAPI_RunCallbacks() { load_host(); if (p_RunCallbacks) { SteamHostGuard guard; p_RunCallbacks(); } }
STEAM_CALL bool SteamAPI_IsSteamRunning() { load_host(); if (!p_IsSteamRunning) return false; SteamHostGuard guard; return p_IsSteamRunning(); }
STEAM_CALL bool SteamAPI_RestartAppIfNecessary(u32 appid) {
    load_host();
    if (!p_RestartAppIfNecessary) return false;
    SteamHostGuard guard;
    return p_RestartAppIfNecessary(appid);
}
STEAM_CALL const char* SteamAPI_GetSteamInstallPath() {
    load_host();
    if (!p_GetSteamInstallPath) return nullptr;
    SteamHostGuard guard;
    return p_GetSteamInstallPath();
}
STEAM_CALL void SteamAPI_ReleaseCurrentThreadMemory() {
    load_host();
    if (p_ReleaseCurrentThreadMemory) { SteamHostGuard guard; p_ReleaseCurrentThreadMemory(); }
}
STEAM_CALL int SteamAPI_GetHSteamUser() { load_host(); if (!p_GetHSteamUser) return 0; SteamHostGuard guard; return p_GetHSteamUser(); }
STEAM_CALL int SteamAPI_GetHSteamPipe() { load_host(); if (!p_GetHSteamPipe) return 0; SteamHostGuard guard; return p_GetHSteamPipe(); }
STEAM_CALL int GetHSteamUser() { return SteamAPI_GetHSteamUser(); }
STEAM_CALL int GetHSteamPipe() { return SteamAPI_GetHSteamPipe(); }

STEAM_CALL void SteamAPI_RegisterCallback(void* cb, int id) {
    load_host();
    if (!p_RegisterCallback || !cb) return;
    SteamCallbackProxy* proxy = cb_proxy_get_or_create(cb, 0);
    if (!proxy) return;
    {
        SteamHostGuard guard;
        p_RegisterCallback(proxy, id);
    }
    SteamCallbackBase* guest = (SteamCallbackBase*)cb;
    guest->flags = proxy->flags;
    guest->callback_id = proxy->callback_id;
}
STEAM_CALL void SteamAPI_UnregisterCallback(void* cb) {
    load_host();
    if (!p_UnregisterCallback || !cb) return;
    SteamCallbackProxy* proxy = cb_proxy_take(cb, 0);
    if (!proxy) return;
    {
        SteamHostGuard guard;
        p_UnregisterCallback(proxy);
    }
    SteamCallbackBase* guest = (SteamCallbackBase*)cb;
    guest->flags = proxy->flags;
    free(proxy);
}
STEAM_CALL void SteamAPI_RegisterCallResult(void* cb, u64 call) {
    load_host();
    if (!p_RegisterCallResult || !cb) return;
    SteamCallbackProxy* proxy = cb_proxy_get_or_create(cb, call);
    if (!proxy) return;
    {
        SteamHostGuard guard;
        p_RegisterCallResult(proxy, call);
    }
    SteamCallbackBase* guest = (SteamCallbackBase*)cb;
    guest->flags = proxy->flags;
    guest->callback_id = proxy->callback_id;
}
STEAM_CALL void SteamAPI_UnregisterCallResult(void* cb, u64 call) {
    load_host();
    if (!p_UnregisterCallResult || !cb) return;
    SteamCallbackProxy* proxy = cb_proxy_take(cb, call);
    if (!proxy) return;
    {
        SteamHostGuard guard;
        p_UnregisterCallResult(proxy, call);
    }
    SteamCallbackBase* guest = (SteamCallbackBase*)cb;
    guest->flags = proxy->flags;
    free(proxy);
}
STEAM_CALL void SteamAPI_SetTryCatchCallbacks(bool enabled) {
    load_host();
    if (p_SetTryCatchCallbacks) { SteamHostGuard guard; p_SetTryCatchCallbacks(enabled); }
}
STEAM_CALL void SteamAPI_WriteMiniDump(u32 code, void* info, u32 build) {
    load_host();
    if (p_WriteMiniDump) { SteamHostGuard guard; p_WriteMiniDump(code, info, build); }
}
STEAM_CALL void SteamAPI_SetMiniDumpComment(const char* msg) {
    load_host();
    if (p_SetMiniDumpComment) { SteamHostGuard guard; p_SetMiniDumpComment(msg); }
}
STEAM_CALL void SteamAPI_UseBreakpadCrashHandler(const char* version, const char* date,
                                      const char* time, bool full_dumps,
                                      void* context, void* pre_minidump) {
    load_host();
    if (p_UseBreakpadCrashHandler) {
        SteamHostGuard guard;
        p_UseBreakpadCrashHandler(version, date, time, full_dumps, context, pre_minidump);
    }
}
STEAM_CALL void SteamAPI_SetBreakpadAppID(u32 appid) {
    load_host();
    if (p_SetBreakpadAppID) { SteamHostGuard guard; p_SetBreakpadAppID(appid); }
}
STEAM_CALL void* SteamInternal_ContextInit(void* data) {
    load_host();
    if (!p_ContextInit) return nullptr;
    SteamHostGuard guard;
    return p_ContextInit(data);
}
STEAM_CALL void* SteamInternal_CreateInterface(const char* version) {
    load_host();
    if (!p_CreateInterface)
        return nullptr;
    void* raw;
    {
        SteamHostGuard guard;
        raw = p_CreateInterface(version);
    }
    return wrap_versioned_interface(version, raw);
}
STEAM_CALL void* SteamInternal_FindOrCreateUserInterface(int user, const char* version) {
    load_host();
    if (!p_FindUserInterface)
        return nullptr;
    void* raw;
    {
        SteamHostGuard guard;
        raw = p_FindUserInterface(user, version);
    }
    return wrap_versioned_interface(version, raw);
}
STEAM_CALL void* SteamInternal_FindOrCreateGameServerInterface(int user, const char* version) {
    load_host();
    if (!p_FindGameServerInterface)
        return nullptr;
    void* raw;
    {
        SteamHostGuard guard;
        raw = p_FindGameServerInterface(user, version);
    }
    return wrap_versioned_interface(version, raw);
}
STEAM_CALL bool SteamInternal_GameServer_Init(u32 ip, u16 steam_port, u16 game_port,
                                   u16 query_port, u32 mode, const char* version) {
    load_host();
    if (!p_GameServerInit) return false;
    SteamHostGuard guard;
    return p_GameServerInit(ip, steam_port, game_port, query_port, mode, version);
}
STEAM_CALL bool SteamGameServer_Init(u32 ip, u16 steam_port, u16 game_port, u16 query_port,
                          u32 mode, const char* version) {
    return SteamInternal_GameServer_Init(ip, steam_port, game_port, query_port, mode, version);
}
STEAM_CALL bool SteamGameServer_InitSafe(u32 ip, u16 steam_port, u16 game_port, u16 query_port,
                              u32 mode, const char* version) {
    load_host();
    if (!p_GameServerInitSafe) return false;
    SteamHostGuard guard;
    return p_GameServerInitSafe(ip, steam_port, game_port, query_port, mode, version);
}
STEAM_CALL void SteamGameServer_Shutdown() { load_host(); if (p_GameServerShutdown) { SteamHostGuard guard; p_GameServerShutdown(); } }
STEAM_CALL void SteamGameServer_RunCallbacks() { load_host(); if (p_GameServerRunCallbacks) { SteamHostGuard guard; p_GameServerRunCallbacks(); } }
STEAM_CALL int SteamGameServer_GetHSteamUser() { load_host(); if (!p_GameServerGetHSteamUser) return 0; SteamHostGuard guard; return p_GameServerGetHSteamUser(); }
STEAM_CALL int SteamGameServer_GetHSteamPipe() { load_host(); if (!p_GameServerGetHSteamPipe) return 0; SteamHostGuard guard; return p_GameServerGetHSteamPipe(); }
STEAM_CALL bool SteamGameServer_BSecure() { load_host(); if (!p_GameServerBSecure) return false; SteamHostGuard guard; return p_GameServerBSecure(); }
STEAM_CALL u64 SteamGameServer_GetSteamID() { load_host(); if (!p_GameServerGetSteamID) return 0; SteamHostGuard guard; return p_GameServerGetSteamID(); }

STEAM_CALL void Steam_RunCallbacks(u32 pipe) { (void)pipe; SteamAPI_RunCallbacks(); }
STEAM_CALL int Steam_GetHSteamUserCurrent() { return SteamAPI_GetHSteamUser(); }
STEAM_CALL void Steam_RegisterInterfaceFuncs(void* funcs) { (void)funcs; }

STEAM_CALL void* SteamApps() { return IFACE("Apps"); }
STEAM_CALL void* SteamUser() {
    load_host();
    if (g_host && g_user_iface_version > 0 && g_user_iface_version <= 22) {
        void* host_iface = nullptr;
        if (p_HostSteamUser) {
            SteamHostGuard guard;
            host_iface = p_HostSteamUser();
        }
        if (host_iface) {
            g_user017_obj[0] = (g_user_iface_version <= 15)
                ? (void*)legacy_steam::g_user015_vtbl
                : (void*)legacy_steam::g_user017_vtbl;
            g_user017_obj[1] = host_iface;
            return g_user017_obj;
        }
    }
    return IFACE("User");
}
STEAM_CALL void* SteamFriends() {
    load_host();
    if (g_host && g_friends_iface_version > 0 && g_friends_iface_version <= 14) {
        void* host_iface = nullptr;
        if (p_HostSteamFriends) {
            SteamHostGuard guard;
            host_iface = p_HostSteamFriends();
        }
        if (host_iface) {
            g_friends014_obj[0] = (g_friends_iface_version <= 9)
                ? (void*)legacy_steam::g_friends009_vtbl
                : (void*)legacy_steam::g_friends014_vtbl;
            g_friends014_obj[1] = host_iface;
            return g_friends014_obj;
        }
    }
    return IFACE("Friends");
}
STEAM_CALL void* SteamNetworking() { return IFACE("Networking"); }
STEAM_CALL void* SteamMatchmaking() {
    load_host();
    if (g_host && g_matchmaking_iface_version > 0 && g_matchmaking_iface_version <= 8) {
        void* host_iface = nullptr;
        if (p_HostSteamMatchmaking) {
            SteamHostGuard guard;
            host_iface = p_HostSteamMatchmaking();
        }
        if (host_iface) {
            g_matchmaking008_obj[0] = legacy_steam::g_matchmaking008_vtbl;
            g_matchmaking008_obj[1] = host_iface;
            return g_matchmaking008_obj;
        }
    }
    return IFACE("Matchmaking");
}
STEAM_CALL void* SteamUtils() {
    load_host();
    if (g_host && g_utils_iface_version > 0 && g_utils_iface_version <= 6) {
        void* host_iface = nullptr;
        if (p_HostSteamUtils) {
            SteamHostGuard guard;
            host_iface = p_HostSteamUtils();
        }
        if (host_iface) {
            g_utils006_obj[0] = legacy_steam::g_utils006_vtbl;
            g_utils006_obj[1] = host_iface;
            return g_utils006_obj;
        }
    }
    return IFACE("Utils");
}
STEAM_CALL void* SteamScreenshots() { return IFACE("Screenshots"); }
STEAM_CALL void* SteamHTTP() { return IFACE("HTTP"); }
STEAM_CALL void* SteamRemoteStorage() {
    load_host();
    if (g_host && g_rs_iface_version > 0 && g_rs_iface_version <= 12) {
        void* host_iface = nullptr;
        if (p_HostSteamRemoteStorage) {
            SteamHostGuard guard;
            host_iface = p_HostSteamRemoteStorage();
        }
        if (!host_iface && p_FindUserInterface && p_GetHSteamUser) {
            char ver[64];
            snprintf(ver, sizeof(ver), "STEAMREMOTESTORAGE_INTERFACE_VERSION%03d",
                     g_rs_iface_version);
            SteamHostGuard guard;
            host_iface = p_FindUserInterface(p_GetHSteamUser(), ver);
        }
        if (host_iface) {
            if (g_rs_iface_version <= 2)
                g_rs012_obj[0] = (void*)rs012::g_vtable_002;
            else if (g_rs_iface_version <= 6)
                g_rs012_obj[0] = (void*)rs012::g_vtable_004;
            else
                g_rs012_obj[0] = (void*)rs012::g_vtable;
            g_rs012_obj[1] = host_iface;
            return g_rs012_obj;
        }
    }
    return IFACE("RemoteStorage");
}
STEAM_CALL void* SteamUGC() { return IFACE("UGC"); }
STEAM_CALL void* SteamController() { return IFACE("Controller"); }
STEAM_CALL void* SteamAppList() { return IFACE("AppList"); }
STEAM_CALL void* SteamHTMLSurface() { return IFACE("HTMLSurface"); }
STEAM_CALL void* SteamMusic() { return IFACE("Music"); }
STEAM_CALL void* SteamMusicRemote() { return IFACE("MusicRemote"); }
STEAM_CALL void* SteamVideo() { return IFACE("Video"); }
STEAM_CALL void* SteamInventory() { return IFACE("Inventory"); }
STEAM_CALL void* SteamUserStats() {
    load_host();
    if (g_host && g_userstats_iface_version > 0 && g_userstats_iface_version <= 12) {
        void* host_iface = nullptr;
        if (p_HostSteamUserStats) {
            SteamHostGuard guard;
            host_iface = p_HostSteamUserStats();
        }
        if (host_iface) {
            g_userstats011_obj[0] = (g_userstats_iface_version <= 10)
                ? (void*)legacy_steam::g_userstats009_vtbl
                : (void*)legacy_steam::g_userstats011_vtbl;
            g_userstats011_obj[1] = host_iface;
            return g_userstats011_obj;
        }
    }
    return IFACE("UserStats");
}
STEAM_CALL void* SteamClient() {
    load_host();
    if (g_host && g_client_iface_version > 0 && g_client_iface_version <= 17 &&
        p_CreateInterface) {
        void* host_iface = nullptr;
        {
            SteamHostGuard guard;
            host_iface = p_CreateInterface("SteamClient017");
        }
        if (host_iface)
            return wrap_legacy_client017(host_iface);
    }
    return IFACE("Client");
}
STEAM_CALL void* SteamMatchmakingServers() { return IFACE("MatchmakingServers"); }
STEAM_CALL void* SteamGameServer() { return IFACE("GameServer"); }
STEAM_CALL void* SteamGameServerNetworking() { return IFACE("GameServerNetworking"); }
STEAM_CALL void* SteamMasterServerUpdater() { return IFACE("MasterServerUpdater"); }
STEAM_CALL void* SteamGameServerUtils() { return IFACE("GameServerUtils"); }
STEAM_CALL void* SteamGameServerStats() { return IFACE("GameServerStats"); }
STEAM_CALL void* SteamGameServerHTTP() { return IFACE("GameServerHTTP"); }

} // extern "C"

static const ModuleExport g_steam_exports[] = {
    {"SteamAPI_Init", 0, (void*)&SteamAPI_Init, nullptr},
    {"SteamAPI_InitSafe", 0, (void*)&SteamAPI_InitSafe, nullptr},
    {"SteamAPI_Shutdown", 0, (void*)&SteamAPI_Shutdown, nullptr},
    {"SteamAPI_RunCallbacks", 0, (void*)&SteamAPI_RunCallbacks, nullptr},
    {"SteamAPI_IsSteamRunning", 0, (void*)&SteamAPI_IsSteamRunning, nullptr},
    {"SteamAPI_RestartAppIfNecessary", 0, (void*)&SteamAPI_RestartAppIfNecessary, nullptr},
    {"SteamAPI_GetSteamInstallPath", 0, (void*)&SteamAPI_GetSteamInstallPath, nullptr},
    {"SteamAPI_ReleaseCurrentThreadMemory", 0, (void*)&SteamAPI_ReleaseCurrentThreadMemory, nullptr},
    {"SteamAPI_GetHSteamUser", 0, (void*)&SteamAPI_GetHSteamUser, nullptr},
    {"SteamAPI_GetHSteamPipe", 0, (void*)&SteamAPI_GetHSteamPipe, nullptr},
    {"GetHSteamUser", 0, (void*)&GetHSteamUser, nullptr},
    {"GetHSteamPipe", 0, (void*)&GetHSteamPipe, nullptr},
    {"SteamAPI_RegisterCallback", 0, (void*)&SteamAPI_RegisterCallback, nullptr},
    {"SteamAPI_UnregisterCallback", 0, (void*)&SteamAPI_UnregisterCallback, nullptr},
    {"SteamAPI_RegisterCallResult", 0, (void*)&SteamAPI_RegisterCallResult, nullptr},
    {"SteamAPI_UnregisterCallResult", 0, (void*)&SteamAPI_UnregisterCallResult, nullptr},
    {"SteamAPI_SetTryCatchCallbacks", 0, (void*)&SteamAPI_SetTryCatchCallbacks, nullptr},
    {"SteamAPI_WriteMiniDump", 0, (void*)&SteamAPI_WriteMiniDump, nullptr},
    {"SteamAPI_SetMiniDumpComment", 0, (void*)&SteamAPI_SetMiniDumpComment, nullptr},
    {"SteamAPI_UseBreakpadCrashHandler", 0, (void*)&SteamAPI_UseBreakpadCrashHandler, nullptr},
    {"SteamAPI_SetBreakpadAppID", 0, (void*)&SteamAPI_SetBreakpadAppID, nullptr},
    {"SteamInternal_ContextInit", 0, (void*)&SteamInternal_ContextInit, nullptr},
    {"SteamInternal_CreateInterface", 0, (void*)&SteamInternal_CreateInterface, nullptr},
    {"SteamInternal_FindOrCreateUserInterface", 0, (void*)&SteamInternal_FindOrCreateUserInterface, nullptr},
    {"SteamInternal_FindOrCreateGameServerInterface", 0, (void*)&SteamInternal_FindOrCreateGameServerInterface, nullptr},
    {"SteamInternal_GameServer_Init", 0, (void*)&SteamInternal_GameServer_Init, nullptr},
    {"SteamGameServer_Init", 0, (void*)&SteamGameServer_Init, nullptr},
    {"SteamGameServer_InitSafe", 0, (void*)&SteamGameServer_InitSafe, nullptr},
    {"SteamGameServer_Shutdown", 0, (void*)&SteamGameServer_Shutdown, nullptr},
    {"SteamGameServer_RunCallbacks", 0, (void*)&SteamGameServer_RunCallbacks, nullptr},
    {"SteamGameServer_GetHSteamUser", 0, (void*)&SteamGameServer_GetHSteamUser, nullptr},
    {"SteamGameServer_GetHSteamPipe", 0, (void*)&SteamGameServer_GetHSteamPipe, nullptr},
    {"SteamGameServer_BSecure", 0, (void*)&SteamGameServer_BSecure, nullptr},
    {"SteamGameServer_GetSteamID", 0, (void*)&SteamGameServer_GetSteamID, nullptr},
    {"Steam_RunCallbacks", 0, (void*)&Steam_RunCallbacks, nullptr},
    {"Steam_GetHSteamUserCurrent", 0, (void*)&Steam_GetHSteamUserCurrent, nullptr},
    {"Steam_RegisterInterfaceFuncs", 0, (void*)&Steam_RegisterInterfaceFuncs, nullptr},
    {"SteamApps", 0, (void*)&SteamApps, nullptr},
    {"SteamUser", 0, (void*)&SteamUser, nullptr},
    {"SteamFriends", 0, (void*)&SteamFriends, nullptr},
    {"SteamNetworking", 0, (void*)&SteamNetworking, nullptr},
    {"SteamMatchmaking", 0, (void*)&SteamMatchmaking, nullptr},
    {"SteamUtils", 0, (void*)&SteamUtils, nullptr},
    {"SteamScreenshots", 0, (void*)&SteamScreenshots, nullptr},
    {"SteamHTTP", 0, (void*)&SteamHTTP, nullptr},
    {"SteamRemoteStorage", 0, (void*)&SteamRemoteStorage, nullptr},
    {"SteamUGC", 0, (void*)&SteamUGC, nullptr},
    {"SteamController", 0, (void*)&SteamController, nullptr},
    {"SteamAppList", 0, (void*)&SteamAppList, nullptr},
    {"SteamHTMLSurface", 0, (void*)&SteamHTMLSurface, nullptr},
    {"SteamMusic", 0, (void*)&SteamMusic, nullptr},
    {"SteamMusicRemote", 0, (void*)&SteamMusicRemote, nullptr},
    {"SteamVideo", 0, (void*)&SteamVideo, nullptr},
    {"SteamInventory", 0, (void*)&SteamInventory, nullptr},
    {"SteamUserStats", 0, (void*)&SteamUserStats, nullptr},
    {"SteamClient", 0, (void*)&SteamClient, nullptr},
    {"SteamMatchmakingServers", 0, (void*)&SteamMatchmakingServers, nullptr},
    {"SteamGameServer", 0, (void*)&SteamGameServer, nullptr},
    {"SteamGameServerNetworking", 0, (void*)&SteamGameServerNetworking, nullptr},
    {"SteamMasterServerUpdater", 0, (void*)&SteamMasterServerUpdater, nullptr},
    {"SteamGameServerUtils", 0, (void*)&SteamGameServerUtils, nullptr},
    {"SteamGameServerStats", 0, (void*)&SteamGameServerStats, nullptr},
    {"SteamGameServerHTTP", 0, (void*)&SteamGameServerHTTP, nullptr},
};

void steam_api_init(const char* exe_dir) {
    if (exe_dir && *exe_dir) {
        strncpy(g_exe_dir, exe_dir, sizeof(g_exe_dir) - 1);
        g_exe_dir[sizeof(g_exe_dir) - 1] = 0;
    }
    Module* m = module_register_builtin("steam_api.dll", g_steam_exports,
                                        (u32)ARRAY_SIZE(g_steam_exports), 0, nullptr);
    if (!m)
        return;
    for (u32 i = 0; i < g_steam_flat_export_count; i++)
        module_add_export(m, g_steam_flat_exports[i].name, g_steam_flat_exports[i].fn);
    for (u32 i = 0; i < g_steam_accessor_export_count; i++)
        module_add_export(m, g_steam_accessor_exports[i].name, g_steam_accessor_exports[i].fn);
    for (u32 i = 0; i < g_steam_method_sym_count; i++)
        *g_steam_method_syms[i].slot = (void*)&steam_missing;
    LOG_INFO("steam: registered steam_api.dll bridge");
}
