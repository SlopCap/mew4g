#include <windows.h>
static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}
void entry(void) {
    HMODULE steam = LoadLibraryA("steam_api.dll");
    if (!steam) { out("steam load failed\n"); ExitProcess(1); }
    const char* names[] = {
        "SteamAPI_Init",
        "SteamAPI_Shutdown",
        "SteamAPI_RunCallbacks",
        "SteamAPI_GetHSteamUser",
        "SteamInternal_CreateInterface",
        "SteamInternal_FindOrCreateUserInterface",
        "SteamApps",
        "SteamUser",
        "SteamUtils",
        "SteamAPI_SteamApps_v008",
        "SteamAPI_ISteamApps_BIsSubscribed",
        "SteamAPI_ISteamUser_GetSteamID",
        0
    };
    for (int i = 0; names[i]; i++) {
        if (!GetProcAddress(steam, names[i])) {
            out("steam export missing\n");
            ExitProcess(2);
        }
    }
    out("steam ok\n");
    ExitProcess(0);
}
