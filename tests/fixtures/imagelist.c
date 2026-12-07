#include <windows.h>
#include <commctrl.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static void out_hex(const char* label, DWORD v) {
    char b[80];
    int n = 0;
    while (*label)
        b[n++] = *label++;
    for (int i = 28; i >= 0; i -= 4) {
        unsigned d = (v >> i) & 0xfu;
        b[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
    }
    b[n++] = '\n';
    b[n] = 0;
    out(b);
}

void entry(void) {
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcA;
    wc.lpszClassName = "ImageListClass";
    RegisterClassA(&wc);
    HWND h = CreateWindowExA(0, "ImageListClass", "ImageList", WS_OVERLAPPEDWINDOW,
                             0, 0, 200, 120, 0, 0, 0, 0);
    if (!h) { out("imagelist window failed\n"); ExitProcess(1); }
    HDC dc = GetDC(h);
    if (!dc) { out("imagelist dc failed\n"); ExitProcess(2); }

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = 16;
    bmi.bmiHeader.biHeight = -16;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = 0;
    HBITMAP bm = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, 0, 0);
    if (!bm || !bits) { out("imagelist bitmap failed\n"); ExitProcess(3); }
    DWORD* px = (DWORD*)bits;
    for (int i = 0; i < 16 * 16; i++)
        px[i] = 0x000000FFu; // red

    HIMAGELIST il = ImageList_Create(16, 16, ILC_COLOR32, 1, 1);
    if (!il || ImageList_Add(il, bm, 0) != 0) {
        out("imagelist add failed\n");
        ExitProcess(4);
    }
    /* The list owns a copy of the image, so deleting the source bitmap must
     * not invalidate it. */
    if (!DeleteObject(bm)) {
        out("imagelist source delete failed\n");
        ExitProcess(9);
    }
    bm = 0;
    if (!ImageList_Draw(il, 0, dc, 10, 10, ILD_NORMAL)) {
        out("imagelist draw failed\n");
        ExitProcess(5);
    }
    if (GetPixel(dc, 10, 10) != 0x00FF0000u) { // COLORREF blue
        out_hex("imagelist pixel failed ", GetPixel(dc, 10, 10));
        ExitProcess(6);
    }
    if (!ImageList_DrawEx(il, 0, dc, 50, 50, 32, 32, CLR_NONE, CLR_NONE, ILD_NORMAL)) {
        out("imagelist draw ex failed\n");
        ExitProcess(7);
    }
    if (GetPixel(dc, 60, 60) != 0x00FF0000u) {
        out("imagelist ex pixel failed\n");
        ExitProcess(8);
    }

    /* Replacing an image also copies it; the old owned bitmap is released. */
    {
        void* bits2 = 0;
        HBITMAP bm2 = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits2, 0, 0);
        if (!bm2 || !bits2) {
            out("imagelist replace bitmap failed\n");
            ExitProcess(10);
        }
        DWORD* px2 = (DWORD*)bits2;
        for (int i = 0; i < 16 * 16; i++)
            px2[i] = 0x0000FF00u; // green
        if (!ImageList_Replace(il, 0, bm2, 0) || !DeleteObject(bm2)) {
            out("imagelist replace failed\n");
            ExitProcess(11);
        }
        if (!ImageList_Draw(il, 0, dc, 90, 30, ILD_NORMAL) ||
            GetPixel(dc, 90, 30) != 0x0000FF00u) { // COLORREF green
            out("imagelist replaced pixel failed\n");
            ExitProcess(12);
        }
    }

    ImageList_Destroy(il);
    ReleaseDC(h, dc);
    DestroyWindow(h);
    out("imagelist ok\n");
    ExitProcess(0);
}
