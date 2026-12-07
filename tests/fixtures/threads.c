#include <windows.h>

static HANDLE g_event;
static CRITICAL_SECTION g_cs;
static volatile LONG g_value;
static volatile LONG g_apc_called;
static VOID CALLBACK test_apc(ULONG_PTR value) { g_apc_called = (LONG)value; }
static volatile LONG g_pool_count;
static HANDLE g_pool_event;
static HANDLE g_pool_done;
static volatile LONG g_suspend_started;
static volatile LONG g_suspend_stop;
static HANDLE g_duplicate_self;
static HANDLE g_duplicate_ready;
static HANDLE g_duplicate_release;
static DWORD WINAPI duplicate_self_worker(void* param) {
    (void)param;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
                         &g_duplicate_self, 0, FALSE, DUPLICATE_SAME_ACCESS)) return 1;
    SetEvent(g_duplicate_ready);
    WaitForSingleObject(g_duplicate_release, 2000);
    return 42;
}

static HANDLE g_wait_race_ready, g_wait_race_handle, g_wait_race_other;
static volatile DWORD g_wait_race_result;
static HANDLE g_pulse_all_event, g_pulse_all_gate, g_pulse_all_ready;
static volatile DWORD g_pulse_all_result;
static DWORD WINAPI pulse_all_worker(void* param) {
    (void)param;
    HANDLE handles[2] = {g_pulse_all_event, g_pulse_all_gate};
    SetEvent(g_pulse_all_ready);
    g_pulse_all_result = WaitForMultipleObjects(2, handles, TRUE, 300);
    return 0;
}
static DWORD WINAPI wait_close_worker(void* param) {
    DWORD mode = (DWORD)(ULONG_PTR)param;
    SetEvent(g_wait_race_ready);
    if (!mode || mode == 3)
        g_wait_race_result = WaitForSingleObject(g_wait_race_handle, mode == 3 ? 200 : 1500);
    else {
        HANDLE handles[2] = {g_wait_race_handle, g_wait_race_other};
        g_wait_race_result = WaitForMultipleObjects(2, handles, mode == 2, 1500);
    }
    return 0;
}

static CRITICAL_SECTION g_cv_cs;
static CONDITION_VARIABLE g_cv;
static volatile LONG g_cv_entered;
static DWORD WINAPI cv_worker(void* param) {
    (void)param;
    Sleep(50);
    EnterCriticalSection(&g_cv_cs);
    InterlockedExchange(&g_cv_entered, 1);
    LeaveCriticalSection(&g_cv_cs);
    WakeAllConditionVariable(&g_cv);
    return 0;
}

typedef struct SlistNode { struct SlistNode* next; } SlistNode;
typedef struct { SlistNode* next; USHORT depth, sequence; } SlistHead;
typedef void* (WINAPI *SlistPush)(void*, void*);
typedef void* (WINAPI *SlistPop)(void*);
static SlistHead g_slist __attribute__((aligned(8)));
static SlistNode g_slist_nodes[4][512];
static SlistPush g_slist_push;
static SlistPop g_slist_pop;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static HANDLE g_once_entered, g_once_release;
static volatile LONG g_once_calls;
static DWORD g_once_context;
static BOOL CALLBACK once_init(PINIT_ONCE once, PVOID param, PVOID* context) {
    (void)once; (void)param;
    if (InterlockedIncrement(&g_once_calls) == 1) {
        SetEvent(g_once_entered);
        WaitForSingleObject(g_once_release, 2000);
        return FALSE;
    }
    *context = &g_once_context;
    return TRUE;
}
static DWORD WINAPI once_worker(void* param) {
    PVOID context = 0;
    (void)param;
    return InitOnceExecuteOnce(&g_once, once_init, 0, &context) && context == &g_once_context ? 0 : 1;
}
static DWORD WINAPI slist_worker(void* param) {
    ULONG id = (ULONG)param;
    for (int i = 0; i < 512; ++i) g_slist_push(&g_slist, &g_slist_nodes[id][i]);
    for (int i = 0; i < 20000; ++i) {
        SlistNode* node = (SlistNode*)g_slist_pop(&g_slist);
        if (node) g_slist_push(&g_slist, node);
    }
    return 0;
}

static VOID CALLBACK queue_timer_cb(PVOID param, BOOLEAN fired) {
    (void)param; (void)fired;
    InterlockedIncrement(&g_value);
}

static DWORD WINAPI suspend_worker(void* param) {
    (void)param;
    InterlockedExchange(&g_suspend_started, 1);
    while (!InterlockedCompareExchange(&g_suspend_stop, 0, 0))
        Sleep(1);
    return 0;
}

static VOID CALLBACK pool_wait_cb(PTP_CALLBACK_INSTANCE instance, PVOID context,
                                  PTP_WAIT wait, TP_WAIT_RESULT result) {
    (void)instance; (void)context;
    if (result != WAIT_OBJECT_0 || !GetCurrentThreadId())
        return;
    if (InterlockedIncrement(&g_pool_count) == 1)
        SetThreadpoolWait(wait, g_pool_event, 0);
    else
        SetEvent(g_pool_done);
}

static VOID CALLBACK pool_timer_cb(PTP_CALLBACK_INSTANCE instance, PVOID context,
                                   PTP_TIMER timer) {
    (void)instance; (void)context;
    if (InterlockedIncrement(&g_pool_count) == 1) {
        FILETIME due = { (DWORD)-100000, 0xffffffff };
        SetThreadpoolTimer(timer, &due, 0, 0);
    } else {
        SetEvent(g_pool_done);
    }
}

static VOID CALLBACK pool_work_cb(PTP_CALLBACK_INSTANCE instance, PVOID context,
                                  PTP_WORK work) {
    (void)instance; (void)context; (void)work;
    if (GetCurrentThreadId() && TlsSetValue(0, (void*)1))
        SetEvent(g_pool_done);
}

static DWORD WINAPI worker(void* param) {
    (void)param;
    DWORD code = 0;
    HANDLE self = OpenThread(SYNCHRONIZE, FALSE, GetCurrentThreadId());
    if (!self || !GetExitCodeThread(GetCurrentThread(), &code) || code != STILL_ACTIVE ||
        WaitForSingleObject(GetCurrentThread(), 0) != WAIT_TIMEOUT ||
        WaitForSingleObject(self, 0) != WAIT_TIMEOUT)
        return 99;
    CloseHandle(self);
    EnterCriticalSection(&g_cs);
    g_value++;
    LeaveCriticalSection(&g_cs);
    SetEvent(g_event);
    return 42;
}

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    {
        for (DWORD mode = 0; mode < 4; ++mode) {
            g_wait_race_handle = CreateEventA(0, TRUE, FALSE, 0);
            g_wait_race_other = CreateEventA(0, TRUE, mode == 2, 0);
            g_wait_race_ready = CreateEventA(0, TRUE, FALSE, 0);
            HANDLE keep = 0;
            if (!g_wait_race_handle || !g_wait_race_other || !g_wait_race_ready ||
                !DuplicateHandle(GetCurrentProcess(), g_wait_race_handle, GetCurrentProcess(),
                                 &keep, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
                out("thread wait close setup failed\n"); ExitProcess(93);
            }
            g_wait_race_result = WAIT_FAILED;
            HANDLE waiter = CreateThread(0, 0, wait_close_worker, (void*)(ULONG_PTR)mode, 0, 0);
            if (!waiter || WaitForSingleObject(g_wait_race_ready, 1000) != WAIT_OBJECT_0) {
                out("thread wait close start failed\n"); ExitProcess(94);
            }
            Sleep(50); // Allow the waiter to enter the wait before closing its handle.
            if (!CloseHandle(g_wait_race_handle) ||
                (mode == 3 ? !CloseHandle(keep) : !SetEvent(keep)) ||
                WaitForSingleObject(waiter, 2000) != WAIT_OBJECT_0 ||
                g_wait_race_result != (mode == 3 ? WAIT_TIMEOUT : WAIT_OBJECT_0)) {
                out("thread wait close failed\n"); ExitProcess(95);
            }
            CloseHandle(waiter);
            if (mode != 3) CloseHandle(keep);
            CloseHandle(g_wait_race_other); CloseHandle(g_wait_race_ready);
        }
    }
    {
        HANDLE signal = CreateEventA(0, TRUE, FALSE, 0);
        HANDLE waiting = CreateEventA(0, TRUE, FALSE, 0);
        if (!signal || !waiting || !QueueUserAPC(test_apc, GetCurrentThread(), 7) ||
            SignalObjectAndWait(signal, waiting, 1000, TRUE) != WAIT_IO_COMPLETION ||
            g_apc_called != 7 || WaitForSingleObject(signal, 0) != WAIT_OBJECT_0) {
            out("thread alertable signal wait failed\n"); ExitProcess(90);
        }
        CloseHandle(signal); CloseHandle(waiting);
        HANDLE mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, 0, PAGE_READWRITE, 0, 4096, 0);
        if (!mapping || WaitForSingleObject(mapping, 0) != WAIT_FAILED || GetLastError() != ERROR_INVALID_HANDLE) {
            out("thread non-waitable handle failed\n"); ExitProcess(91);
        }
        CloseHandle(mapping);
    }
    {
        g_duplicate_ready = CreateEventA(0, TRUE, FALSE, 0);
        g_duplicate_release = CreateEventA(0, TRUE, FALSE, 0);
        HANDLE worker = CreateThread(0, 0, duplicate_self_worker, 0, 0, 0);
        DWORD code = 0;
        if (!worker || WaitForSingleObject(g_duplicate_ready, 2000) != WAIT_OBJECT_0 ||
            g_duplicate_self == GetCurrentThread() || WaitForSingleObject(g_duplicate_self, 0) != WAIT_TIMEOUT) {
            out("thread duplicate self setup failed\n"); ExitProcess(90);
        }
        SetEvent(g_duplicate_release);
        if (WaitForSingleObject(g_duplicate_self, 2000) != WAIT_OBJECT_0 ||
            !GetExitCodeThread(g_duplicate_self, &code) || code != 42 || !CloseHandle(g_duplicate_self)) {
            out("thread duplicate self wait failed\n"); ExitProcess(91);
        }
        CloseHandle(worker); CloseHandle(g_duplicate_ready); CloseHandle(g_duplicate_release);
        HANDLE process = 0;
        if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(),
                             &process, 0, FALSE, DUPLICATE_SAME_ACCESS) ||
            process == GetCurrentProcess() || GetProcessId(process) != GetCurrentProcessId() ||
            WaitForSingleObject(process, 0) != WAIT_TIMEOUT || !CloseHandle(process)) {
            out("process duplicate self failed\n"); ExitProcess(92);
        }
    }
    {
        HANDLE sem = CreateSemaphoreA(0, 1, 2, 0);
        HANDLE mutex = CreateMutexA(0, FALSE, 0);
        LONG previous = 123;
        if (!sem || !mutex || ReleaseSemaphore(sem, 0, &previous) ||
            GetLastError() != ERROR_INVALID_PARAMETER || previous != 123 ||
            ReleaseSemaphore(sem, 2, &previous) || GetLastError() != ERROR_TOO_MANY_POSTS ||
            previous != 123 || ReleaseMutex(mutex) || GetLastError() != ERROR_NOT_OWNER ||
            WaitForSingleObject(sem, 0) != WAIT_OBJECT_0 ||
            WaitForSingleObject(sem, 0) != WAIT_TIMEOUT ||
            !ReleaseSemaphore(sem, 2, &previous) || previous != 0) {
            out("thread synchronization error handling failed\n"); ExitProcess(89);
        }
        CloseHandle(sem); CloseHandle(mutex);
    }
    {
        HANDLE self = OpenThread(SYNCHRONIZE, FALSE, GetCurrentThreadId());
        HANDLE event = CreateEventA(0, TRUE, TRUE, 0);
        HANDLE pair[2] = {GetCurrentThread(), event};
        DWORD start = GetTickCount();
        if (!self || !event || WaitForSingleObject(GetCurrentProcess(), 20) != WAIT_TIMEOUT ||
            GetTickCount() - start < 10 || WaitForSingleObject(GetCurrentThread(), 0) != WAIT_TIMEOUT ||
            WaitForSingleObject(self, 0) != WAIT_TIMEOUT ||
            WaitForMultipleObjects(2, pair, FALSE, 0) != WAIT_OBJECT_0 + 1 ||
            WaitForMultipleObjects(2, pair, TRUE, 0) != WAIT_TIMEOUT) {
            out("thread current object wait failed\n"); ExitProcess(87);
        }
        pair[0] = GetCurrentProcess();
        if (WaitForMultipleObjects(2, pair, FALSE, 0) != WAIT_OBJECT_0 + 1 ||
            WaitForMultipleObjects(2, pair, TRUE, 0) != WAIT_TIMEOUT) {
            out("process current object wait failed\n"); ExitProcess(88);
        }
        CloseHandle(event); CloseHandle(self);
    }
    {
        DWORD slot = TlsAlloc(), code = 0;
        if (slot == TLS_OUT_OF_INDEXES) {
            out("thread tls allocation failed\n"); ExitProcess(83);
        }
        SetLastError(ERROR_ACCESS_DENIED);
        if (TlsGetValue(slot) || GetLastError() != ERROR_SUCCESS ||
            !TlsSetValue(slot, (void*)0x1234)) {
            out("thread tls null value failed\n"); ExitProcess(84);
        }
        SetLastError(ERROR_ACCESS_DENIED);
        if (TlsGetValue(slot) != (void*)0x1234 || GetLastError() != ERROR_SUCCESS ||
            !TlsFree(slot)) {
            out("thread tls value failed\n"); ExitProcess(85);
        }
        SetLastError(ERROR_SUCCESS);
        if (TlsGetValue(TLS_OUT_OF_INDEXES) || GetLastError() != ERROR_INVALID_PARAMETER ||
            !GetExitCodeThread(GetCurrentThread(), &code) || code != STILL_ACTIVE ||
            GetExitCodeThread(GetCurrentThread(), 0) || GetLastError() != ERROR_INVALID_PARAMETER) {
            out("thread tls or pseudo handle validation failed\n"); ExitProcess(86);
        }
    }
    {
        g_once_entered = CreateEventA(0, TRUE, FALSE, 0);
        g_once_release = CreateEventA(0, TRUE, FALSE, 0);
        HANDLE first = CreateThread(0, 0, once_worker, 0, 0, 0);
        if (!g_once_entered || !g_once_release || !first ||
            WaitForSingleObject(g_once_entered, 2000) != WAIT_OBJECT_0) {
            out("thread once setup failed\n"); ExitProcess(80);
        }
        HANDLE second = CreateThread(0, 0, once_worker, 0, 0, 0);
        if (!second) { out("thread once waiter failed\n"); ExitProcess(81); }
        Sleep(30); SetEvent(g_once_release);
        DWORD a = 0, b = 1; PVOID context = 0;
        if (WaitForSingleObject(first, 2000) != WAIT_OBJECT_0 ||
            WaitForSingleObject(second, 2000) != WAIT_OBJECT_0 ||
            !GetExitCodeThread(first, &a) || !GetExitCodeThread(second, &b) ||
            a != 1 || b != 0 || g_once_calls != 2 ||
            !InitOnceExecuteOnce(&g_once, once_init, 0, &context) ||
            context != &g_once_context || g_once_calls != 2) {
            out("thread once retry context failed\n"); ExitProcess(82);
        }
        CloseHandle(first); CloseHandle(second); CloseHandle(g_once_entered); CloseHandle(g_once_release);
    }
    {
        typedef void (WINAPI *SlistInit)(void*);
        typedef USHORT (WINAPI *SlistDepth)(void*);
        typedef void* (WINAPI *SlistFlush)(void*);
        HMODULE kernel = GetModuleHandleA("kernel32.dll");
        SlistInit init = (SlistInit)GetProcAddress(kernel, "InitializeSListHead");
        SlistDepth depth = (SlistDepth)GetProcAddress(kernel, "QueryDepthSList");
        SlistFlush flush = (SlistFlush)GetProcAddress(kernel, "InterlockedFlushSList");
        g_slist_push = (SlistPush)GetProcAddress(kernel, "InterlockedPushEntrySList");
        g_slist_pop = (SlistPop)GetProcAddress(kernel, "InterlockedPopEntrySList");
        if (!init || !depth || !flush || !g_slist_push || !g_slist_pop) {
            out("thread slist exports failed\n"); ExitProcess(74);
        }
        g_slist.next = (SlistNode*)1; g_slist.depth = 42; g_slist.sequence = 99;
        init(&g_slist);
        if (g_slist.next || g_slist.depth || g_slist.sequence) {
            out("thread slist init failed\n"); ExitProcess(75);
        }
        HANDLE workers[4];
        for (ULONG i = 0; i < 4; ++i) {
            workers[i] = CreateThread(0, 0, slist_worker, (void*)i, 0, 0);
            if (!workers[i]) { out("thread slist create failed\n"); ExitProcess(76); }
        }
        for (int i = 0; i < 4; ++i) {
            if (WaitForSingleObject(workers[i], 10000) != WAIT_OBJECT_0) {
                out("thread slist wait failed\n"); ExitProcess(77);
            }
            CloseHandle(workers[i]);
        }
        if (depth(&g_slist) != 2048) { out("thread slist depth failed\n"); ExitProcess(78); }
        SlistNode* node = (SlistNode*)flush(&g_slist);
        ULONG count = 0;
        while (node && count <= 2048) { node = node->next; ++count; }
        if (node || count != 2048 || depth(&g_slist) != 0) {
            out("thread slist contents failed\n"); ExitProcess(79);
        }
    }
    {
        HANDLE queue = CreateTimerQueue(), timer = 0;
        if (!queue || !CreateTimerQueueTimer(&timer, queue, queue_timer_cb, 0, 300, 0, 0) ||
            !DeleteTimerQueueEx(queue, INVALID_HANDLE_VALUE)) {
            out("thread timer queue deletion failed\n"); ExitProcess(70);
        }
        Sleep(400);
        if (g_value) { out("thread deleted timer fired\n"); ExitProcess(71); }
    }
    {
        CONTEXT captured;
        typedef VOID (WINAPI *CaptureFn)(PCONTEXT);
        CaptureFn capture = (CaptureFn)GetProcAddress(GetModuleHandleA("kernel32.dll"), "RtlCaptureContext");
        memset(&captured, 0, sizeof(captured));
        if (!capture) { out("thread capture export missing\n"); ExitProcess(72); }
        capture(&captured);
        if (captured.ContextFlags != CONTEXT_FULL || !captured.Eip || !captured.Esp ||
            captured.SegCs == 0 || captured.SegSs == 0) {
            out("thread capture context failed\n"); ExitProcess(73);
        }
    }
    {
        CONTEXT context;
        unsigned char* bytes = (unsigned char*)&context;
        for (unsigned i = 0; i < sizeof(context); ++i) bytes[i] = 0x5a;
        context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        context.Dr0 = 0; context.Dr1 = 0; context.Dr2 = 0; context.Dr3 = 0;
        context.Dr6 = 0xffff0ff0; context.Dr7 = 0x400;
        if (!SetThreadContext(GetCurrentThread(), &context) ||
            !GetThreadContext(GetCurrentThread(), &context) ||
            context.Eax != 0x5a5a5a5a || context.Eip != 0x5a5a5a5a ||
            context.ExtendedRegisters[0] != 0x5a || context.Dr7 != 0x400) {
            out("thread context groups failed\n"); ExitProcess(20);
        }
        context.ContextFlags = CONTEXT_CONTROL;
        if (SetThreadContext(GetCurrentThread(), &context) ||
            GetLastError() != ERROR_CALL_NOT_IMPLEMENTED) {
            out("thread context unsupported group failed\n"); ExitProcess(21);
        }
    }
    {
        HANDLE e = CreateEventA(0, FALSE, TRUE, 0);
        HANDLE s = CreateSemaphoreA(0, 0, 1, 0);
        HANDLE pair[2] = {e, s};
        if (!e || !s || WaitForMultipleObjects(2, pair, TRUE, 0) != WAIT_TIMEOUT ||
            WaitForSingleObject(e, 0) != WAIT_OBJECT_0) {
            out("thread wait-all consumed signal failed\n"); ExitProcess(13);
        }
        SetEvent(e);
        ReleaseSemaphore(s, 1, 0);
        if (WaitForMultipleObjects(2, pair, TRUE, 0) != WAIT_OBJECT_0 ||
            WaitForSingleObject(e, 0) != WAIT_TIMEOUT ||
            WaitForSingleObject(s, 0) != WAIT_TIMEOUT) {
            out("thread wait-all acquisition failed\n"); ExitProcess(14);
        }
        CloseHandle(e); CloseHandle(s);
    }
    {
        g_pulse_all_event = CreateEventA(0, TRUE, FALSE, 0);
        g_pulse_all_gate = CreateEventA(0, TRUE, FALSE, 0);
        g_pulse_all_ready = CreateEventA(0, TRUE, FALSE, 0);
        HANDLE worker = (g_pulse_all_event && g_pulse_all_gate && g_pulse_all_ready)
                            ? CreateThread(0, 0, pulse_all_worker, 0, 0, 0) : 0;
        if (!worker || WaitForSingleObject(g_pulse_all_ready, 1000) != WAIT_OBJECT_0) {
            out("thread wait-all pulse start failed\n"); ExitProcess(93);
        }
        Sleep(50);
        if (!PulseEvent(g_pulse_all_event)) {
            out("thread wait-all pulse failed\n"); ExitProcess(94);
        }
        Sleep(50);
        SetEvent(g_pulse_all_gate);
        if (WaitForSingleObject(worker, 2000) != WAIT_OBJECT_0 ||
            g_pulse_all_result != WAIT_TIMEOUT) {
            out("thread wait-all manual pulse latched\n"); ExitProcess(95);
        }
        CloseHandle(worker);
        CloseHandle(g_pulse_all_event);
        CloseHandle(g_pulse_all_gate);
        CloseHandle(g_pulse_all_ready);
    }
    {
        g_pulse_all_event = CreateEventA(0, FALSE, FALSE, 0);
        g_pulse_all_gate = CreateEventA(0, TRUE, FALSE, 0);
        g_pulse_all_ready = CreateEventA(0, TRUE, FALSE, 0);
        HANDLE worker = (g_pulse_all_event && g_pulse_all_gate && g_pulse_all_ready)
                            ? CreateThread(0, 0, pulse_all_worker, 0, 0, 0) : 0;
        if (!worker || WaitForSingleObject(g_pulse_all_ready, 1000) != WAIT_OBJECT_0) {
            out("thread wait-all auto pulse start failed\n"); ExitProcess(96);
        }
        Sleep(50);
        PulseEvent(g_pulse_all_event);
        Sleep(50);
        SetEvent(g_pulse_all_gate);
        if (WaitForSingleObject(worker, 2000) != WAIT_OBJECT_0 ||
            g_pulse_all_result != WAIT_TIMEOUT ||
            WaitForSingleObject(g_pulse_all_event, 0) != WAIT_TIMEOUT) {
            out("thread wait-all auto pulse leaked\n"); ExitProcess(97);
        }
        CloseHandle(worker);
        CloseHandle(g_pulse_all_event);
        CloseHandle(g_pulse_all_gate);
        CloseHandle(g_pulse_all_ready);
    }
    {
        HANDLE a = CreateEventA(0, TRUE, FALSE, "mew4g-shared-event");
        HANDLE b = CreateEventW(0, FALSE, TRUE, L"mew4g-shared-event");
        if (!a || !b || GetLastError() != ERROR_ALREADY_EXISTS ||
            WaitForSingleObject(b, 0) != WAIT_TIMEOUT || !SetEvent(a) ||
            WaitForSingleObject(b, 0) != WAIT_OBJECT_0) {
            out("thread named event failed\n"); ExitProcess(15);
        }
        CloseHandle(a);
        if (!ResetEvent(b) || WaitForSingleObject(b, 0) != WAIT_TIMEOUT) {
            out("thread named lifetime failed\n"); ExitProcess(16);
        }
        if (CreateMutexA(0, FALSE, "mew4g-shared-event") || GetLastError() != ERROR_INVALID_HANDLE) {
            out("thread named type collision failed\n"); ExitProcess(17);
        }
        HANDLE opened = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"mew4g-shared-event");
        if (!opened || !SetEvent(opened) || WaitForSingleObject(b, 0) != WAIT_OBJECT_0 ||
            OpenMutexA(MUTEX_ALL_ACCESS, FALSE, "mew4g-shared-event") ||
            GetLastError() != ERROR_INVALID_HANDLE) {
            out("thread open event failed\n"); ExitProcess(91);
        }
        CloseHandle(opened);
        CloseHandle(b);
        if (OpenEventA(EVENT_ALL_ACCESS, FALSE, "mew4g-shared-event") ||
            GetLastError() != ERROR_FILE_NOT_FOUND) {
            out("thread open missing event failed\n"); ExitProcess(92);
        }
        a = CreateSemaphoreA(0, 1, 2, "mew4g-shared-sem");
        b = CreateSemaphoreW(0, 0, 2, L"mew4g-shared-sem");
        if (!a || !b || GetLastError() != ERROR_ALREADY_EXISTS ||
            WaitForSingleObject(a, 0) != WAIT_OBJECT_0 ||
            WaitForSingleObject(b, 0) != WAIT_TIMEOUT) {
            out("thread named semaphore failed\n"); ExitProcess(18);
        }
        HANDLE c = CreateSemaphoreA(0, -1, 0, "mew4g-shared-sem");
        if (!c || GetLastError() != ERROR_ALREADY_EXISTS) {
            out("thread named semaphore ignored counts failed\n"); ExitProcess(90);
        }
        opened = OpenSemaphoreW(SEMAPHORE_ALL_ACCESS, FALSE, L"mew4g-shared-sem");
        if (!opened || !ReleaseSemaphore(opened, 1, 0) ||
            WaitForSingleObject(a, 0) != WAIT_OBJECT_0) {
            out("thread open semaphore failed\n"); ExitProcess(93);
        }
        CloseHandle(opened);
        CloseHandle(a); CloseHandle(b); CloseHandle(c);
        a = CreateMutexA(0, FALSE, "mew4g-shared-mutex");
        b = CreateMutexA(0, FALSE, "mew4g-shared-mutex");
        if (!a || !b || GetLastError() != ERROR_ALREADY_EXISTS ||
            WaitForSingleObject(a, 0) != WAIT_OBJECT_0 || !ReleaseMutex(b)) {
            out("thread named mutex failed\n"); ExitProcess(19);
        }
        opened = OpenMutexW(MUTEX_ALL_ACCESS, FALSE, L"mew4g-shared-mutex");
        if (!opened || WaitForSingleObject(opened, 0) != WAIT_OBJECT_0 || !ReleaseMutex(a)) {
            out("thread open mutex failed\n"); ExitProcess(94);
        }
        CloseHandle(opened);
        CloseHandle(a); CloseHandle(b);
    }
    g_event = CreateEventA(0, TRUE, FALSE, 0);
    if (!g_event) {
        out("thread event failed\n");
        ExitProcess(1);
    }
    InitializeCriticalSection(&g_cs);
    DWORD tid = 0;
    HANDLE thread = CreateThread(0, 0, worker, 0, 0, &tid);
    if (!thread) {
        out("thread create failed\n");
        ExitProcess(2);
    }
    if (WaitForSingleObject(g_event, 2000) != WAIT_OBJECT_0) {
        out("thread event wait failed\n");
        ExitProcess(3);
    }
    if (WaitForSingleObject(thread, 2000) != WAIT_OBJECT_0) {
        out("thread wait failed\n");
        ExitProcess(4);
    }
    DWORD code = 0;
    if (!GetExitCodeThread(thread, &code) || code != 42) {
        out("thread exit code failed\n");
        ExitProcess(5);
    }
    if (g_value != 1) {
        out("thread critical section failed\n");
        ExitProcess(6);
    }
    CloseHandle(thread);
    CloseHandle(g_event);
    DeleteCriticalSection(&g_cs);

    HANDLE queue = CreateTimerQueue();
    if (!queue || queue == INVALID_HANDLE_VALUE) {
        out("timer queue ABI failed\n"); ExitProcess(7);
    }
    g_pool_event = CreateEventA(0, FALSE, FALSE, 0);
    g_pool_done = CreateEventA(0, TRUE, FALSE, 0);
    PTP_WAIT wait = CreateThreadpoolWait(pool_wait_cb, 0, 0);
    if (!wait) { out("pool wait create failed\n"); ExitProcess(8); }
    SetThreadpoolWait(wait, g_pool_event, 0);
    SetEvent(g_pool_event);
    Sleep(100);
    SetEvent(g_pool_event);
    if (WaitForSingleObject(g_pool_done, 2000) != WAIT_OBJECT_0 || g_pool_count != 2) {
        out("pool wait rearm failed\n"); ExitProcess(9);
    }
    SetThreadpoolWait(wait, g_pool_event, 0);
    Sleep(50);
    CloseThreadpoolWait(wait);
    ResetEvent(g_pool_done);
    g_pool_count = 0;
    PTP_TIMER timer = CreateThreadpoolTimer(pool_timer_cb, 0, 0);
    FILETIME due = { (DWORD)-100000, 0xffffffff };
    if (!timer) { out("pool timer create failed\n"); ExitProcess(10); }
    SetThreadpoolTimer(timer, &due, 0, 0);
    if (WaitForSingleObject(g_pool_done, 2000) != WAIT_OBJECT_0 || g_pool_count != 2) {
        out("pool timer rearm failed\n"); ExitProcess(11);
    }
    CloseThreadpoolTimer(timer);
    ResetEvent(g_pool_done);
    PTP_WORK work = CreateThreadpoolWork(pool_work_cb, 0, 0);
    if (!work) { out("pool work create failed\n"); ExitProcess(12); }
    SubmitThreadpoolWork(work);
    if (WaitForSingleObject(g_pool_done, 2000) != WAIT_OBJECT_0) {
        out("pool work guest TLS failed\n"); ExitProcess(13);
    }
    CloseThreadpoolWork(work);
    CloseHandle(g_pool_event);
    CloseHandle(g_pool_done);

    HANDLE suspended = CreateThread(0, 0, suspend_worker, 0, CREATE_SUSPENDED, 0);
    if (!suspended || SuspendThread(suspended) != 1 || ResumeThread(suspended) != 2) {
        out("startup suspend count failed\n"); ExitProcess(14);
    }
    Sleep(30);
    if (g_suspend_started || ResumeThread(suspended) != 1) {
        out("startup suspend gate failed\n"); ExitProcess(15);
    }
    for (int i = 0; i < 200 && !g_suspend_started; ++i)
        Sleep(5);
    if (!g_suspend_started || ResumeThread(suspended) != 0) {
        out("startup resume failed\n"); ExitProcess(16);
    }
    if (SuspendThread(suspended) != (DWORD)-1 || GetLastError() != ERROR_CALL_NOT_IMPLEMENTED) {
        out("running suspend did not fail safely\n"); ExitProcess(17);
    }
    InterlockedExchange(&g_suspend_stop, 1);
    if (WaitForSingleObject(suspended, 2000) != WAIT_OBJECT_0) {
        out("thread after failed suspend did not finish\n"); ExitProcess(18);
    }
    CloseHandle(suspended);

    {
        /* Recursive ownership is released completely during the wait and
         * restored afterwards, so another thread can enter the section. */
        InitializeCriticalSection(&g_cv_cs);
        InitializeConditionVariable(&g_cv);
        g_cv_entered = 0;
        HANDLE cv_thread = CreateThread(0, 0, cv_worker, 0, 0, 0);
        EnterCriticalSection(&g_cv_cs);
        EnterCriticalSection(&g_cv_cs);
        BOOL woke = SleepConditionVariableCS(&g_cv, &g_cv_cs, 2000);
        LONG depth = g_cv_cs.RecursionCount;
        LeaveCriticalSection(&g_cv_cs);
        LeaveCriticalSection(&g_cv_cs);
        if (!cv_thread || !woke || !g_cv_entered || depth != 2 ||
            WaitForSingleObject(cv_thread, 2000) != WAIT_OBJECT_0) {
            out("cv recursive release failed\n"); ExitProcess(19);
        }
        CloseHandle(cv_thread);
        DeleteCriticalSection(&g_cv_cs);
    }

    out("threads ok\n");
    ExitProcess(0);
}
