#include <windows.h>

static HWND g_win;
static HANDLE g_ready;
static DWORD g_owner;
static volatile DWORD g_message_thread;
static volatile int g_creation_stage;
static volatile int g_in_send_message;
static volatile int g_text_set;
static volatile int g_text_roundtrip;

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static LRESULT CALLBACK winproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
        if (!cs || cs->lpCreateParams != (void*)0x1234 ||
            !cs->lpszName || lstrcmpW(cs->lpszName, L"threadwin") != 0 ||
            !cs->lpszClass || lstrcmpW(cs->lpszClass, L"ThreadWinClass") != 0)
            return FALSE;
        g_creation_stage = 1;
        return TRUE;
    }
    if (msg == WM_CREATE) {
        if (g_creation_stage != 1) return -1;
        g_creation_stage = 2;
        return 0;
    }
    if (msg == WM_SETTEXT) {
        if (lp && lstrcmpW((const WCHAR*)lp, L"renamed") == 0)
            g_text_set = 1;
        return DefWindowProcW(h, msg, wp, lp);
    }
    if (msg == WM_USER + 1) {
        g_message_thread = GetCurrentThreadId();
        g_in_send_message = InSendMessage();
        return 42;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static DWORD WINAPI worker(void* arg) {
    (void)arg;
    g_owner = GetCurrentThreadId();
    g_win = CreateWindowExW(0, L"ThreadWinClass", L"threadwin",
                            WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 200, 120, 0, 0,
                            GetModuleHandleW(0), (void*)0x1234);
    if (g_win) {
        WCHAR title[32];
        g_text_roundtrip = SetWindowTextW(g_win, L"renamed") && g_text_set &&
                           GetWindowTextW(g_win, title, 32) == 7 &&
                           lstrcmpW(title, L"renamed") == 0;
    }
    SetEvent(g_ready);
    if (!g_win) return 1;
    MSG msg;
    while (GetMessageW(&msg, 0, 0, 0) > 0) DispatchMessageW(&msg);
    return 0;
}

void entry(void) {
    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = winproc;
    wc.hInstance = GetModuleHandleW(0);
    wc.lpszClassName = L"ThreadWinClass";
    if (!RegisterClassW(&wc)) {
        out("threadwin register failed\n");
        ExitProcess(1);
    }

    g_ready = CreateEventA(0, TRUE, FALSE, 0);
    DWORD tid = 0;
    HANDLE t = CreateThread(0, 0, worker, 0, 0, &tid);
    if (!t) {
        out("threadwin create failed\n");
        ExitProcess(2);
    }
    if (WaitForSingleObject(g_ready, 2000) != WAIT_OBJECT_0 || !g_win ||
        g_creation_stage != 2 || InSendMessage() ||
        SendMessageW(g_win, WM_USER + 1, 0, 0) != 42 ||
        g_in_send_message != TRUE ||
        g_message_thread != tid || g_message_thread != g_owner || !g_text_roundtrip) {
        out("threadwin cross-thread send failed\n"); ExitProcess(5);
    }
    PostThreadMessageW(tid, WM_QUIT, 0, 0);
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    CloseHandle(g_ready);

    if (!g_win) {
        out("threadwin window failed\n");
        ExitProcess(3);
    }
    // Windows destroys the thread's window when the thread terminates.
    if (IsWindow(g_win)) {
        out("threadwin window leaked\n");
        ExitProcess(4);
    }
    out("threadwin ok\n");
    ExitProcess(0);
}
