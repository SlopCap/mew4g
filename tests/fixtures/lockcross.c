#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static void fail(const char* s, UINT code) {
    out(s);
    ExitProcess(code);
}

// The runtime passes the host arguments after the staged executable, so the
// shell script selects the role without needing a side channel in the VFS.
static int is_peer(void) {
    const char* cmd = GetCommandLineA();
    for (const char* p = cmd; *p; ++p) {
        if (p[0] == ' ' && p[1] == 'p' && p[2] == 'e' && p[3] == 'e' && p[4] == 'r' &&
            (p[5] == 0 || p[5] == ' '))
            return 1;
    }
    return 0;
}

static int exists(const char* path) {
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

static void wait_for(const char* path, const char* what) {
    for (int i = 0; i < 500; ++i) { // 10 seconds
        if (exists(path))
            return;
        Sleep(20);
    }
    fail(what, 90);
}

static void run_peer(void) {
    const char* path = "C:\\lockcross_test.dat";
    wait_for("C:\\lockcross_ready", "lockcross peer timeout\n");
    HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
    if (h == INVALID_HANDLE_VALUE)
        fail("lockcross peer open failed\n", 10);

    // The primary process holds [0,4); the host range lock must exclude this
    // separate mew4g process, not just another handle in the same one.
    SetLastError(0);
    if (LockFile(h, 0, 0, 4, 0) || GetLastError() != ERROR_LOCK_VIOLATION)
        fail("lockcross peer overlap not excluded\n", 11);
    if (!LockFile(h, 4, 0, 4, 0))
        fail("lockcross peer adjacent failed\n", 12);
    if (!UnlockFile(h, 4, 0, 4, 0))
        fail("lockcross peer adjacent unlock failed\n", 13);
    CloseHandle(h);

    HANDLE done = CreateFileA("C:\\lockcross_done", GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, 0, CREATE_ALWAYS, 0, 0);
    if (done == INVALID_HANDLE_VALUE)
        fail("lockcross peer done failed\n", 14);
    CloseHandle(done);
    out("peer blocked\n");
    ExitProcess(0);
}

static void run_primary(void) {
    const char* path = "C:\\lockcross_test.dat";
    DeleteFileA("C:\\lockcross_ready");
    DeleteFileA("C:\\lockcross_done");
    DeleteFileA(path);

    HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, 0, CREATE_ALWAYS, 0, 0);
    if (h == INVALID_HANDLE_VALUE)
        fail("lockcross primary create failed\n", 1);
    DWORD written = 0;
    if (!WriteFile(h, "abcd", 4, &written, 0) || written != 4)
        fail("lockcross primary write failed\n", 2);
    if (!LockFile(h, 0, 0, 4, 0))
        fail("lockcross primary lock failed\n", 3);
    HANDLE other = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
    if (other == INVALID_HANDLE_VALUE || !CloseHandle(other))
        fail("lockcross second descriptor failed\n", 6);

    HANDLE ready = CreateFileA("C:\\lockcross_ready", GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, 0, CREATE_ALWAYS, 0, 0);
    if (ready == INVALID_HANDLE_VALUE)
        fail("lockcross primary ready failed\n", 4);
    CloseHandle(ready);
    out("primary locked\n");

    wait_for("C:\\lockcross_done", "lockcross primary timeout\n");
    if (!UnlockFile(h, 0, 0, 4, 0))
        fail("lockcross primary unlock failed\n", 5);
    CloseHandle(h);
    DeleteFileA("C:\\lockcross_ready");
    DeleteFileA("C:\\lockcross_done");
    DeleteFileA(path);
    out("primary released\n");
    ExitProcess(0);
}

void entry(void) {
    if (is_peer())
        run_peer();
    run_primary();
}
