#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcA;
    wc.lpszClassName = "DibClass";
    RegisterClassA(&wc);
    HWND h = CreateWindowExA(0, "DibClass", "Dib", WS_OVERLAPPEDWINDOW, 0, 0, 320, 240,
                             0, 0, 0, 0);
    if (!h) { out("dib window failed\n"); ExitProcess(1); }
    HDC win = GetDC(h);
    HDC mem = CreateCompatibleDC(win);
    if (!win || !mem) { out("dib dc failed\n"); ExitProcess(2); }

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = 64;
    bmi.bmiHeader.biHeight = -64;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = 0;
    HBITMAP dib = CreateDIBSection(mem, &bmi, DIB_RGB_COLORS, &bits, 0, 0);
    if (!dib || !bits) { out("dib section failed\n"); ExitProcess(3); }
    DWORD* px = (DWORD*)bits;
    for (int i = 0; i < 64 * 64; i++)
        px[i] = 0x00204080; // 0x00BBGGRR -> red-ish

    HBITMAP old = (HBITMAP)SelectObject(mem, dib);
    if (!BitBlt(win, 10, 10, 64, 64, mem, 0, 0, SRCCOPY)) {
        out("dib blt failed\n"); ExitProcess(4);
    }
    if (GetPixel(win, 10, 10) != RGB(0x20, 0x40, 0x80)) {
        out("dib pixel failed\n"); ExitProcess(5);
    }

    BITMAP bm;
    if (GetObjectA(dib, sizeof(bm), &bm) != sizeof(bm) || bm.bmWidth != 64 ||
        bm.bmHeight != 64) {
        out("dib object failed\n"); ExitProcess(6);
    }

    static DWORD readback[64 * 64];
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = 64;
    bmi.bmiHeader.biHeight = -64;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    if (GetDIBits(mem, dib, 0, 64, readback, &bmi, DIB_RGB_COLORS) != 64 ||
        readback[0] != 0x00204080) {
        out("dib readback failed\n"); ExitProcess(7);
    }

    /* 32-bpp BI_RGB alpha must survive the GDI decode/encode round trip:
     * guest-written *ppvBits alpha is what AlphaBlend-style consumers use. */
    px[0] = 0x80123456;
    {
        HDC src = CreateCompatibleDC(win);
        HDC dst = CreateCompatibleDC(win);
        HBITMAP target = CreateCompatibleBitmap(win, 4, 4);
        if (!src || !dst || !target) {
            out("dib alpha setup failed\n");
            ExitProcess(11);
        }
        HBITMAP previous = (HBITMAP)SelectObject(dst, target);
        if (!BitBlt(dst, 0, 0, 4, 4, mem, 0, 0, SRCCOPY)) {
            out("dib alpha blt failed\n");
            ExitProcess(12);
        }
        BITMAPINFO b2;
        memset(&b2, 0, sizeof(b2));
        b2.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        b2.bmiHeader.biWidth = 4;
        b2.bmiHeader.biHeight = -4;
        b2.bmiHeader.biPlanes = 1;
        b2.bmiHeader.biBitCount = 32;
        DWORD alpha_out[16] = {0};
        if (GetDIBits(dst, target, 0, 4, alpha_out, &b2, DIB_RGB_COLORS) != 4 ||
            alpha_out[0] != 0x80123456) {
            out("dib alpha roundtrip failed\n");
            ExitProcess(13);
        }
        SelectObject(dst, previous);
        DeleteObject(target);
        DeleteDC(src);
        DeleteDC(dst);
    }

    HDC mem2 = CreateCompatibleDC(win);
    HBITMAP compat = CreateCompatibleBitmap(win, 32, 32);
    SelectObject(mem2, compat);
    SetPixel(mem2, 1, 1, 0x0000ff00);
    if (GetPixel(mem2, 1, 1) != RGB(0, 255, 0)) {
        out("dib compat failed\n"); ExitProcess(8);
    }
    SetPixel(mem2, 2, 2, RGB(255, 255, 255));
    SetPixel(mem2, 3, 3, RGB(255, 0, 0));
    if (GetPixel(mem2, 2, 2) != RGB(255, 255, 255) ||
        GetPixel(mem2, 3, 3) != RGB(255, 0, 0)) {
        out("dib colorref failed\n"); ExitProcess(9);
    }
    bmi.bmiHeader.biWidth = 0x40000000;
    bmi.bmiHeader.biHeight = 4;
    if (CreateDIBSection(mem2, &bmi, DIB_RGB_COLORS, &bits, 0, 0)) {
        out("dib overflow accepted\n"); ExitProcess(10);
    }
    {
        BITMAPINFO bi;
        memset(&bi, 0, sizeof(bi));
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = 2;
        bi.bmiHeader.biHeight = 2;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_BITFIELDS;
        ((DWORD*)bi.bmiColors)[0] = 0x00ff0000;
        ((DWORD*)bi.bmiColors)[1] = 0x0000ff00;
        ((DWORD*)bi.bmiColors)[2] = 0x000000ff;
        void* bbits = 0;
        HBITMAP bd = CreateDIBSection(mem2, &bi, DIB_RGB_COLORS, &bbits, 0, 0);
        BITMAPINFO q;
        memset(&q, 0, sizeof(q));
        q.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        q.bmiHeader.biWidth = 2;
        q.bmiHeader.biHeight = 2;
        q.bmiHeader.biBitCount = 0;
        if (!bd || !bbits || GetDIBits(mem2, bd, 0, 0, 0, &q, DIB_RGB_COLORS) == 0 ||
            q.bmiHeader.biCompression != BI_BITFIELDS ||
            ((DWORD*)q.bmiColors)[0] != 0x00ff0000 ||
            ((DWORD*)q.bmiColors)[1] != 0x0000ff00 ||
            ((DWORD*)q.bmiColors)[2] != 0x000000ff) {
            out("dib bitfields query failed\n"); ExitProcess(14);
        }
        DeleteObject(bd);
    }
    DeleteObject(compat);
    DeleteDC(mem2);

    SelectObject(mem, old);
    DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(h, win);
    DestroyWindow(h);
    out("dib ok\n");
    ExitProcess(0);
}
