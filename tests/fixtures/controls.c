#include <windows.h>
#include <commctrl.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static LRESULT CALLBACK mainproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    return DefWindowProcA(h, m, w, l);
}

static INT_PTR CALLBACK modalproc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    (void)w; (void)l;
    if (msg == WM_INITDIALOG) { EndDialog(hwnd, 37); return TRUE; }
    return FALSE;
}

void entry(void) {
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = (WNDPROC)mainproc;
    wc.lpszClassName = "CtrlMain";
    if (!RegisterClassA(&wc)) { out("controls main class failed\n"); ExitProcess(1); }

    HWND parent = CreateWindowExA(0, "CtrlMain", "Controls", WS_OVERLAPPEDWINDOW,
                                  0, 0, 400, 300, 0, 0, 0, 0);
    if (!parent) { out("controls parent failed\n"); ExitProcess(2); }

    HWND label = CreateWindowExA(0, "STATIC", "Label", WS_CHILD | WS_VISIBLE,
                                 10, 10, 100, 20, parent, 0, 0, 0);
    HWND button = CreateWindowExA(0, "BUTTON", "Button", WS_CHILD | WS_VISIBLE,
                                  10, 40, 100, 24, parent, 0, 0, 0);
    HWND edit = CreateWindowExA(0, "EDIT", "Text", WS_CHILD | WS_VISIBLE,
                                10, 70, 100, 24, parent, 0, 0, 0);
    if (!label || !button || !edit) {
        out("controls standard failed\n");
        ExitProcess(3);
    }

    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_WIN95_CLASSES;
    if (!InitCommonControlsEx(&icc)) { out("controls init failed\n"); ExitProcess(4); }

    HWND status = CreateWindowExA(0, "msctls_statusbar32", "Status",
                                  WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, parent, (HMENU)100, 0, 0);
    if (!status) { out("controls status failed\n"); ExitProcess(5); }

    HWND status2 = CreateStatusWindowA(0, "Status2", parent, 101);
    if (!status2) { out("controls status window failed\n"); ExitProcess(6); }

    if (GetSysColor(COLOR_WINDOW) != 0x00ffffff) {
        out("controls syscolor failed\n");
        ExitProcess(7);
    }
    if (GetSystemMetrics(SM_CXSCREEN) <= 0 || GetSystemMetrics(SM_CYCAPTION) <= 0) {
        out("controls metrics failed\n");
        ExitProcess(8);
    }

    {
        HMENU menu = CreatePopupMenu();
        struct { char text[4]; DWORD guard; } data = {{0}, 0x12345678};
        MENUITEMINFOA mi = {0};
        if (!menu || !AppendMenuA(menu, MF_STRING, 100, "abc")) {
            out("controls menu create failed\n"); ExitProcess(9);
        }
        mi.cbSize = sizeof(mi); mi.fMask = MIIM_STRING | MIIM_ID;
        mi.dwTypeData = data.text; mi.cch = sizeof(data.text);
        if (!GetMenuItemInfoA(menu, 100, FALSE, &mi) || lstrcmpA(data.text, "abc") ||
            data.guard != 0x12345678 || mi.wID != 100 || mi.cch != 3) {
            out("controls menu info failed\n"); ExitProcess(10);
        }
        DestroyMenu(menu);
        DLGTEMPLATE dlg = {WS_POPUP, 0, 0, 0, 0, 100, 50};
        if (DialogBoxIndirectParamA(0, &dlg, parent, modalproc, 0) != 37) {
            out("controls modal result failed\n"); ExitProcess(11);
        }
    }
    DestroyWindow(status2);
    DestroyWindow(status);
    DestroyWindow(edit);
    DestroyWindow(button);
    DestroyWindow(label);
    DestroyWindow(parent);
    out("controls ok\n");
    ExitProcess(0);
}
