// Universal GOG Galaxy SDK wrapper.
//
// Galaxy.dll is an optional client integration: it connects to the GOG Galaxy
// desktop client over IPC and throws when that client is absent. Under mew4g
// its IPC/crypto/SEH path aborts the process before the game can fall back to
// offline mode. Rather than shimming each game (or ghost_api), shadow the SDK
// itself and present a consistent "Galaxy unavailable" API: Init succeeds, all
// services are inert, and the game runs its offline path.
//
// The exported names are the exact C++ mangled names from Galaxy.dll so both
// ghost_api.dll and games that link the SDK directly resolve against this
// module. Free functions use __cdecl (the `YA` mangling), so a no-argument
// implementation is safe even for calls with parameters.
//
// DLC is the one place the wrapper is deliberately positive rather than inert:
// IApps::IsDlcInstalled reports every DLC as installed, so titles enable the
// content they ship instead of looking for a GOG client manifest.

#include "win32/galaxy_api.h"
#include "config.h"

#ifdef MEW4G_NO_GALAXY

// galaxy.dll is disabled at build time (MEW4G_ENABLE_GALAXY=OFF): do not
// register a builtin, so games resolve their own galaxy.dll or fail to load.
void galaxy_api_init(void) {}

#else // !MEW4G_NO_GALAXY

#include "win32/win32.h"
#include "module/module.h"

namespace {

struct GalaxyObject {
    void** vtable;
};

// IApps as Galaxy.dll declares it (SDK 1.131, the version GOG ships):
//
//   0  ~IApps()
//   1  bool IsDlcInstalled(ProductID)
//   2  const char *GetCurrentGameLanguage(ProductID)
//   3  void GetCurrentGameLanguageCopy(char *buffer, uint32_t length, ProductID)
//
// ProductID is a uint64_t, so those slots are entered with eight bytes of
// argument and thiscall pops exactly as many bytes as the declaration below
// names on return.
using ProductID = u64;

void MEW4GTHIS apps_dtor(void*, u32 flags) {
    (void)flags;
}

// Every DLC is reported as installed. Galaxy.dll answers this by looking for
// the DLC's minimanifest next to the game; without the client there is no such
// file, so every DLC would read as missing and titles would disable the
// content they ship. The content itself comes from the game's own files.
i32 MEW4GTHIS apps_is_dlc_installed(void*, ProductID product_id) {
    (void)product_id;
    return 1;
}

// IApps::GetLanguage(listener) reports the client UI language. Most games
// treat an empty string as "not localised yet", so return a neutral value.
const char* MEW4GTHIS apps_language(void*, void*) {
    return "english";
}

// Older IApps exposes the language getter in slot 2 with two arguments and
// returns the language name directly (the real Galaxy.dll falls back to
// "english" when the client is unavailable).
const char* MEW4GTHIS apps_language2(void*, void*, void*) {
    return "english";
}

void MEW4GTHIS apps_language_copy(void*, char* buffer, u32 length, ProductID product_id) {
    (void)product_id;
    if (buffer && length) {
        strncpy(buffer, "english", length - 1);
        buffer[length - 1] = 0;
    }
}

// IApps slots 5 and 6: GetCurrentGameLanguageCode(ProductID) and
// GetCurrentGameLanguageCodeCopy(char*, uint32_t, ProductID). Each fallback
// stub must name the same arguments as the SDK method so __thiscall restores
// %esp correctly.
const char* MEW4GTHIS apps_language_code(void*, ProductID) {
    return "en";
}

void MEW4GTHIS apps_language_code_copy(void*, char* buffer, u32 length, ProductID product_id) {
    (void)product_id;
    if (buffer && length) {
        strncpy(buffer, "en", length - 1);
        buffer[length - 1] = 0;
    }
}

// Slots beyond the IApps interface are never reached by a correct caller, but
// they still pop a full four-argument frame rather than leaving the caller's
// arguments on the stack.
i32 MEW4GTHIS apps_unimplemented(void*, u32, u32, u32, u32) {
    return 0;
}

void* g_apps_vtable[64];
GalaxyObject g_apps = {g_apps_vtable};

struct GalaxyVtableInit {
    GalaxyVtableInit() {
        for (u32 i = 0; i < 64; i++)
            g_apps_vtable[i] = (void*)&apps_unimplemented;
        g_apps_vtable[0] = (void*)&apps_dtor;
        g_apps_vtable[1] = (void*)&apps_is_dlc_installed;
        g_apps_vtable[2] = (void*)&apps_language2;
        g_apps_vtable[3] = (void*)&apps_language_copy;
        g_apps_vtable[4] = (void*)&apps_language;
        g_apps_vtable[5] = (void*)&apps_language_code;
        g_apps_vtable[6] = (void*)&apps_language_code_copy;
    }
};
GalaxyVtableInit g_galaxy_vtable_init;

void MEW4GCDECL api_init(const void*) {
}

void MEW4GCDECL api_init_game_server(const void*) {
}

void MEW4GCDECL api_shutdown() {
}

void MEW4GCDECL api_shutdown_game_server() {
}

void MEW4GCDECL api_process_data() {
}

void MEW4GCDECL api_process_game_server_data() {
}

void* MEW4GCDECL api_apps() {
    return &g_apps;
}

// --- IUser -----------------------------------------------------------------
//
// Older Galaxy SDK releases put a virtual destructor first, then SignedIn
// and GetGalaxyID. Call of Juarez: Gunslinger calls slot 6 (SignInGalaxy) with
// two arguments and does not check the returned interface for NULL, so the
// getter must return a real object with the matching thiscall arity.

struct GalaxyUser {
    void** vtable;
};

void MEW4GTHIS user_dtor(void*, u32 flags) {
    (void)flags;
}
i32 MEW4GTHIS user_signed_in(void*) {
    return 0;
}
// GalaxyID is a non-POD C++ class wrapping uint64_t, so MSVC returns it via a
// hidden sret pointer (ret 4).
void* MEW4GTHIS user_galaxy_id(void*, u64* sret) {
    if (sret)
        *sret = 0;
    return sret;
}
void MEW4GTHIS user_signin_credentials(void*, const char*, const char*, void*) {
}
void MEW4GTHIS user_signin_token(void*, const char*, void*) {
}
void MEW4GTHIS user_signin_launcher(void*, void*) {
}
void MEW4GTHIS user_signin_galaxy(void*, u32 require_online, void* listener) {
    (void)require_online;
    (void)listener;
}
void MEW4GTHIS user_signout(void*) {
}
void MEW4GTHIS user_request_data(void*, u64, void*) {
}
i32 MEW4GTHIS user_data_available(void*, u64) {
    return 0;
}
const char* MEW4GTHIS user_get_data(void*, const char*, u64) {
    return "";
}
void MEW4GTHIS user_get_data_copy(void*, const char*, char* buffer, u32 length, u64) {
    if (buffer && length)
        buffer[0] = 0;
}
void MEW4GTHIS user_set_data(void*, const char*, const char*, void*) {
}
u32 MEW4GTHIS user_data_count(void*, u64) {
    return 0;
}
i32 MEW4GTHIS user_data_by_index(void*, u32, char*, u32, char*, u32, u64) {
    return 0;
}
void MEW4GTHIS user_delete_data(void*, const char*, void*) {
}
i32 MEW4GTHIS user_logged_on(void*) {
    return 0;
}

// Fallback stubs for the remaining IUser methods. A __thiscall stub that pops
// the wrong number of argument bytes corrupts %esp, so every slot gets a stub
// whose declared parameter list matches the SDK method at that slot.
i32 MEW4GTHIS user_unimpl_0(void*) {
    return 0;
}
i32 MEW4GTHIS user_unimpl_2(void*, u32, u32) {
    return 0;
}
i32 MEW4GTHIS user_unimpl_3(void*, u32, u32, u32) {
    return 0;
}

void* g_user_vtable[64];
GalaxyUser g_user = {g_user_vtable};

struct GalaxyUserVtableInit {
    GalaxyUserVtableInit() {
        for (u32 i = 0; i < 64; i++)
            g_user_vtable[i] = (void*)&user_unimpl_2;
        g_user_vtable[0] = (void*)&user_dtor;
        g_user_vtable[1] = (void*)&user_signed_in;
        g_user_vtable[2] = (void*)&user_galaxy_id;
        g_user_vtable[3] = (void*)&user_signin_credentials;
        g_user_vtable[4] = (void*)&user_signin_token;
        g_user_vtable[5] = (void*)&user_signin_launcher;
        g_user_vtable[6] = (void*)&user_signin_galaxy;
        g_user_vtable[7] = (void*)&user_signout;
        g_user_vtable[8] = (void*)&user_request_data;
        g_user_vtable[9] = (void*)&user_data_available;
        g_user_vtable[10] = (void*)&user_get_data;
        g_user_vtable[11] = (void*)&user_get_data_copy;
        g_user_vtable[12] = (void*)&user_set_data;
        g_user_vtable[13] = (void*)&user_data_count;
        g_user_vtable[14] = (void*)&user_data_by_index;
        g_user_vtable[15] = (void*)&user_delete_data;
        g_user_vtable[16] = (void*)&user_logged_on;
        // Methods present in later SDK revisions but not implemented here.
        g_user_vtable[17] = (void*)&user_unimpl_3; // RequestEncryptedAppTicket
        g_user_vtable[18] = (void*)&user_unimpl_3; // GetEncryptedAppTicket
        g_user_vtable[19] = (void*)&user_unimpl_0; // GetSessionID
        g_user_vtable[20] = (void*)&user_unimpl_0; // GetAccessToken
        g_user_vtable[21] = (void*)&user_unimpl_2; // GetAccessTokenCopy
        g_user_vtable[22] = (void*)&user_unimpl_0; // GetRefreshToken
        g_user_vtable[23] = (void*)&user_unimpl_2; // GetRefreshTokenCopy
        g_user_vtable[24] = (void*)&user_unimpl_0; // GetIDToken
        g_user_vtable[25] = (void*)&user_unimpl_2; // GetIDTokenCopy
        g_user_vtable[26] = (void*)&user_unimpl_2; // ReportInvalidAccessToken
    }
};
GalaxyUserVtableInit g_galaxy_user_init;

void* MEW4GCDECL api_null() {
    return nullptr;
}

void* MEW4GCDECL api_user() {
    return &g_user;
}

void MEW4GCDECL api_load() {
}

} // namespace

static const ModuleExport g_galaxy_exports[] = {
    {"?Apps@api@galaxy@@YAPAVIApps@12@XZ", 0, (void*)&api_apps, nullptr},
    {"?Chat@api@galaxy@@YAPAVIChat@12@XZ", 0, (void*)&api_null, nullptr},
    {"?CustomNetworking@api@galaxy@@YAPAVICustomNetworking@12@XZ", 0,
     (void*)&api_null, nullptr},
    {"?Friends@api@galaxy@@YAPAVIFriends@12@XZ", 0, (void*)&api_null, nullptr},
    {"?GameServerListenerRegistrar@api@galaxy@@YAPAVIListenerRegistrar@12@XZ", 0,
     (void*)&api_null, nullptr},
    {"?GameServerLogger@api@galaxy@@YAPAVILogger@12@XZ", 0, (void*)&api_null, nullptr},
    {"?GameServerMatchmaking@api@galaxy@@YAPAVIMatchmaking@12@XZ", 0,
     (void*)&api_null, nullptr},
    {"?GameServerNetworking@api@galaxy@@YAPAVINetworking@12@XZ", 0,
     (void*)&api_null, nullptr},
    {"?GameServerTelemetry@api@galaxy@@YAPAVITelemetry@12@XZ", 0,
     (void*)&api_null, nullptr},
    {"?GameServerUser@api@galaxy@@YAPAVIUser@12@XZ", 0, (void*)&api_null, nullptr},
    {"?GameServerUtils@api@galaxy@@YAPAVIUtils@12@XZ", 0, (void*)&api_null, nullptr},
    {"?GetError@api@galaxy@@YAPBVIError@12@XZ", 0, (void*)&api_null, nullptr},
    {"?Init@api@galaxy@@YAXABUInitOptions@12@@Z", 0, (void*)&api_init, nullptr},
    {"?InitGameServer@api@galaxy@@YAXABUInitOptions@12@@Z", 0,
     (void*)&api_init_game_server, nullptr},
    {"?ListenerRegistrar@api@galaxy@@YAPAVIListenerRegistrar@12@XZ", 0,
     (void*)&api_null, nullptr},
    {"?Logger@api@galaxy@@YAPAVILogger@12@XZ", 0, (void*)&api_null, nullptr},
    {"?Matchmaking@api@galaxy@@YAPAVIMatchmaking@12@XZ", 0, (void*)&api_null, nullptr},
    {"?Networking@api@galaxy@@YAPAVINetworking@12@XZ", 0, (void*)&api_null, nullptr},
    {"?ProcessData@api@galaxy@@YAXXZ", 0, (void*)&api_process_data, nullptr},
    {"?ProcessGameServerData@api@galaxy@@YAXXZ", 0,
     (void*)&api_process_game_server_data, nullptr},
    {"?Shutdown@api@galaxy@@YAXXZ", 0, (void*)&api_shutdown, nullptr},
    {"?ShutdownGameServer@api@galaxy@@YAXXZ", 0, (void*)&api_shutdown_game_server, nullptr},
    {"?Stats@api@galaxy@@YAPAVIStats@12@XZ", 0, (void*)&api_null, nullptr},
    {"?Storage@api@galaxy@@YAPAVIStorage@12@XZ", 0, (void*)&api_null, nullptr},
    {"?Telemetry@api@galaxy@@YAPAVITelemetry@12@XZ", 0, (void*)&api_null, nullptr},
    {"?User@api@galaxy@@YAPAVIUser@12@XZ", 0, (void*)&api_user, nullptr},
    {"?Utils@api@galaxy@@YAPAVIUtils@12@XZ", 0, (void*)&api_null, nullptr},
    {"load", 0, (void*)&api_load, nullptr},
};

void galaxy_api_init(void) {
    module_register_builtin("galaxy.dll", g_galaxy_exports,
                            (u32)ARRAY_SIZE(g_galaxy_exports), 0, nullptr);
}

#endif // MEW4G_NO_GALAXY
