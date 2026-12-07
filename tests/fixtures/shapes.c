#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcA;
    wc.lpszClassName = "ShapeClass";
    RegisterClassA(&wc);
    HWND h = CreateWindowExA(0, "ShapeClass", "Shapes", WS_OVERLAPPEDWINDOW, 0, 0, 320,
                             240, 0, 0, 0, 0);
    if (!h) { out("shapes window failed\n"); ExitProcess(1); }
    HDC dc = GetDC(h);
    if (!dc) { out("shapes dc failed\n"); ExitProcess(2); }

    {
        RECT a = {0, 0, 10, 10}, b = {20, 20, 30, 30}, result;
        if (!SubtractRect(&result, &a, &b) || result.right != 10 ||
            SubtractRect(&result, &a, &a) || result.right != 0) {
            out("shapes subtract rect failed\n"); ExitProcess(9);
        }
    }
    HRGN ellipse = CreateEllipticRgn(0, 0, 20, 20);
    if (!ellipse || PtInRegion(ellipse, 0, 0) || !PtInRegion(ellipse, 10, 10) ||
        !PtInRegion(ellipse, 10, 0) || PtInRegion(ellipse, 20, 10)) {
        out("shapes elliptic region failed\n"); ExitProcess(10);
    }
    DeleteObject(ellipse);
    HBRUSH red = CreateSolidBrush(RGB(255, 0, 0));
    RECT r = {10, 10, 60, 60};
    if (!red || !FillRect(dc, &r, red)) { out("shapes fill failed\n"); ExitProcess(3); }
    if (GetPixel(dc, 20, 20) != 0x000000ffu) { out("shapes fill pixel failed\n"); ExitProcess(4); }

    HBRUSH green = CreateSolidBrush(RGB(0, 255, 0));
    HPEN black = CreatePen(PS_SOLID, 1, RGB(0, 0, 0));
    SelectObject(dc, green);
    SelectObject(dc, black);
    if (!Rectangle(dc, 80, 10, 140, 70)) { out("shapes rect failed\n"); ExitProcess(5); }
    if (GetPixel(dc, 100, 40) != 0x0000ff00u) { out("shapes rect pixel failed\n"); ExitProcess(6); }

    HPEN blue = CreatePen(PS_SOLID, 1, RGB(0, 0, 255));
    SelectObject(dc, blue);
    if (!MoveToEx(dc, 10, 100, 0) || !LineTo(dc, 100, 100)) {
        out("shapes line failed\n"); ExitProcess(7);
    }
    if (GetPixel(dc, 50, 100) != 0x00ff0000u) { out("shapes line pixel failed\n"); ExitProcess(8); }

    DeleteObject(blue);
    DeleteObject(black);
    DeleteObject(green);
    DeleteObject(red);
    ReleaseDC(h, dc);
    DestroyWindow(h);
    out("shapes ok\n");
    ExitProcess(0);
}
