#include <windows.h>

static void out(const char* s) {
    DWORD w;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &w, 0);
}

static HANDLE closing_timer, closing_ready;
static volatile DWORD closing_result;
static DWORD WINAPI wait_closing_timer(void* unused) {
    (void)unused;
    SetEvent(closing_ready);
    closing_result = WaitForSingleObject(closing_timer, 2000);
    return 0;
}

static volatile DWORD callback_thread;
static volatile DWORD callback_count;
static VOID CALLBACK timer_apc(LPVOID arg, DWORD low, DWORD high) {
    if (arg == (void*)0x1234 && (low || high)) {
        callback_thread = GetCurrentThreadId();
        callback_count++;
    }
}

void entry(void) {
    {
        SetLastError(0);
        HANDLE first = CreateWaitableTimerA(0, FALSE, "mew4g-named-timer");
        if (!first || GetLastError() != 0) {
            out("wtimer named create failed\n"); ExitProcess(30);
        }
        HANDLE second = CreateWaitableTimerA(0, FALSE, "MEW4G-NAMED-TIMER");
        if (!second || GetLastError() != ERROR_ALREADY_EXISTS) {
            out("wtimer named reuse failed\n"); ExitProcess(31);
        }
        HANDLE opened = OpenWaitableTimerA(0, FALSE, "mew4g-named-timer");
        if (!opened) {
            out("wtimer named open failed\n"); ExitProcess(32);
        }
        CloseHandle(first); CloseHandle(second); CloseHandle(opened);
        SetLastError(0);
        if (OpenWaitableTimerA(0, FALSE, "mew4g-named-timer") ||
            GetLastError() != ERROR_FILE_NOT_FOUND) {
            out("wtimer named close failed\n"); ExitProcess(33);
        }
    }
    {
        closing_timer = CreateWaitableTimerA(0, FALSE, 0);
        closing_ready = CreateEventA(0, TRUE, FALSE, 0);
        LARGE_INTEGER deadline;
        deadline.QuadPart = -1500000;
        if (!closing_timer || !closing_ready ||
            !SetWaitableTimer(closing_timer, &deadline, 0, 0, 0, FALSE)) {
            out("wtimer close wait setup failed\n"); ExitProcess(22);
        }
        HANDLE worker = CreateThread(0, 0, wait_closing_timer, 0, 0, 0);
        if (!worker || WaitForSingleObject(closing_ready, 1000) != WAIT_OBJECT_0) {
            out("wtimer close wait start failed\n"); ExitProcess(23);
        }
        Sleep(50);
        if (!CloseHandle(closing_timer) || WaitForSingleObject(worker, 2500) != WAIT_OBJECT_0 ||
            closing_result != WAIT_OBJECT_0) {
            out("wtimer close wait failed\n"); ExitProcess(24);
        }
        CloseHandle(worker); CloseHandle(closing_ready);
    }
    HANDLE timer = CreateWaitableTimerA(0, FALSE, 0);
    if (!timer) {
        out("wtimer create failed\n");
        ExitProcess(1);
    }

    HANDLE duplicate = 0;
    DWORD flags = 0;
    if (!DuplicateHandle(GetCurrentProcess(), timer, GetCurrentProcess(), &duplicate, 0,
                         TRUE, DUPLICATE_SAME_ACCESS) ||
        !GetHandleInformation(duplicate, &flags) || !(flags & HANDLE_FLAG_INHERIT)) {
        out("wtimer duplicate failed\n"); ExitProcess(16);
    }

    LARGE_INTEGER due;
    due.QuadPart = -500000; // 50 ms relative
    if (!SetWaitableTimer(timer, &due, 0, 0, 0, FALSE)) {
        out("wtimer set failed\n");
        ExitProcess(2);
    }
    HANDLE moved = 0;
    if (!DuplicateHandle(GetCurrentProcess(), timer, GetCurrentProcess(), &moved, 0,
                         FALSE, DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE) ||
        WaitForSingleObject(timer, 0) != WAIT_FAILED || GetLastError() != ERROR_INVALID_HANDLE ||
        !CloseHandle(moved)) {
        out("wtimer close source failed\n"); ExitProcess(17);
    }
    timer = duplicate;
    if (WaitForSingleObject(timer, 0) != WAIT_TIMEOUT) {
        out("wtimer fired early\n");
        ExitProcess(3);
    }
    DWORD start = GetTickCount();
    if (WaitForSingleObject(timer, 2000) != WAIT_OBJECT_0) {
        out("wtimer wait failed\n");
        ExitProcess(4);
    }
    if (GetTickCount() - start < 20) {
        out("wtimer fired too early\n");
        ExitProcess(5);
    }
    // Auto-reset: the next wait must not succeed immediately.
    if (WaitForSingleObject(timer, 0) != WAIT_TIMEOUT) {
        out("wtimer not auto-reset\n");
        ExitProcess(6);
    }

    // Periodic timer.
    due.QuadPart = -100000; // 10 ms
    if (!SetWaitableTimer(timer, &due, 20, 0, 0, FALSE)) {
        out("wtimer periodic set failed\n");
        ExitProcess(7);
    }
    for (int i = 0; i < 3; i++) {
        if (WaitForSingleObject(timer, 2000) != WAIT_OBJECT_0) {
            out("wtimer periodic wait failed\n");
            ExitProcess(8);
        }
    }
    if (!CancelWaitableTimer(timer)) {
        out("wtimer cancel failed\n");
        ExitProcess(9);
    }
    Sleep(60);
    if (WaitForSingleObject(timer, 0) != WAIT_TIMEOUT) {
        out("wtimer fired after cancel\n");
        ExitProcess(10);
    }

    due.QuadPart = -100000;
    DWORD owner = GetCurrentThreadId();
    if (!SetWaitableTimer(timer, &due, 0, timer_apc, (void*)0x1234, FALSE)) {
        out("wtimer apc set failed\n"); ExitProcess(12);
    }
    Sleep(50);
    if (callback_count || SleepEx(1000, TRUE) != WAIT_IO_COMPLETION ||
        callback_count != 1 || callback_thread != owner) {
        out("wtimer apc delivery failed\n"); ExitProcess(13);
    }
    if (!SetWaitableTimer(timer, &due, 0, timer_apc, (void*)0x1234, FALSE)) {
        out("wtimer apc reset failed\n"); ExitProcess(14);
    }
    Sleep(50);
    CancelWaitableTimer(timer);
    if (SleepEx(20, TRUE) == WAIT_IO_COMPLETION || callback_count != 1) {
        out("wtimer apc cancel failed\n"); ExitProcess(15);
    }
    if (!CloseHandle(timer)) {
        out("wtimer close failed\n");
        ExitProcess(11);
    }
    timer = CreateWaitableTimerA(0, TRUE, 0);
    due.QuadPart = -100000;
    if (!timer || !SetWaitableTimer(timer, &due, 0, 0, 0, FALSE) ||
        WaitForSingleObject(timer, 2000) != WAIT_OBJECT_0 ||
        WaitForSingleObject(timer, 0) != WAIT_OBJECT_0) {
        out("wtimer manual initial signal failed\n"); ExitProcess(19);
    }
    if (SetWaitableTimer(timer, 0, 0, 0, 0, FALSE) || GetLastError() != ERROR_INVALID_PARAMETER ||
        SetWaitableTimer(timer, &due, -1, 0, 0, FALSE) || GetLastError() != ERROR_INVALID_PARAMETER ||
        WaitForSingleObject(timer, 0) != WAIT_OBJECT_0) {
        out("wtimer invalid setting changed state\n"); ExitProcess(20);
    }
    due.QuadPart = (-9223372036854775807LL - 1);
    if (!SetWaitableTimer(timer, &due, 0, 0, 0, FALSE) ||
        WaitForSingleObject(timer, 0) != WAIT_TIMEOUT || !CancelWaitableTimer(timer) ||
        !CloseHandle(timer)) {
        out("wtimer rearm failed\n"); ExitProcess(21);
    }
    timer = CreateWaitableTimerA(0, FALSE, 0);
    if (!timer || !DuplicateHandle(GetCurrentProcess(), timer, 0, 0, 0, FALSE,
                                   DUPLICATE_CLOSE_SOURCE) ||
        WaitForSingleObject(timer, 0) != WAIT_FAILED || GetLastError() != ERROR_INVALID_HANDLE) {
        out("wtimer close only failed\n"); ExitProcess(18);
    }
    out("wtimer ok\n");
    ExitProcess(0);
}
