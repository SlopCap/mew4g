// steam_api.dll -> libsteam_api.so bridge.
//
// The guest is Win32/x86 (MSVC thiscall for interface vtables, cdecl for the
// flat API).  libsteam_api.so is a Linux/i386 SysV library.  Generated
// assembly thunks translate between the two, while the wrapper objects carry
// the real host interface pointer next to a guest-callable vtable.

#include "config.h"
#include "win32/steam_bridge.h"
#include "generated/steam_bridge_generated.h"
#include "core/log.h"
#include "core/symtab.h"
#include "module/module.h"
#include "vfs/vfs.h"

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

} // namespace

extern "C" unsigned long long steam_missing() {
    return 0;
}

extern "C" void* steam_iface_get(u32 index);

static void try_load(const char* path) {
    if (g_host || !path || !*path)
        return;
    g_host = dlopen(path, RTLD_NOW | RTLD_LOCAL);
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

    auto sym = [](const char* name) { return dlsym(g_host, name); };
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
#undef LOAD

    for (u32 i = 0; i < g_steam_method_sym_count; i++) {
        void* fn = sym(g_steam_method_syms[i].name);
        *g_steam_method_syms[i].slot = fn ? fn : (void*)&steam_missing;
    }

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
        host_iface = ((AccessorFn)*iface.accessor_slot)();
    }

    if (!host_iface && !*iface.accessor_slot &&
        p_CreateInterface && !strcasecmp(iface.name, "Client")) {
        char ver[64];
        for (int v = 30; v >= 1 && !host_iface; v--) {
            snprintf(ver, sizeof(ver), "SteamClient%03d", v);
            host_iface = p_CreateInterface(ver);
        }
    }
    if (!host_iface && !*iface.accessor_slot &&
        p_FindUserInterface && p_GetHSteamUser) {
        char ver[128];
        for (int v = 30; v >= 1 && !host_iface; v--) {
            snprintf(ver, sizeof(ver), "STEAM%s_INTERFACE_VERSION%03d", iface.name, v);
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

#define IFACE(name) steam_iface_get(iface_by_name(name))

extern "C" {

STEAM_CALL bool SteamAPI_Init() {
    load_host();
    return p_Init ? p_Init() : false;
}
STEAM_CALL bool SteamAPI_InitSafe() {
    load_host();
    return p_InitSafe ? p_InitSafe() : false;
}
STEAM_CALL void SteamAPI_Shutdown() { load_host(); if (p_Shutdown) p_Shutdown(); }
STEAM_CALL void SteamAPI_RunCallbacks() { load_host(); if (p_RunCallbacks) p_RunCallbacks(); }
STEAM_CALL bool SteamAPI_IsSteamRunning() { load_host(); return p_IsSteamRunning ? p_IsSteamRunning() : false; }
STEAM_CALL bool SteamAPI_RestartAppIfNecessary(u32 appid) {
    load_host();
    return p_RestartAppIfNecessary ? p_RestartAppIfNecessary(appid) : false;
}
STEAM_CALL const char* SteamAPI_GetSteamInstallPath() {
    load_host();
    return p_GetSteamInstallPath ? p_GetSteamInstallPath() : nullptr;
}
STEAM_CALL void SteamAPI_ReleaseCurrentThreadMemory() {
    load_host();
    if (p_ReleaseCurrentThreadMemory) p_ReleaseCurrentThreadMemory();
}
STEAM_CALL int SteamAPI_GetHSteamUser() { load_host(); return p_GetHSteamUser ? p_GetHSteamUser() : 0; }
STEAM_CALL int SteamAPI_GetHSteamPipe() { load_host(); return p_GetHSteamPipe ? p_GetHSteamPipe() : 0; }
STEAM_CALL int GetHSteamUser() { return SteamAPI_GetHSteamUser(); }
STEAM_CALL int GetHSteamPipe() { return SteamAPI_GetHSteamPipe(); }

STEAM_CALL void SteamAPI_RegisterCallback(void* cb, int id) {
    load_host();
    if (p_RegisterCallback) p_RegisterCallback(cb, id);
}
STEAM_CALL void SteamAPI_UnregisterCallback(void* cb) {
    load_host();
    if (p_UnregisterCallback) p_UnregisterCallback(cb);
}
STEAM_CALL void SteamAPI_RegisterCallResult(void* cb, u64 call) {
    load_host();
    if (p_RegisterCallResult) p_RegisterCallResult(cb, call);
}
STEAM_CALL void SteamAPI_UnregisterCallResult(void* cb, u64 call) {
    load_host();
    if (p_UnregisterCallResult) p_UnregisterCallResult(cb, call);
}
STEAM_CALL void SteamAPI_SetTryCatchCallbacks(bool enabled) {
    load_host();
    if (p_SetTryCatchCallbacks) p_SetTryCatchCallbacks(enabled);
}
STEAM_CALL void SteamAPI_WriteMiniDump(u32 code, void* info, u32 build) {
    load_host();
    if (p_WriteMiniDump) p_WriteMiniDump(code, info, build);
}
STEAM_CALL void SteamAPI_SetMiniDumpComment(const char* msg) {
    load_host();
    if (p_SetMiniDumpComment) p_SetMiniDumpComment(msg);
}
STEAM_CALL void SteamAPI_UseBreakpadCrashHandler(const char* version, const char* date,
                                      const char* time, bool full_dumps,
                                      void* context, void* pre_minidump) {
    load_host();
    if (p_UseBreakpadCrashHandler)
        p_UseBreakpadCrashHandler(version, date, time, full_dumps, context, pre_minidump);
}
STEAM_CALL void SteamAPI_SetBreakpadAppID(u32 appid) {
    load_host();
    if (p_SetBreakpadAppID) p_SetBreakpadAppID(appid);
}
STEAM_CALL void* SteamInternal_ContextInit(void* data) {
    load_host();
    return p_ContextInit ? p_ContextInit(data) : nullptr;
}
STEAM_CALL void* SteamInternal_CreateInterface(const char* version) {
    load_host();
    if (!p_CreateInterface)
        return nullptr;
    return wrap_host_interface(iface_index_for_version(version), p_CreateInterface(version));
}
STEAM_CALL void* SteamInternal_FindOrCreateUserInterface(int user, const char* version) {
    load_host();
    if (!p_FindUserInterface)
        return nullptr;
    return wrap_host_interface(iface_index_for_version(version),
                               p_FindUserInterface(user, version));
}
STEAM_CALL void* SteamInternal_FindOrCreateGameServerInterface(int user, const char* version) {
    load_host();
    if (!p_FindGameServerInterface)
        return nullptr;
    return wrap_host_interface(iface_index_for_version(version),
                               p_FindGameServerInterface(user, version));
}
STEAM_CALL bool SteamInternal_GameServer_Init(u32 ip, u16 steam_port, u16 game_port,
                                   u16 query_port, u32 mode, const char* version) {
    load_host();
    return p_GameServerInit
        ? p_GameServerInit(ip, steam_port, game_port, query_port, mode, version)
        : false;
}
STEAM_CALL bool SteamGameServer_Init(u32 ip, u16 steam_port, u16 game_port, u16 query_port,
                          u32 mode, const char* version) {
    return SteamInternal_GameServer_Init(ip, steam_port, game_port, query_port, mode, version);
}
STEAM_CALL bool SteamGameServer_InitSafe(u32 ip, u16 steam_port, u16 game_port, u16 query_port,
                              u32 mode, const char* version) {
    load_host();
    return p_GameServerInitSafe
        ? p_GameServerInitSafe(ip, steam_port, game_port, query_port, mode, version) : false;
}
STEAM_CALL void SteamGameServer_Shutdown() { load_host(); if (p_GameServerShutdown) p_GameServerShutdown(); }
STEAM_CALL void SteamGameServer_RunCallbacks() { load_host(); if (p_GameServerRunCallbacks) p_GameServerRunCallbacks(); }
STEAM_CALL int SteamGameServer_GetHSteamUser() { load_host(); return p_GameServerGetHSteamUser ? p_GameServerGetHSteamUser() : 0; }
STEAM_CALL int SteamGameServer_GetHSteamPipe() { load_host(); return p_GameServerGetHSteamPipe ? p_GameServerGetHSteamPipe() : 0; }
STEAM_CALL bool SteamGameServer_BSecure() { load_host(); return p_GameServerBSecure ? p_GameServerBSecure() : false; }
STEAM_CALL u64 SteamGameServer_GetSteamID() { load_host(); return p_GameServerGetSteamID ? p_GameServerGetSteamID() : 0; }

STEAM_CALL void Steam_RunCallbacks(u32 pipe) { (void)pipe; SteamAPI_RunCallbacks(); }
STEAM_CALL int Steam_GetHSteamUserCurrent() { return SteamAPI_GetHSteamUser(); }
STEAM_CALL void Steam_RegisterInterfaceFuncs(void* funcs) { (void)funcs; }

STEAM_CALL void* SteamApps() { return IFACE("Apps"); }
STEAM_CALL void* SteamUser() { return IFACE("User"); }
STEAM_CALL void* SteamFriends() { return IFACE("Friends"); }
STEAM_CALL void* SteamNetworking() { return IFACE("Networking"); }
STEAM_CALL void* SteamMatchmaking() { return IFACE("Matchmaking"); }
STEAM_CALL void* SteamUtils() { return IFACE("Utils"); }
STEAM_CALL void* SteamScreenshots() { return IFACE("Screenshots"); }
STEAM_CALL void* SteamHTTP() { return IFACE("HTTP"); }
STEAM_CALL void* SteamRemoteStorage() { return IFACE("RemoteStorage"); }
STEAM_CALL void* SteamUGC() { return IFACE("UGC"); }
STEAM_CALL void* SteamController() { return IFACE("Controller"); }
STEAM_CALL void* SteamAppList() { return IFACE("AppList"); }
STEAM_CALL void* SteamHTMLSurface() { return IFACE("HTMLSurface"); }
STEAM_CALL void* SteamMusic() { return IFACE("Music"); }
STEAM_CALL void* SteamMusicRemote() { return IFACE("MusicRemote"); }
STEAM_CALL void* SteamVideo() { return IFACE("Video"); }
STEAM_CALL void* SteamInventory() { return IFACE("Inventory"); }
STEAM_CALL void* SteamUserStats() { return IFACE("UserStats"); }
STEAM_CALL void* SteamClient() { return IFACE("Client"); }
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
