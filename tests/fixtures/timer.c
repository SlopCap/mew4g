#include <windows.h>

static int g_fired = 0;
static int g_callback_fired = 0;
static void CALLBACK timer_callback(HWND hwnd, UINT msg, UINT_PTR id, DWORD ticks) {
    (void)hwnd; (void)msg; (void)id; (void)ticks;
    ++g_callback_fired;
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_TIMER) {
        g_fired = 1;
        KillTimer(h, (UINT_PTR)w);
        DestroyWindow(h);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    {
        MSG pending;
        HANDLE event = CreateEventA(0, TRUE, FALSE, 0);
        // Ensure the calling thread has a message queue.
        PeekMessageA(&pending, 0, 0, 0, PM_NOREMOVE);
        if (!event || !PostThreadMessageA(GetCurrentThreadId(), WM_USER + 7, 0, 0) ||
            MsgWaitForMultipleObjects(0, 0, FALSE, 0, QS_KEY) != WAIT_TIMEOUT ||
            MsgWaitForMultipleObjects(1, &event, TRUE, 0, QS_POSTMESSAGE) != WAIT_TIMEOUT ||
            MsgWaitForMultipleObjects(0, 0, FALSE, 0, QS_POSTMESSAGE) != WAIT_OBJECT_0 ||
            MsgWaitForMultipleObjects(0, 0, FALSE, 0, QS_POSTMESSAGE) != WAIT_TIMEOUT ||
            MsgWaitForMultipleObjectsEx(0, 0, 0, QS_POSTMESSAGE, MWMO_INPUTAVAILABLE) != WAIT_OBJECT_0 ||
            !PeekMessageA(&pending, 0, WM_USER + 7, WM_USER + 7, PM_REMOVE)) {
            out("message wait semantics failed\n"); ExitProcess(8);
        }
        CloseHandle(event);
    }
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = (WNDPROC)proc;
    wc.lpszClassName = "TimerClass";
    if (!RegisterClassA(&wc)) { out("timer class failed\n"); ExitProcess(1); }
    HWND h = CreateWindowExA(0, "TimerClass", "Timer", WS_OVERLAPPEDWINDOW, 0, 0, 200,
                             100, 0, 0, 0, 0);
    if (!h) { out("timer window failed\n"); ExitProcess(2); }
    MSG msg;
    UINT_PTR cb = SetTimer(0, 0, 20, timer_callback);
    if (!cb) { out("timer callback set failed\n"); ExitProcess(5); }
    Sleep(60);
    if (!PeekMessageA(&msg, 0, WM_TIMER, WM_TIMER, PM_REMOVE) ||
        msg.message != WM_TIMER || !msg.lParam || g_callback_fired) {
        out("timer callback queue failed\n"); ExitProcess(6);
    }
    DispatchMessageA(&msg);
    if (g_callback_fired != 1 || !KillTimer(0, cb)) {
        out("timer callback dispatch failed\n"); ExitProcess(7);
    }
    if (!SetTimer(h, 1, 50, 0)) { out("timer set failed\n"); ExitProcess(3); }
    while (GetMessageA(&msg, 0, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    if (!g_fired) { out("timer not fired\n"); ExitProcess(4); }
    out("timer ok\n");
    ExitProcess(0);
}
