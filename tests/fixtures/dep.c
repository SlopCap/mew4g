#include <windows.h>

// Give the fixture a static TLS directory so unloading has to retire its
// index and per-thread block.
static DWORD tls_index;
static char tls_template[4] = {1, 2, 3, 4};
const IMAGE_TLS_DIRECTORY32 _tls_used = {
    (DWORD)tls_template, (DWORD)(tls_template + sizeof(tls_template)),
    (DWORD)&tls_index, 0, 0, 0
};

// One character per notification: A = thread attach, D = thread detach,
// P = process detach.
static void append_log(const char* what) {
    HANDLE f = CreateFileA("C:\\dll.log", FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, 0);
    if (f == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    WriteFile(f, what, (DWORD)lstrlenA(what), &written, 0);
    CloseHandle(f);
}

__declspec(dllexport) int __cdecl dep_value(void) {
    return 7;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst;
    (void)reserved;
    if (reason == DLL_THREAD_ATTACH) {
        append_log("A");
    } else if (reason == DLL_THREAD_DETACH) {
        append_log("D");
    } else if (reason == DLL_PROCESS_DETACH) {
        append_log("P");
        // Also leave a marker the host can read before the module is unmapped.
        HANDLE f = CreateFileA("C:\\detach.txt", GENERIC_WRITE, FILE_SHARE_READ, 0,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(f, "dep detached\n", 13, &written, 0);
            CloseHandle(f);
        }
    }
    return TRUE;
}
