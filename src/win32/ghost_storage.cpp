// Local replacement for GOG Galaxy's GhostRemoteStorage.
//
// Just Cause 2 stores its savegames through GHOST_API.DLL, not through plain
// CreateFile: CSaveManager::GetSaveMetaData opens every slot with
// GhostRemoteStorage::FileExists/GetFileSize, and loading/writing a save goes
// through the same interface. The DLL the game ships detects that no Galaxy
// client is running and falls back to an inert implementation whose
// GetFileSize always returns 1 and whose WriteFile does nothing. The game then
// treats every save as empty: Continue is unavailable, saves never get written
// and the files on disk are left half-updated.
//
// The interface is small (thiscall methods, `this` holds the vtable pointer as
// its first field). Implement it against the VFS so the game's saves live in
// the same drive_c tree as everything else.
//
//   +0x00 write(name, data, length)   -> bool
//   +0x04 get_size(name)              -> u32 (0 on failure)
//   +0x08 read(name, buffer, length)  -> u32 bytes read
//   +0x0c exists(name)                -> bool
//   +0x18 get_space(u32*, u32*)       -> bool

#include "win32/ghost_storage.h"
#include "config.h"

#ifdef MEW4G_NO_GALAXY

// The ghost_api.dll shim is disabled at build time (MEW4G_ENABLE_GALAXY=OFF):
// let the loader bind GHOST_API.DLL's own GhostRemoteStorage instead.
void* ghost_remote_storage_fn(void) {
    return nullptr;
}
void ghost_api_register_builtin(void) {}

#else // !MEW4G_NO_GALAXY

#include "core/common.h"
#include "core/log.h"
#include "module/module.h"
#include "vfs/vfs.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace {

struct GhostStorage {
    void** vtable;
};

// The game passes guest paths such as
// "C:/users/user/Documents/My Games/Just Cause 2/Saves\\JustCause2Save00.sav".
static bool host_path(const char* name, char* host, usize cap) {
    return name && *name && vfs_resolve(name, host, cap, true);
}

static i32 MEW4GTHIS ghost_write(void*, const char* name, const void* data, u32 len) {
    if (len && !data)
        return 0;
    char host[1024];
    if (!host_path(name, host, sizeof(host)))
        return 0;
    int fd = open(host, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return 0;
    const u8* p = (const u8*)data;
    u32 off = 0;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return 0;
        }
        if (n == 0)
            break;
        off += (u32)n;
    }
    close(fd);
    return off == len ? 1 : 0;
}

static u32 MEW4GTHIS ghost_get_size(void*, const char* name) {
    char host[1024];
    if (!host_path(name, host, sizeof(host)))
        return 0;
    struct stat st;
    if (stat(host, &st) != 0 || st.st_size < 0)
        return 0;
    return (u32)st.st_size;
}

static u32 MEW4GTHIS ghost_read(void*, const char* name, void* buffer, u32 len) {
    if (len && !buffer)
        return 0;
    char host[1024];
    if (!host_path(name, host, sizeof(host)))
        return 0;
    int fd = open(host, O_RDONLY);
    if (fd < 0)
        return 0;
    u8* p = (u8*)buffer;
    u32 got = 0;
    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (n == 0)
            break;
        got += (u32)n;
    }
    close(fd);
    return got;
}

static i32 MEW4GTHIS ghost_exists(void*, const char* name) {
    char host[1024];
    if (!host_path(name, host, sizeof(host)))
        return 0;
    struct stat st;
    return stat(host, &st) == 0 ? 1 : 0;
}

// Same signature as SteamAPI_WriteMiniDump: the game's crash handler passes the
// exception code, an EXCEPTION_POINTERS pointer and the build id. mew4g has no
// crash-dump writer, so record the event and return.
static void MEW4GCDECL ghost_write_minidump(u32 code, void* info, u32 build) {
    LOG_WARN("ghost_api: WriteMiniDump code=0x%08x info=%p build=%u (no dump written)",
             code, info, build);
}

// Matches SteamAPI_SetMiniDumpComment: store the comment for the next dump.
static void MEW4GCDECL ghost_set_minidump_comment(const char* msg) {
    LOG_WARN("ghost_api: SetMiniDumpComment: %s", msg ? msg : "(null)");
}

// Matches SteamAPI_Shutdown: no arguments. Return 1 in case the caller uses a
// bool result.
static i32 MEW4GCDECL ghost_shutdown(void) {
    LOG_INFO("ghost_api: Shutdown");
    return 1;
}

// Matches SteamAPI_RegisterCallback: (callback, callback_id). No Galaxy client
// exists to deliver callbacks, so accept the registration and drop it.
static void MEW4GCDECL ghost_register_callback(void* callback, i32 callback_id) {
    LOG_DEBUG("ghost_api: RegisterCallback callback=%p id=%d (ignored)", callback,
              callback_id);
}

// Matches SteamAPI_RunCallbacks: no arguments, no work because no callback is
// registered.
static void MEW4GCDECL ghost_run_callbacks(void) {
}

static i32 MEW4GTHIS ghost_get_space(void*, u32* free_bytes, u32* total_bytes) {
    if (free_bytes)
        *free_bytes = 0x3fffffffu;
    if (total_bytes)
        *total_bytes = 0x7fffffffu;
    return 1;
}

static i32 MEW4GTHIS ghost_delete(void*, const char* name) {
    char host[1024];
    if (!host_path(name, host, sizeof(host)))
        return 0;
    return unlink(host) == 0 ? 1 : 0;
}

// Fallback slots must pop the same number of argument bytes their __thiscall
// caller pushed; returning from a zero-argument stub would leave %esp
// unbalanced. File operations in this interface take a name plus optionally a
// buffer and length.
static i32 MEW4GTHIS ghost_stub_1(void*, const char*) {
    return 0;
}

static i32 MEW4GTHIS ghost_stub_3(void*, const char*, void*, u32) {
    return 0;
}

void* g_ghost_vtable[32] = {};
GhostStorage g_ghost_storage = {g_ghost_vtable};

struct GhostVtableInit {
    GhostVtableInit() {
        for (u32 i = 0; i < ARRAY_SIZE(g_ghost_vtable); i++)
            g_ghost_vtable[i] = (void*)&ghost_stub_3;
        g_ghost_vtable[0] = (void*)&ghost_write;
        g_ghost_vtable[1] = (void*)&ghost_get_size;
        g_ghost_vtable[2] = (void*)&ghost_read;
        g_ghost_vtable[3] = (void*)&ghost_exists;
        g_ghost_vtable[4] = (void*)&ghost_delete;
        g_ghost_vtable[5] = (void*)&ghost_stub_1;
        g_ghost_vtable[6] = (void*)&ghost_get_space;
    }
};
GhostVtableInit g_ghost_vtable_init;

// --- Steamworks-style interface objects -----------------------------------
//
// Just Cause 2's GOG wrapper is a renamed copy of the old Steamworks flat API
// (Steam* -> Ghost*). Its interface vtables follow the Steamworks SDK version
// the game was built against: SteamApps003, SteamUtils004, SteamClient008,
// SteamFriends005, SteamUserStats006 and SteamUser013. The game only calls a
// few slots; the rest return neutral values so the layout stays consistent.

struct GhostIface {
    void** vtable;
};

// Generic thiscall stub. The argument list must match the slot so that the
// callee-cleanup return (`ret N`) restores %esp exactly like the real method.
template <typename Ret, typename... Args>
static Ret MEW4GTHIS ghost_iface_default(void*, Args...) {
    return Ret();
}

// Hidden return pointer form (CSteamID and other class returns): the caller
// pushes the destination pointer after the explicit arguments.
template <typename... Args>
static void* MEW4GTHIS ghost_iface_sret(void*, void* out, Args...) {
    if (out)
        *(u64*)out = 0;
    return out;
}

// --- GhostApps = ISteamApps003 --------------------------------------------
static i32 MEW4GTHIS ghost_apps_subscribed(void*) {
    return 1;
}

static i32 MEW4GTHIS ghost_apps_subscribed_app(void*, u32) {
    return 1;
}

static i32 MEW4GTHIS ghost_apps_dlc_installed(void*, u32) {
    return 1;
}

static const char* MEW4GTHIS ghost_apps_language(void*) {
    return "english";
}

void* g_ghost_apps_vtable[] = {
    (void*)&ghost_apps_subscribed,                   // BIsSubscribed
    (void*)&ghost_iface_default<i32>,                // BIsLowViolence
    (void*)&ghost_iface_default<i32>,                // BIsCybercafe
    (void*)&ghost_iface_default<i32>,                // BIsVACBanned
    (void*)&ghost_apps_language,                     // GetCurrentGameLanguage
    (void*)&ghost_apps_language,                     // GetAvailableGameLanguages
    (void*)&ghost_apps_subscribed_app,               // BIsSubscribedApp
    (void*)&ghost_apps_dlc_installed,                // BIsDlcInstalled
};
GhostIface g_ghost_apps = {g_ghost_apps_vtable};

// --- GhostUtils = ISteamUtils004 ------------------------------------------
static u32 MEW4GTHIS ghost_utils_server_time(void*) {
    return (u32)time(nullptr);
}

static const char* MEW4GTHIS ghost_utils_country(void*) {
    return "us";
}

static u8 MEW4GTHIS ghost_utils_battery(void*) {
    return 255; // on AC power
}

static u32 MEW4GTHIS ghost_utils_app_id(void*) {
    return 8190; // Just Cause 2
}

static i32 MEW4GTHIS ghost_utils_overlay_enabled(void*) {
    return 0;
}

void* g_ghost_utils_vtable[] = {
    (void*)&ghost_iface_default<u32>,                              // GetSecondsSinceAppActive
    (void*)&ghost_iface_default<u32>,                              // GetSecondsSinceComputerActive
    (void*)&ghost_iface_default<u32>,                              // GetConnectedUniverse
    (void*)&ghost_utils_server_time,                               // GetServerRealTime
    (void*)&ghost_utils_country,                                   // GetIPCountry
    (void*)&ghost_iface_default<i32, i32, u32*, u32*>,             // GetImageSize
    (void*)&ghost_iface_default<i32, i32, u8*, i32>,               // GetImageRGBA
    (void*)&ghost_iface_default<i32, u32*, u16*>,                  // GetCSERIPPort
    (void*)&ghost_utils_battery,                                   // GetCurrentBatteryPower
    (void*)&ghost_utils_app_id,                                    // GetAppID
    (void*)&ghost_iface_default<void, i32>,                        // SetOverlayNotificationPosition
    (void*)&ghost_iface_default<i32, u64, i32*>,                   // IsAPICallCompleted
    (void*)&ghost_iface_default<i32, u64>,                         // GetAPICallFailureReason
    (void*)&ghost_iface_default<i32, u64, void*, i32, i32, i32*>,  // GetAPICallResult
    (void*)&ghost_iface_default<void>,                             // RunFrame
    (void*)&ghost_iface_default<u32>,                              // GetIPCCallCount
    (void*)&ghost_iface_default<void, void*>,                      // SetWarningMessageHook
    (void*)&ghost_utils_overlay_enabled,                           // IsOverlayEnabled
};
GhostIface g_ghost_utils = {g_ghost_utils_vtable};

// --- GhostClient = ISteamClient008 ----------------------------------------
void* g_ghost_client_vtable[] = {
    (void*)&ghost_iface_default<i32>,                                     // CreateSteamPipe
    (void*)&ghost_iface_default<i32, i32>,                                // BReleaseSteamPipe
    (void*)&ghost_iface_default<i32, i32>,                                // ConnectToGlobalUser
    (void*)&ghost_iface_default<i32, i32*, i32>,                          // CreateLocalUser
    (void*)&ghost_iface_default<void, i32, i32>,                          // ReleaseUser
    (void*)&ghost_iface_default<void*, i32, i32, const char*>,            // GetISteamUser
    (void*)&ghost_iface_default<void*, i32, i32, const char*>,            // GetISteamGameServer
    (void*)&ghost_iface_default<void, u32, u32>,                          // SetLocalIPBinding
    (void*)&ghost_iface_default<void*, i32, i32, const char*>,            // GetISteamFriends
    (void*)&ghost_iface_default<void*, i32, const char*>,                 // GetISteamUtils
    (void*)&ghost_iface_default<void*, i32, i32, const char*>,            // GetISteamMatchmaking
    (void*)&ghost_iface_default<void*, i32, i32, const char*>,            // GetISteamMasterServerUpdater
    (void*)&ghost_iface_default<void*, i32, i32, const char*>,            // GetISteamMatchmakingServers
    (void*)&ghost_iface_default<void*, i32, i32, const char*>,            // GetISteamGenericInterface
    (void*)&ghost_iface_default<void*, i32, i32, const char*>,            // GetISteamUserStats
    (void*)&ghost_iface_default<void*, i32, i32, const char*>,            // GetISteamApps
    (void*)&ghost_iface_default<void*, i32, i32, const char*>,            // GetISteamNetworking
    (void*)&ghost_iface_default<void*, i32, i32, const char*>,            // GetISteamRemoteStorage
    (void*)&ghost_iface_default<void>,                                    // RunFrame
    (void*)&ghost_iface_default<u32>,                                     // GetIPCCallCount
    (void*)&ghost_iface_default<void, void*>,                             // SetWarningMessageHook
};
GhostIface g_ghost_client = {g_ghost_client_vtable};

// --- GhostFriends = SteamFriends005 ---------------------------------------
static void MEW4GTHIS ghost_friends_activate_store(void*, u32) {
}

void* g_ghost_friends_vtable[] = {
    (void*)&ghost_iface_default<const char*>,                 // GetPersonaName
    (void*)&ghost_iface_default<void, const char*>,           // SetPersonaName
    (void*)&ghost_iface_default<i32>,                         // GetPersonaState
    (void*)&ghost_iface_default<i32, i32>,                    // GetFriendCount
    (void*)&ghost_iface_sret<i32, i32>,                       // GetFriendByIndex
    (void*)&ghost_iface_default<i32, u64>,                    // GetFriendRelationship
    (void*)&ghost_iface_default<i32, u64>,                    // GetFriendPersonaState
    (void*)&ghost_iface_default<const char*, u64>,            // GetFriendPersonaName
    (void*)&ghost_iface_default<i32, u64, i32>,               // GetFriendAvatar
    (void*)&ghost_iface_default<i32, u64, void*>,             // GetFriendGamePlayed
    (void*)&ghost_iface_default<const char*, u64, i32>,       // GetFriendPersonaNameHistory
    (void*)&ghost_iface_default<i32, u64, i32>,               // HasFriend
    (void*)&ghost_iface_default<i32>,                         // GetClanCount
    (void*)&ghost_iface_sret<i32>,                            // GetClanByIndex
    (void*)&ghost_iface_default<const char*, u64>,            // GetClanName
    (void*)&ghost_iface_default<i32, u64>,                    // GetFriendCountFromSource
    (void*)&ghost_iface_sret<u64, i32>,                       // GetFriendFromSourceByIndex
    (void*)&ghost_iface_default<i32, u64, u64>,               // IsUserInSource
    (void*)&ghost_iface_default<void, u64, i32>,              // SetInGameVoiceSpeaking
    (void*)&ghost_iface_default<void, const char*>,           // ActivateGameOverlay
    (void*)&ghost_iface_default<void, const char*, u64>,      // ActivateGameOverlayToUser
    (void*)&ghost_iface_default<void, const char*>,           // ActivateGameOverlayToWebPage
    (void*)&ghost_friends_activate_store,                     // ActivateGameOverlayToStore
    (void*)&ghost_iface_default<void, u64>,                   // SetPlayedWith
};
GhostIface g_ghost_friends = {g_ghost_friends_vtable};

// --- GhostUserStats = ISteamUserStats006 ----------------------------------
static i32 MEW4GTHIS ghost_stats_request_current(void*) {
    // Report no stats so the game skips waiting for a UserStatsReceived
    // callback that this offline shim will never deliver.
    return 0;
}

static i32 MEW4GTHIS ghost_stats_get_achievement(void*, const char*, u8* achieved) {
    if (achieved)
        *achieved = 0;
    return 1;
}

static i32 MEW4GTHIS ghost_stats_set_achievement(void*, const char*) {
    return 1;
}

static i32 MEW4GTHIS ghost_stats_store(void*) {
    return 1;
}

void* g_ghost_userstats_vtable[] = {
    (void*)&ghost_stats_request_current,                                 // RequestCurrentStats
    (void*)&ghost_iface_default<i32, const char*, i32*>,                 // GetStat(int32)
    (void*)&ghost_iface_default<i32, const char*, i32*>,                 // GetStat(float)
    (void*)&ghost_iface_default<i32, const char*, i32>,                  // SetStat(int32)
    (void*)&ghost_iface_default<i32, const char*, float>,                // SetStat(float)
    (void*)&ghost_iface_default<i32, const char*, float, double>,        // UpdateAvgRateStat
    (void*)&ghost_stats_get_achievement,                                 // GetAchievement
    (void*)&ghost_stats_set_achievement,                                 // SetAchievement
    (void*)&ghost_iface_default<i32, const char*>,                       // ClearAchievement
    (void*)&ghost_stats_store,                                           // StoreStats
    (void*)&ghost_iface_default<i32, const char*>,                       // GetAchievementIcon
    (void*)&ghost_iface_default<const char*, const char*, const char*>,  // GetAchievementDisplayAttribute
    (void*)&ghost_iface_default<i32, const char*, u32, u32>,             // IndicateAchievementProgress
    (void*)&ghost_iface_default<u64, u64>,                               // RequestUserStats
    (void*)&ghost_iface_default<i32, u64, const char*, i32*>,            // GetUserStat(int32)
    (void*)&ghost_iface_default<i32, u64, const char*, i32*>,            // GetUserStat(float)
    (void*)&ghost_iface_default<i32, u64, const char*, u8*>,             // GetUserAchievement
    (void*)&ghost_iface_default<i32, i32>,                               // ResetAllStats
    (void*)&ghost_iface_default<u64, const char*, i32, i32>,             // FindOrCreateLeaderboard
    (void*)&ghost_iface_default<u64, const char*>,                       // FindLeaderboard
    (void*)&ghost_iface_default<const char*, u64>,                       // GetLeaderboardName
    (void*)&ghost_iface_default<i32, u64>,                               // GetLeaderboardEntryCount
    (void*)&ghost_iface_default<i32, u64>,                               // GetLeaderboardSortMethod
    (void*)&ghost_iface_default<i32, u64>,                               // GetLeaderboardDisplayType
    (void*)&ghost_iface_default<u64, u64, i32, i32, i32>,                // DownloadLeaderboardEntries
    (void*)&ghost_iface_default<i32, u64, i32, void*, i32*, i32>,        // GetDownloadedLeaderboardEntry
    (void*)&ghost_iface_default<u64, u64, i32, i32, const i32*, i32>,    // UploadLeaderboardScore
    (void*)&ghost_iface_default<u64>,                                    // GetNumberOfCurrentPlayers
};
GhostIface g_ghost_userstats = {g_ghost_userstats_vtable};

// --- GhostUser = ISteamUser013 --------------------------------------------
static i32 MEW4GTHIS ghost_user_logged_on(void*) {
    return 0; // offline profile
}

void* g_ghost_user_vtable[] = {
    (void*)&ghost_iface_default<i32>,                                         // GetHSteamUser
    (void*)&ghost_user_logged_on,                                             // BLoggedOn
    (void*)&ghost_iface_sret<>,                                               // GetSteamID
    (void*)&ghost_iface_default<i32, void*, i32, u64, u32, u32, i32>,         // InitiateGameConnection
    (void*)&ghost_iface_default<void, u32, u32>,                              // TerminateGameConnection
    (void*)&ghost_iface_default<void, u64, i32, const char*>,                 // TrackAppUsageEvent
    (void*)&ghost_iface_default<i32, char*, i32>,                             // GetUserDataFolder
    (void*)&ghost_iface_default<void>,                                        // StartVoiceRecording
    (void*)&ghost_iface_default<void>,                                        // StopVoiceRecording
    (void*)&ghost_iface_default<i32, u32*, u32*>,                             // GetAvailableVoice
    (void*)&ghost_iface_default<i32, i32, void*, u32, u32*, i32, void*, u32, u32*>, // GetVoice
    (void*)&ghost_iface_default<i32, const void*, u32, void*, u32, u32*>,      // DecompressVoice
    (void*)&ghost_iface_default<u32, void*, i32, u32*>,                       // GetAuthSessionTicket
    (void*)&ghost_iface_default<i32, const void*, i32, u64>,                  // BeginAuthSession
    (void*)&ghost_iface_default<void, u64>,                                   // EndAuthSession
    (void*)&ghost_iface_default<void, u32>,                                   // CancelAuthTicket
    (void*)&ghost_iface_default<i32, u64, u32>,                               // UserHasLicenseForApp
};
GhostIface g_ghost_user = {g_ghost_user_vtable};

} // namespace

extern "C" void* MEW4GCDECL mew4g_ghost_remote_storage(void) {
    return &g_ghost_storage;
}

extern "C" void* MEW4GCDECL mew4g_ghost_apps(void) {
    return &g_ghost_apps;
}

extern "C" void* MEW4GCDECL mew4g_ghost_utils(void) {
    return &g_ghost_utils;
}

extern "C" void* MEW4GCDECL mew4g_ghost_client(void) {
    return &g_ghost_client;
}

extern "C" void* MEW4GCDECL mew4g_ghost_friends(void) {
    return &g_ghost_friends;
}

extern "C" void* MEW4GCDECL mew4g_ghost_userstats(void) {
    return &g_ghost_userstats;
}

extern "C" void* MEW4GCDECL mew4g_ghost_user(void) {
    return &g_ghost_user;
}

static i32 MEW4GCDECL ghost_api_init(void) {
    LOG_INFO("ghost_api: Init (offline)");
    return 1;
}

static i32 MEW4GCDECL ghost_api_restart_app_if_necessary(u32 app_id) {
    LOG_INFO("ghost_api: RestartAppIfNecessary app=%u (no restart)", app_id);
    return 0;
}

static void MEW4GCDECL ghost_unregister_callback(void* callback) {
    LOG_DEBUG("ghost_api: UnregisterCallback callback=%p (ignored)", callback);
}

void* ghost_remote_storage_fn(void) {
    return (void*)&mew4g_ghost_remote_storage;
}

static const ModuleExport g_ghost_api_exports[] = {
    {"GhostRemoteStorage", 0, (void*)&mew4g_ghost_remote_storage, nullptr},
    {"GhostAPI_WriteMiniDump", 0, (void*)&ghost_write_minidump, nullptr},
    {"GhostAPI_SetMiniDumpComment", 0, (void*)&ghost_set_minidump_comment, nullptr},
    {"GhostAPI_Shutdown", 0, (void*)&ghost_shutdown, nullptr},
    {"GhostAPI_RegisterCallback", 0, (void*)&ghost_register_callback, nullptr},
    {"GhostAPI_RunCallbacks", 0, (void*)&ghost_run_callbacks, nullptr},
    {"GhostApps", 0, (void*)&mew4g_ghost_apps, nullptr},
    {"GhostUtils", 0, (void*)&mew4g_ghost_utils, nullptr},
    {"GhostClient", 0, (void*)&mew4g_ghost_client, nullptr},
    {"GhostAPI_Init", 0, (void*)&ghost_api_init, nullptr},
    {"GhostFriends", 0, (void*)&mew4g_ghost_friends, nullptr},
    {"GhostUserStats", 0, (void*)&mew4g_ghost_userstats, nullptr},
    {"GhostUser", 0, (void*)&mew4g_ghost_user, nullptr},
    {"GhostAPI_RestartAppIfNecessary", 0, (void*)&ghost_api_restart_app_if_necessary, nullptr},
    {"GhostAPI_UnregisterCallback", 0, (void*)&ghost_unregister_callback, nullptr},
};

void ghost_api_register_builtin(void) {
    if (module_find("ghost_api.dll"))
        return;
    module_register_builtin("ghost_api.dll", g_ghost_api_exports,
                            (u32)ARRAY_SIZE(g_ghost_api_exports), 0, nullptr);
}

#endif // MEW4G_NO_GALAXY
