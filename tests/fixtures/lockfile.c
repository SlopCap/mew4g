#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static volatile LONG g_wait_entered;

static DWORD WINAPI blocking_worker(void* param) {
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    InterlockedExchange(&g_wait_entered, 1);
    /* Blocks on the range the main thread holds; termination must unwind it. */
    LockFileEx((HANDLE)param, LOCKFILE_EXCLUSIVE_LOCK, 0, 4, 0, &ov);
    return 0;
}

void entry(void) {
    const char* path = "C:\\lockfile_test.txt";
    DeleteFileA(path);
    HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, 0, CREATE_ALWAYS, 0, 0);
    if (h == INVALID_HANDLE_VALUE) { out("lockfile create failed\n"); ExitProcess(1); }
    HANDLE h2 = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
    HANDLE h3 = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
    if (h2 == INVALID_HANDLE_VALUE || h3 == INVALID_HANDLE_VALUE) {
        out("lockfile reopen failed\n");
        ExitProcess(2);
    }
    char data[64] = {0};
    DWORD written = 0;
    if (!WriteFile(h, data, sizeof(data), &written, 0) || written != sizeof(data)) {
        out("lockfile write failed\n");
        ExitProcess(3);
    }

    /* A zero length lock is a no-op that succeeds without reserving a range,
     * and the matching unlock also succeeds even though nothing was held. */
    if (!LockFile(h, 0, 0, 0, 0) || !UnlockFile(h, 0, 0, 0, 0) ||
        !UnlockFile(h, 0, 0, 0, 0)) {
        out("lockfile zero length failed\n");
        ExitProcess(4);
    }
    if (!LockFile(h2, 0, 0, 1, 0)) {
        out("lockfile zero length reserved range\n");
        ExitProcess(5);
    }
    if (!UnlockFile(h2, 0, 0, 1, 0)) {
        out("lockfile zero length unlock failed\n");
        ExitProcess(29);
    }

    /* Windows allows an exclusive range lock through a read-only handle, and
     * that lock still excludes other handles of the same file. */
    {
        HANDLE ro = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                0, OPEN_EXISTING, 0, 0);
        if (ro == INVALID_HANDLE_VALUE) {
            out("lockfile readonly open failed\n");
            ExitProcess(30);
        }
        if (!LockFile(ro, 0, 0, 4, 0)) {
            out("lockfile readonly exclusive failed\n");
            ExitProcess(31);
        }
        SetLastError(0);
        if (LockFile(h2, 0, 0, 1, 0) || GetLastError() != ERROR_LOCK_VIOLATION) {
            out("lockfile readonly exclusion failed\n");
            ExitProcess(32);
        }
        if (!UnlockFile(ro, 0, 0, 4, 0)) {
            out("lockfile readonly unlock failed\n");
            ExitProcess(33);
        }
        CloseHandle(ro);
    }

    /* Overlapping ranges must fail, even through another handle of the same
     * process; adjacent ranges and exact unlocks must succeed. */
    if (!LockFile(h, 10, 0, 20, 0)) { out("lockfile range failed\n"); ExitProcess(6); }
    SetLastError(0);
    if (LockFile(h, 12, 0, 10, 0) || GetLastError() != ERROR_LOCK_VIOLATION) {
        out("lockfile same handle overlap failed\n");
        ExitProcess(7);
    }
    SetLastError(0);
    if (LockFile(h2, 10, 0, 1, 0) || GetLastError() != ERROR_LOCK_VIOLATION) {
        out("lockfile cross handle overlap failed\n");
        ExitProcess(8);
    }
    if (!LockFile(h, 5, 0, 5, 0)) { out("lockfile adjacent failed\n"); ExitProcess(9); }
    if (UnlockFile(h, 10, 0, 10, 0)) {
        out("lockfile partial unlock failed\n");
        ExitProcess(10);
    }
    if (!UnlockFile(h, 10, 0, 20, 0) || !UnlockFile(h, 5, 0, 5, 0)) {
        out("lockfile unlock failed\n");
        ExitProcess(11);
    }
    if (!LockFile(h2, 10, 0, 20, 0) || !UnlockFile(h2, 10, 0, 20, 0)) {
        out("lockfile released range failed\n");
        ExitProcess(12);
    }

    /* LockFileEx takes its offset from OVERLAPPED. */
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.Offset = 40;
    if (!LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK, 0, 4, 0, &ov)) {
        out("lockfile ex lock failed\n");
        ExitProcess(13);
    }
    ov.Offset = 41;
    SetLastError(0);
    if (LockFileEx(h2, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 4, 0, &ov) ||
        GetLastError() != ERROR_LOCK_VIOLATION) {
        out("lockfile ex overlap failed\n");
        ExitProcess(14);
    }
    ov.Offset = 40;
    if (!UnlockFileEx(h, 0, 4, 0, &ov)) { out("lockfile ex unlock failed\n"); ExitProcess(15); }

    /* Shared locks do not conflict with each other, but do conflict with an
     * exclusive request. */
    ov.Offset = 40;
    if (!LockFileEx(h, 0, 0, 8, 0, &ov) || !LockFileEx(h2, 0, 0, 8, 0, &ov)) {
        out("lockfile shared failed\n");
        ExitProcess(16);
    }
    ov.Offset = 40;
    SetLastError(0);
    if (LockFileEx(h3, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 8, 0, &ov) ||
        GetLastError() != ERROR_LOCK_VIOLATION) {
        out("lockfile shared exclusion failed\n");
        ExitProcess(17);
    }
    if (!UnlockFileEx(h, 0, 8, 0, &ov) || !UnlockFileEx(h2, 0, 8, 0, &ov)) {
        out("lockfile shared unlock failed\n");
        ExitProcess(18);
    }

    /* Closing a handle releases the ranges it owns. */
    if (!LockFile(h, 0, 0, 4, 0)) { out("lockfile close setup failed\n"); ExitProcess(19); }
    CloseHandle(h);
    if (!LockFile(h2, 0, 0, 4, 0)) { out("lockfile close release failed\n"); ExitProcess(20); }
    if (!UnlockFile(h2, 0, 0, 4, 0)) { out("lockfile close unlock failed\n"); ExitProcess(21); }

    /* Invalid handles, invalid ranges and a missing OVERLAPPED are rejected. */
    SetLastError(0);
    if (LockFile((HANDLE)0x1234, 0, 0, 1, 0) || GetLastError() != ERROR_INVALID_HANDLE) {
        out("lockfile invalid handle failed\n");
        ExitProcess(22);
    }
    SetLastError(0);
    if (LockFileEx(h2, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, 0) ||
        GetLastError() != ERROR_INVALID_PARAMETER) {
        out("lockfile null overlapped failed\n");
        ExitProcess(23);
    }

    /* A blocking LockFileEx wait must not survive TerminateThread. */
    {
        if (!LockFile(h2, 0, 0, 4, 0)) {
            out("lockfile wait setup failed\n");
            ExitProcess(24);
        }
        g_wait_entered = 0;
        HANDLE t = CreateThread(0, 0, blocking_worker, (void*)h3, 0, 0);
        if (!t) { out("lockfile wait thread failed\n"); ExitProcess(25); }
        for (int i = 0; i < 200 && !g_wait_entered; ++i)
            Sleep(1);
        Sleep(50);
        if (WaitForSingleObject(t, 0) != WAIT_TIMEOUT) {
            out("lockfile wait did not block\n");
            ExitProcess(26);
        }
        if (!TerminateThread(t, 0) ||
            WaitForSingleObject(t, 2000) != WAIT_OBJECT_0) {
            out("lockfile wait not interruptible\n");
            ExitProcess(27);
        }
        CloseHandle(t);
        if (!UnlockFile(h2, 0, 0, 4, 0)) {
            out("lockfile wait unlock failed\n");
            ExitProcess(28);
        }
    }

    CloseHandle(h2);
    CloseHandle(h3);
    DeleteFileA(path);
    out("lockfile ok\n");
    ExitProcess(0);
}
