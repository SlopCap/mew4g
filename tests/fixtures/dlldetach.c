#include <windows.h>

// dep.dll logs one character per notification into C:\dll.log:
// A = DLL_THREAD_ATTACH, D = DLL_THREAD_DETACH, P = DLL_PROCESS_DETACH.

static HANDLE g_release;
static volatile LONG g_ready_count;
static volatile LONG g_failed;

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static void fail(const char* s, DWORD code) {
    out(s);
    out("\n");
    ExitProcess(code);
}

static void fail_counts(const char* s, int attach, int detach, int process) {
    char buf[128];
    lstrcpyA(buf, s);
    lstrcatA(buf, " (A/D/P=");
    char digits[4];
    digits[0] = (char)('0' + attach % 10);
    digits[1] = (char)('0' + detach % 10);
    digits[2] = (char)('0' + process % 10);
    digits[3] = 0;
    lstrcatA(buf, digits);
    lstrcatA(buf, ")");
    fail(buf, 10);
}

static int count_char(char ch) {
    HANDLE f = CreateFileA("C:\\dll.log", GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, 0);
    if (f == INVALID_HANDLE_VALUE)
        return -1;
    char buf[512];
    DWORD got = 0;
    int count = 0;
    if (ReadFile(f, buf, sizeof(buf), &got, 0)) {
        for (DWORD i = 0; i < got; ++i)
            count += buf[i] == ch;
    }
    CloseHandle(f);
    return count;
}

// Concurrent LoadLibrary/FreeLibrary pairs: with the caller's reference held
// the module must never unload, and no reference may be lost.
static DWORD WINAPI churn_worker(void* unused) {
    (void)unused;
    for (int i = 0; i < 200; ++i) {
        HMODULE h = LoadLibraryA("dep.dll");
        if (!h) {
            InterlockedExchange(&g_failed, 1);
            return 1;
        }
        if (!FreeLibrary(h)) {
            InterlockedExchange(&g_failed, 2);
            return 2;
        }
    }
    return 0;
}

static DWORD WINAPI waiter(void* unused) {
    (void)unused;
    InterlockedIncrement(&g_ready_count);
    if (WaitForSingleObject(g_release, 10000) != WAIT_OBJECT_0)
        return 1;
    return 0;
}

void entry(void) {
    DeleteFileA("C:\\dll.log");
    HMODULE held = LoadLibraryA("dep.dll");
    if (!held)
        fail("dlldetach load failed", 1);

    // Churn load/unload from this thread and two others at the same time.
    HANDLE churn[2];
    for (int i = 0; i < 2; ++i) {
        churn[i] = CreateThread(0, 0, churn_worker, 0, 0, 0);
        if (!churn[i])
            fail("churn thread create failed", 2);
    }
    for (int i = 0; i < 200 && !g_failed; ++i) {
        HMODULE h = LoadLibraryA("dep.dll");
        if (!h || !FreeLibrary(h)) {
            InterlockedExchange(&g_failed, 3);
            break;
        }
    }
    for (int i = 0; i < 2; ++i) {
        DWORD code = 1;
        if (WaitForSingleObject(churn[i], 10000) != WAIT_OBJECT_0 ||
            !GetExitCodeThread(churn[i], &code) || code)
            fail("concurrent load/unload failed", 3);
        CloseHandle(churn[i]);
    }
    if (g_failed)
        fail("concurrent load/unload failed", 4);

    // Three live threads, all blocked, when the last reference goes away.
    g_release = CreateEventA(0, TRUE, FALSE, 0);
    if (!g_release)
        fail("dlldetach event failed", 5);
    HANDLE waiters[3];
    for (int i = 0; i < 3; ++i) {
        waiters[i] = CreateThread(0, 0, waiter, 0, 0, 0);
        if (!waiters[i])
            fail("waiter create failed", 6);
    }
    // Wait until every waiter is inside WaitForSingleObject before unloading.
    for (int spins = 0; g_ready_count < 3; ++spins) {
        if (spins > 5000)
            fail("waiter did not park", 7);
        Sleep(1);
    }

    if (!FreeLibrary(held) || GetModuleHandleA("dep.dll"))
        fail("unload with live threads failed", 8);

    SetEvent(g_release);
    for (int i = 0; i < 3; ++i) {
        DWORD code = 1;
        if (WaitForSingleObject(waiters[i], 10000) != WAIT_OBJECT_0 ||
            !GetExitCodeThread(waiters[i], &code) || code)
            fail("waiter did not finish", 9);
        CloseHandle(waiters[i]);
    }

    // Five threads attached (two churn, three waiters). Each detaches on exit
    // (two), then the unload notifies the three live waiters and this thread:
    // six DLL_THREAD_DETACH calls, then one DLL_PROCESS_DETACH.
    int attach = count_char('A');
    int detach = count_char('D');
    int process = count_char('P');
    if (attach != 5 || detach != 6 || process != 1)
        fail_counts("thread notification counts wrong", attach, detach, process);

    out("dlldetach ok\n");
    ExitProcess(0);
}
