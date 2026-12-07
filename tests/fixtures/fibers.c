#include <windows.h>
#include <tlhelp32.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static void fail(const char* s, DWORD code) {
    out(s);
    ExitProcess(code);
}

// --- fibers ---------------------------------------------------------------

static void* g_main_fiber;
static void* g_fiber_a;
static void* g_fiber_b;
static void* g_fiber_ex;

static int g_order[8];
static int g_steps;
static int g_param_a;
static int g_param_b;
static int g_param_ex;
static DWORD_PTR g_stack_a;
static DWORD_PTR g_stack_b;
static int g_scratch_ok;
static DWORD g_fls;
static DWORD g_fls_other;
static volatile LONG g_fls_callbacks;
static volatile LONG g_fls_reentrant;
static VOID WINAPI fls_reentrant_callback(void* value) {
    if (value == (void*)64 && FlsSetValue(g_fls_other, (void*)128))
        InterlockedOr(&g_fls_reentrant, 1);
}
static VOID WINAPI fls_other_callback(void* value) {
    if (value == (void*)128) InterlockedOr(&g_fls_reentrant, 2);
}
static VOID WINAPI fls_process_callback(void* value) {
    if (value == (void*)256) out("fibers toolhelp ok\n");
}
static DWORD WINAPI fls_reentrant_worker(void* unused) {
    (void)unused;
    return FlsSetValue(g_fls, (void*)64) ? 0 : 1;
}
static VOID WINAPI fls_callback(void* value) {
    InterlockedOr(&g_fls_callbacks, (LONG)(LONG_PTR)value);
}
static DWORD WINAPI fls_worker(void* param) {
    if (!FlsSetValue(g_fls, param)) return 1;
    if (param == (void*)16) ExitThread(0);
    return 0;
}

// Fiber routines must never return: a returning fiber routine ends the thread.
static VOID WINAPI fiber_a(void* param) {
    volatile unsigned char scratch[2048];
    volatile int local = 0x5a5a;
    if (FlsGetValue(g_fls) || !FlsSetValue(g_fls, (void*)2))
        fail("fls: fiber a initial value failed\n", 82);
    g_param_a = (int)(INT_PTR)param;
    g_stack_a = (DWORD_PTR)&local;
    for (int i = 0; i < (int)sizeof(scratch); i++)
        scratch[i] = (unsigned char)(i * 7 + 3);
    g_order[g_steps++] = 1;
    SwitchToFiber(g_fiber_b);
    // Resumed by the main fiber: this stack and FLS must survive.
    if (FlsGetValue(g_fls) != (void*)2)
        fail("fls: fiber a value lost\n", 83);
    int ok = local == 0x5a5a;
    for (int i = 0; i < (int)sizeof(scratch) && ok; i++) {
        if (scratch[i] != (unsigned char)(i * 7 + 3))
            ok = 0;
    }
    g_scratch_ok = ok;
    g_order[g_steps++] = 3;
    for (;;)
        SwitchToFiber(g_main_fiber);
}

static VOID WINAPI fiber_b(void* param) {
    volatile int local = 0xa5a5;
    if (FlsGetValue(g_fls) || !FlsSetValue(g_fls, (void*)4))
        fail("fls: fiber b initial value failed\n", 84);
    g_param_b = (int)(INT_PTR)param;
    g_stack_b = (DWORD_PTR)&local;
    g_order[g_steps++] = 2;
    for (;;)
        SwitchToFiber(g_main_fiber);
}

static VOID WINAPI fiber_ex_proc(void* param) {
    g_param_ex = (int)(INT_PTR)param;
    g_order[g_steps++] = 4;
    for (;;)
        SwitchToFiber(g_main_fiber);
}

static DWORD_PTR distance(DWORD_PTR a, DWORD_PTR b) {
    return a > b ? a - b : b - a;
}

static void fiber_tests(void) {
    g_fls = FlsAlloc(fls_callback);
    if (!g_fls || g_fls == FLS_OUT_OF_INDEXES || !FlsSetValue(g_fls, (void*)1))
        fail("fls: allocation failed\n", 85);
    g_main_fiber = ConvertThreadToFiber((void*)0x1234);
    if (!g_main_fiber)
        fail("fibers: convert thread failed\n", 10);
    if (!IsThreadAFiber())
        fail("fibers: thread not a fiber after convert\n", 11);

    g_fiber_a = CreateFiber(0, fiber_a, (void*)0xa1);
    g_fiber_b = CreateFiber(0, fiber_b, (void*)0xb2);
    if (!g_fiber_a || !g_fiber_b)
        fail("fibers: CreateFiber failed\n", 12);

    volatile int main_local = 0x1234;
    g_order[g_steps++] = 0;
    SwitchToFiber(g_fiber_a); // a -> b -> main
    if (FlsGetValue(g_fls) != (void*)1)
        fail("fls: main value lost\n", 86);
    if (g_steps != 3 || g_order[0] != 0 || g_order[1] != 1 || g_order[2] != 2)
        fail("fibers: first switch sequence wrong\n", 13);
    SwitchToFiber(g_fiber_a); // resume a, which switches back
    if (g_steps != 4 || g_order[3] != 3)
        fail("fibers: resume sequence wrong\n", 14);
    if (main_local != 0x1234)
        fail("fibers: main stack clobbered\n", 15);
    if (g_param_a != 0xa1 || g_param_b != 0xb2)
        fail("fibers: fiber parameter wrong\n", 16);
    if (!g_scratch_ok)
        fail("fibers: fiber stack contents lost\n", 17);

    g_fiber_ex = CreateFiberEx(0, 256 * 1024, 0, fiber_ex_proc, (void*)0xc3);
    if (!g_fiber_ex)
        fail("fibers: CreateFiberEx failed\n", 18);
    SwitchToFiber(g_fiber_ex);
    if (g_steps != 5 || g_order[4] != 4 || g_param_ex != 0xc3)
        fail("fibers: CreateFiberEx switch failed\n", 19);

    if (distance(g_stack_a, g_stack_b) < 64 * 1024)
        fail("fibers: fibers share a stack\n", 20);

    DeleteFiber(g_fiber_a);
    if (g_fls_callbacks != 2)
        fail("fls: deletion callback failed\n", 87);
    if (!FlsFree(g_fls) || g_fls_callbacks != 7)
        fail("fls: free callbacks failed\n", 88);
    SetLastError(0);
    if (FlsGetValue(g_fls) || GetLastError() != ERROR_INVALID_PARAMETER)
        fail("fls: freed index accepted\n", 89);
    DeleteFiber(g_fiber_b);
    DeleteFiber(g_fiber_ex);
    DeleteFiber(NULL); // documented no-op

    g_fls = FlsAlloc(fls_callback);
    if (g_fls == FLS_OUT_OF_INDEXES || !FlsSetValue(g_fls, (void*)8) ||
        !ConvertFiberToThread() || FlsGetValue(g_fls) != (void*)8)
        fail("fls: conversion value lost\n", 90);
    HANDLE thread = CreateThread(0, 0, fls_worker, (void*)16, 0, 0);
    if (!thread || WaitForSingleObject(thread, 5000) != WAIT_OBJECT_0 ||
        !(g_fls_callbacks & 16) || !CloseHandle(thread))
        fail("fls: explicit thread exit callback failed\n", 91);
    thread = CreateThread(0, 0, fls_worker, (void*)32, 0, 0);
    if (!thread || WaitForSingleObject(thread, 5000) != WAIT_OBJECT_0 ||
        !(g_fls_callbacks & 32) || !CloseHandle(thread))
        fail("fls: returned thread callback failed\n", 92);
    if (!FlsFree(g_fls) || !(g_fls_callbacks & 8))
        fail("fls: thread free callback failed\n", 93);
    g_fls = FlsAlloc(fls_reentrant_callback);
    g_fls_other = FlsAlloc(fls_other_callback);
    thread = CreateThread(0, 0, fls_reentrant_worker, 0, 0, 0);
    if (g_fls == FLS_OUT_OF_INDEXES || g_fls_other == FLS_OUT_OF_INDEXES ||
        !thread || WaitForSingleObject(thread, 5000) != WAIT_OBJECT_0 ||
        g_fls_reentrant != 3 || !CloseHandle(thread) ||
        !FlsFree(g_fls) || !FlsFree(g_fls_other))
        fail("fls: reentrant callback failed\n", 94);
    if (IsThreadAFiber())
        fail("fibers: thread still a fiber\n", 22);
    if (!ConvertThreadToFiberEx((void*)0x77, 0))
        fail("fibers: ConvertThreadToFiberEx failed\n", 23);
    if (!IsThreadAFiber())
        fail("fibers: ex convert did not make a fiber\n", 24);
    if (!ConvertFiberToThread())
        fail("fibers: second ConvertFiberToThread failed\n", 25);
}

// --- Toolhelp32 snapshots -------------------------------------------------

static HANDLE g_worker_started;
static HANDLE g_worker_release;
static DWORD g_worker_tid;

static DWORD WINAPI worker(void* param) {
    (void)param;
    SetEvent(g_worker_started);
    WaitForSingleObject(g_worker_release, INFINITE);
    return 7;
}

static const char g_probe[] = "toolhelp probe";

static int wide_equals_ascii(const WCHAR* w, const char* a) {
    while (*w && *a) {
        if (*w != (WCHAR)(unsigned char)*a)
            return 0;
        w++;
        a++;
    }
    return *w == 0 && *a == 0;
}

static const char* base_name(const char* path) {
    const char* base = path;
    for (const char* p = path; *p; p++) {
        if (*p == '\\' || *p == '/')
            base = p + 1;
    }
    return base;
}

static void toolhelp_tests(void) {
    g_worker_started = CreateEventA(0, TRUE, FALSE, 0);
    g_worker_release = CreateEventA(0, TRUE, FALSE, 0);
    if (!g_worker_started || !g_worker_release)
        fail("toolhelp: event create failed\n", 30);
    HANDLE worker_thread = CreateThread(0, 0, worker, 0, 0, &g_worker_tid);
    if (!worker_thread)
        fail("toolhelp: worker thread create failed\n", 31);
    if (WaitForSingleObject(g_worker_started, 5000) != WAIT_OBJECT_0)
        fail("toolhelp: worker did not start\n", 32);

    char exe_path[MAX_PATH];
    DWORD exe_len = GetModuleFileNameA(0, exe_path, sizeof(exe_path));
    if (!exe_len)
        fail("toolhelp: GetModuleFileNameA failed\n", 33);

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPALL, 0);
    if (snap == INVALID_HANDLE_VALUE)
        fail("toolhelp: snapshot create failed\n", 34);

    // Threads: the main thread plus the blocked worker.
    THREADENTRY32 te;
    te.dwSize = sizeof(te);
    DWORD thread_count = 0;
    int saw_main = 0, saw_worker = 0;
    if (!Thread32First(snap, &te))
        fail("toolhelp: Thread32First failed\n", 35);
    do {
        if (te.th32OwnerProcessID != 1)
            fail("toolhelp: thread owner pid wrong\n", 36);
        if (te.th32ThreadID == GetCurrentThreadId())
            saw_main = 1;
        if (te.th32ThreadID == g_worker_tid)
            saw_worker = 1;
        thread_count++;
        te.dwSize = sizeof(te);
    } while (Thread32Next(snap, &te));
    if (GetLastError() != ERROR_NO_MORE_FILES)
        fail("toolhelp: Thread32Next error wrong\n", 37);
    if (!saw_main || !saw_worker)
        fail("toolhelp: thread list missing a thread\n", 38);
    if (thread_count != 2)
        fail("toolhelp: unexpected thread count\n", 39);

    // Processes: one emulated process, pid 1, named after the fixture.
    PROCESSENTRY32 pe;
    pe.dwSize = sizeof(pe);
    if (!Process32First(snap, &pe))
        fail("toolhelp: Process32First failed\n", 40);
    if (pe.th32ProcessID != 1)
        fail("toolhelp: process pid wrong\n", 41);
    if (pe.cntThreads != thread_count)
        fail("toolhelp: process thread count wrong\n", 42);
    if (lstrcmpiA(pe.szExeFile, base_name(exe_path)) != 0)
        fail("toolhelp: process exe name wrong\n", 43);
    PROCESSENTRY32 pe_next;
    pe_next.dwSize = sizeof(pe_next);
    if (Process32Next(snap, &pe_next))
        fail("toolhelp: second process returned\n", 44);
    if (GetLastError() != ERROR_NO_MORE_FILES)
        fail("toolhelp: Process32Next error wrong\n", 45);

    // Wide process entry matches the ANSI one.
    PROCESSENTRY32W pew;
    pew.dwSize = sizeof(pew);
    if (!Process32FirstW(snap, &pew))
        fail("toolhelp: Process32FirstW failed\n", 46);
    if (pew.th32ProcessID != 1 || pew.cntThreads != thread_count)
        fail("toolhelp: wide process fields wrong\n", 47);
    if (!wide_equals_ascii(pew.szExeFile, pe.szExeFile))
        fail("toolhelp: wide process name wrong\n", 48);

    // Modules: the main image and kernel32, with usable bases and sizes.
    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    HMODULE main_module = GetModuleHandleA(0);
    if (!k32 || !main_module)
        fail("toolhelp: module handles missing\n", 49);
    MODULEENTRY32 me;
    me.dwSize = sizeof(me);
    DWORD module_count = 0;
    int saw_exe = 0, saw_k32 = 0;
    if (!Module32First(snap, &me))
        fail("toolhelp: Module32First failed\n", 50);
    do {
        if (!me.szModule[0] || !me.szExePath[0] || !me.modBaseSize)
            fail("toolhelp: module entry empty\n", 51);
        if (me.modBaseAddr == (BYTE*)main_module) {
            saw_exe = 1;
            if (lstrcmpiA(me.szModule, base_name(exe_path)) != 0)
                fail("toolhelp: exe module name wrong\n", 52);
        }
        if (me.modBaseAddr == (BYTE*)k32) {
            saw_k32 = 1;
            if (lstrcmpiA(me.szModule, "kernel32.dll") != 0)
                fail("toolhelp: kernel32 module name wrong\n", 53);
        }
        module_count++;
        me.dwSize = sizeof(me);
    } while (Module32Next(snap, &me));
    if (GetLastError() != ERROR_NO_MORE_FILES)
        fail("toolhelp: Module32Next error wrong\n", 54);
    if (!saw_exe || !saw_k32 || module_count < 2)
        fail("toolhelp: module list incomplete\n", 55);

    // Wide module walk finds kernel32 with the same base.
    MODULEENTRY32W mew;
    mew.dwSize = sizeof(mew);
    int saw_k32w = 0;
    if (!Module32FirstW(snap, &mew))
        fail("toolhelp: Module32FirstW failed\n", 56);
    do {
        if (mew.modBaseAddr == (BYTE*)k32) {
            if (!wide_equals_ascii(mew.szModule, "kernel32.dll"))
                fail("toolhelp: wide kernel32 name wrong\n", 57);
            if (!mew.szExePath[0])
                fail("toolhelp: wide module path empty\n", 58);
            saw_k32w = 1;
        }
        mew.dwSize = sizeof(mew);
    } while (Module32NextW(snap, &mew));
    if (!saw_k32w)
        fail("toolhelp: wide module list incomplete\n", 59);

    // Heap list: the process heap, then exhaustion.
    HEAPLIST32 hl;
    hl.dwSize = sizeof(hl);
    if (!Heap32ListFirst(snap, &hl))
        fail("toolhelp: Heap32ListFirst failed\n", 60);
    if (hl.th32ProcessID != 1)
        fail("toolhelp: heap list pid wrong\n", 61);
    HEAPENTRY32 he;
    he.dwSize = sizeof(he);
    if (Heap32First(&he, 1, hl.th32HeapID)) {
        while (Heap32Next(&he)) {
        }
        if (GetLastError() != ERROR_NO_MORE_FILES)
            fail("toolhelp: Heap32Next error wrong\n", 62);
    } else if (GetLastError() != ERROR_NO_MORE_FILES) {
        fail("toolhelp: Heap32First error wrong\n", 63);
    }
    HEAPLIST32 hl_next;
    hl_next.dwSize = sizeof(hl_next);
    if (Heap32ListNext(snap, &hl_next))
        fail("toolhelp: second heap list returned\n", 64);
    if (GetLastError() != ERROR_NO_MORE_FILES)
        fail("toolhelp: Heap32ListNext error wrong\n", 65);

    // Cross-process read of our own memory.
    char buf[32];
    DWORD read = 0;
    if (!Toolhelp32ReadProcessMemory(1, g_probe, buf, sizeof(g_probe), &read))
        fail("toolhelp: ReadProcessMemory failed\n", 66);
    if (read != sizeof(g_probe) || lstrcmpA(buf, g_probe) != 0)
        fail("toolhelp: ReadProcessMemory data wrong\n", 67);
    if (Toolhelp32ReadProcessMemory(999, g_probe, buf, sizeof(buf), &read))
        fail("toolhelp: read of bad pid succeeded\n", 68);
    if (GetLastError() != ERROR_INVALID_PARAMETER)
        fail("toolhelp: read of bad pid error wrong\n", 69);

    // Invalid snapshot requests and mismatched entry queries.
    if (CreateToolhelp32Snapshot(0, 0) != INVALID_HANDLE_VALUE)
        fail("toolhelp: empty snapshot accepted\n", 70);
    if (GetLastError() != ERROR_INVALID_PARAMETER)
        fail("toolhelp: empty snapshot error wrong\n", 71);
    if (CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 4242) != INVALID_HANDLE_VALUE)
        fail("toolhelp: foreign pid snapshot accepted\n", 72);

    HANDLE psnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (psnap == INVALID_HANDLE_VALUE)
        fail("toolhelp: process-only snapshot failed\n", 73);
    THREADENTRY32 te_bad;
    te_bad.dwSize = sizeof(te_bad);
    if (Thread32First(psnap, &te_bad))
        fail("toolhelp: thread entry in process snapshot\n", 74);
    if (GetLastError() != ERROR_INVALID_PARAMETER)
        fail("toolhelp: mismatched entry error wrong\n", 75);
    if (!CloseHandle(psnap))
        fail("toolhelp: CloseHandle snapshot failed\n", 76);

    // MinGW's import library has no CloseToolhelp32Snapshot, so bind it by
    // name; this also checks that the export is installed.
    typedef BOOL(WINAPI * CloseSnapshotFn)(DWORD);
    CloseSnapshotFn close_snapshot = (CloseSnapshotFn)(void*)GetProcAddress(
        GetModuleHandleA("kernel32.dll"), "CloseToolhelp32Snapshot");
    if (!close_snapshot)
        fail("toolhelp: CloseToolhelp32Snapshot missing\n", 77);
    HANDLE event = CreateEventA(0, TRUE, FALSE, 0);
    if (!event || close_snapshot((DWORD)(DWORD_PTR)event) || !SetEvent(event) ||
        WaitForSingleObject(event, 0) != WAIT_OBJECT_0 || !CloseHandle(event))
        fail("toolhelp: wrong-type close damaged event\n", 81);
    if (!close_snapshot((DWORD)(DWORD_PTR)snap))
        fail("toolhelp: snapshot close failed\n", 78);

    SetEvent(g_worker_release);
    if (WaitForSingleObject(worker_thread, 5000) != WAIT_OBJECT_0)
        fail("toolhelp: worker did not finish\n", 79);
    DWORD exit_code = 0;
    if (!GetExitCodeThread(worker_thread, &exit_code) || exit_code != 7)
        fail("toolhelp: worker exit code wrong\n", 80);
    CloseHandle(worker_thread);
    CloseHandle(g_worker_started);
    CloseHandle(g_worker_release);
}

void entry(void) {
    fiber_tests();
    toolhelp_tests();
    DWORD process_fls = FlsAlloc(fls_process_callback);
    if (process_fls == FLS_OUT_OF_INDEXES || !FlsSetValue(process_fls, (void*)256))
        fail("fls: process callback setup failed\n", 95);
    ExitProcess(0);
}
