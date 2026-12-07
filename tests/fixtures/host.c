#include <windows.h>

typedef int(__cdecl* AddFn)(int, int);
typedef int(__cdecl* UserFn)(void);

static HANDLE tls_ready, tls_release;
static DWORD tls_test_slot;

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static void fail(const char* s, DWORD code) {
    out(s);
    out("\n");
    ExitProcess(code);
}

// True when `path` exists and starts with `want`.
static int file_starts_with(const char* path, const char* want) {
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, 0,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, 0);
    if (f == INVALID_HANDLE_VALUE)
        return 0;
    char buf[64];
    DWORD got = 0;
    int ok = ReadFile(f, buf, sizeof(buf) - 1, &got, 0);
    CloseHandle(f);
    if (!ok)
        return 0;
    int len = lstrlenA(want);
    if ((int)got < len)
        return 0;
    buf[len] = 0;
    return lstrcmpA(buf, want) == 0;
}

static DWORD WINAPI short_worker(void* unused) {
    (void)unused;
    return 0;
}

static DWORD WINAPI tls_worker(void* unused) {
    (void)unused;
    SetEvent(tls_ready);
    if (WaitForSingleObject(tls_release, 5000) != WAIT_OBJECT_0)
        return 1;
    return TlsGetValue(tls_test_slot) ? 2 : 0;
}

void entry(void) {
    // Markers persist in the prefix across runs; start from a clean slate so
    // the notification log is this run's.
    DeleteFileA("C:\\dll.log");
    DeleteFileA("C:\\detach.txt");

    DWORD tls_slot = TlsAlloc();
    if (tls_slot == TLS_OUT_OF_INDEXES || !TlsFree(tls_slot))
        fail("initial TLS allocation failed", 5);

    // Every failed load must release the TLS index its image registered,
    // including the slot on a concurrently running thread.
    for (int i = 0; i < 80; ++i) {
        if (LoadLibraryA("broken.dll"))
            fail("failed plugin unexpectedly loaded", 4);
    }
    DWORD after = TlsAlloc();
    if (after != tls_slot)
        fail("failed plugin leaked TLS indices", 6);

    tls_ready = CreateEventA(0, TRUE, FALSE, 0);
    tls_release = CreateEventA(0, TRUE, FALSE, 0);
    HANDLE thread = CreateThread(0, 0, tls_worker, 0, 0, 0);
    if (!tls_ready || !tls_release || !thread ||
        WaitForSingleObject(tls_ready, 5000) != WAIT_OBJECT_0)
        fail("TLS worker failed to start", 7);
    tls_test_slot = after;
    SetEvent(tls_release);
    DWORD thread_result = 1;
    if (WaitForSingleObject(thread, 5000) != WAIT_OBJECT_0 ||
        !GetExitCodeThread(thread, &thread_result) || thread_result || !TlsFree(after))
        fail("failed plugin left TLS on another thread", 8);
    CloseHandle(thread);
    CloseHandle(tls_ready);
    CloseHandle(tls_release);

    HMODULE h = LoadLibraryA("plugin.dll");
    if (!h)
        fail("plugin load failed", 1);
    AddFn add = (AddFn)GetProcAddress(h, "add");
    if (!add)
        fail("plugin symbol missing", 2);
    if (add(20, 22) != 42)
        fail("plugin add wrong", 3);

    // A second LoadLibrary takes another reference; the first FreeLibrary must
    // leave the module mapped and callable.
    HMODULE again = LoadLibraryA("plugin.dll");
    if (again != h)
        fail("second load returned a different module", 9);
    if (!FreeLibrary(h) || !GetModuleHandleA("plugin.dll"))
        fail("module unloaded with a reference held", 10);
    add = (AddFn)GetProcAddress(again, "add");
    if (!add || add(1, 2) != 3)
        fail("module unusable after partial release", 11);
    if (!FreeLibrary(again) || GetModuleHandleA("plugin.dll"))
        fail("module not unloaded at zero references", 12);
    if (FreeLibrary(again))
        fail("extra FreeLibrary succeeded", 13);

    // The mapping is gone, so a fresh load has to map and initialize it again.
    h = LoadLibraryA("plugin.dll");
    add = h ? (AddFn)GetProcAddress(h, "add") : 0;
    if (!add || add(2, 3) != 5)
        fail("reload after unload failed", 14);

    // user.dll imports dep.dll: releasing the explicit dep.dll reference must
    // keep it resident until user.dll itself is freed, then unload both.
    HMODULE dep = LoadLibraryA("dep.dll");
    HMODULE user = LoadLibraryA("user.dll");
    if (!dep || !user)
        fail("dependency fixture load failed", 15);
    // A thread that starts while dep.dll is loaded must get DLL_THREAD_ATTACH
    // and DLL_THREAD_DETACH.
    HANDLE short_thread = CreateThread(0, 0, short_worker, 0, 0, 0);
    if (!short_thread || WaitForSingleObject(short_thread, 5000) != WAIT_OBJECT_0)
        fail("notification worker failed", 27);
    CloseHandle(short_thread);
    if (!FreeLibrary(dep) || !GetModuleHandleA("dep.dll"))
        fail("imported DLL unloaded while importer lives", 16);
    UserFn user_value = (UserFn)GetProcAddress(user, "user_value");
    if (!user_value || user_value() != 8)
        fail("imported DLL unusable after release", 17);
    if (!FreeLibrary(user) || GetModuleHandleA("user.dll") || GetModuleHandleA("dep.dll"))
        fail("dependency chain not unloaded", 18);
    if (!file_starts_with("C:\\detach.txt", "dep detached"))
        fail("DLL_PROCESS_DETACH did not run", 19);
    DWORD reused = TlsAlloc();
    if (reused != after || !TlsFree(reused))
        fail("unload leaked the module TLS index", 26);
    // Attach and detach for the worker thread, then the detach notifications
    // for this thread and the process when dep.dll unloads.
    if (!file_starts_with("C:\\dll.log", "ADDP"))
        fail("DLL thread notifications wrong", 28);

    // A plain GetModuleHandleEx takes a reference; UNCHANGED_REFCOUNT does not.
    HMODULE handle = 0;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, "plugin.dll", &handle) ||
        handle != h)
        fail("GetModuleHandleEx lookup failed", 20);
    if (!GetModuleHandleExA(0, "plugin.dll", &handle))
        fail("GetModuleHandleEx reference failed", 21);
    if (!FreeLibrary(h) || !GetModuleHandleA("plugin.dll"))
        fail("GetModuleHandleEx reference not counted", 22);
    if (!FreeLibrary(handle) || GetModuleHandleA("plugin.dll"))
        fail("GetModuleHandleEx reference not released", 23);

    // PIN makes the module permanent even after its references are gone.
    h = LoadLibraryA("plugin.dll");
    HMODULE pinned = 0;
    if (!h || !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_PIN, "plugin.dll", &pinned) ||
        pinned != h)
        fail("pin failed", 24);
    if (!FreeLibrary(h) || !GetModuleHandleA("plugin.dll"))
        fail("pinned module unloaded", 25);

    out("plugin ok\n");
    ExitProcess(0);
}
