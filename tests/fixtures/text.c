#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcA;
    wc.lpszClassName = "TextClass";
    if (!RegisterClassA(&wc)) {
        out("text class failed\n");
        ExitProcess(1);
    }

    HWND h = CreateWindowExA(0, "TextClass", "Text", WS_OVERLAPPEDWINDOW, 0, 0, 320, 240,
                             0, 0, 0, 0);
    if (!h) {
        out("text window failed\n");
        ExitProcess(2);
    }

    HDC dc = GetDC(h);
    if (!dc) {
        out("text dc failed\n");
        ExitProcess(3);
    }

    HFONT font = CreateFontA(32, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0,
                             "DejaVu Sans");
    if (!font) {
        out("text font failed\n");
        ExitProcess(4);
    }
    SelectObject(dc, font);
    {
        DWORD count = 0;
        char data = 0;
        HANDLE resource = AddFontMemResourceEx(&data, 1, 0, &count);
        if (!resource || count != 1 || RemoveFontMemResourceEx((HANDLE)0x12345678) ||
            !RemoveFontMemResourceEx(resource) || RemoveFontMemResourceEx(resource)) {
            out("text font resource handle failed\n"); ExitProcess(14);
        }
    }
    SetTextColor(dc, RGB(255, 255, 255));
    SetBkMode(dc, TRANSPARENT);

    {
        struct { int width; int guard; } result = {0, 0x12345678};
        struct { ABC width; DWORD guard; } abc = {{0}, 0x12345678};
        DOCINFOA doc = {sizeof(doc), "document", 0, 0, 0};
        if (!GetCharWidthI(dc, 100, 1, 0, &result.width) || result.guard != 0x12345678 ||
            !GetCharABCWidthsI(dc, 100, 1, 0, &abc.width) || abc.guard != 0x12345678 ||
            StartDocA(dc, &doc) <= 0) {
            out("text glyph buffer or StartDoc failed\n"); ExitProcess(13);
        }
    }
    SIZE size;
    if (!GetTextExtentPoint32A(dc, "Hello GDI", 9, &size) || size.cx <= 0 || size.cy <= 0) {
        out("text extent failed\n");
        ExitProcess(5);
    }

    if (!TextOutA(dc, 10, 10, "Hello GDI", 9)) {
        out("text out failed\n");
        ExitProcess(6);
    }

    TEXTMETRICA tm;
    if (!GetTextMetricsA(dc, &tm) || tm.tmHeight <= 0) {
        out("text metrics failed\n");
        ExitProcess(7);
    }

    LOGFONTA lf;
    memset(&lf, 0, sizeof(lf));
    lf.lfHeight = 20;
    lf.lfWeight = FW_NORMAL;
    lstrcpyA(lf.lfFaceName, "DejaVu Sans");
    HFONT font2 = CreateFontIndirectA(&lf);
    if (!font2) {
        out("text indirect font failed\n");
        ExitProcess(8);
    }
    SelectObject(dc, font2);

    WORD glyph = 0;
    if (GetGlyphIndicesA(dc, "A", 1, &glyph, 0) != 1 || glyph == 0) {
        out("text glyph indices failed\n");
        ExitProcess(9);
    }
    GLYPHMETRICS gm;
    if (GetGlyphOutlineA(dc, 'A', GGO_METRICS, &gm, 0, 0, 0) != 0 ||
        gm.gmBlackBoxX == 0 || gm.gmBlackBoxY == 0) {
        out("text glyph outline failed\n");
        ExitProcess(10);
    }
    {
        static BYTE glyph_bits[8192];
        UINT need = GetGlyphOutlineA(dc, 'A', GGO_BITMAP, &gm, 0, 0, 0);
        if (!need || gm.gmBlackBoxX == 0 || gm.gmBlackBoxY == 0 ||
            GetGlyphOutlineA(dc, 'A', GGO_BITMAP, &gm, sizeof(glyph_bits),
                             glyph_bits, 0) != need) {
            out("text glyph bitmap failed\n");
            ExitProcess(13);
        }
        int any = 0;
        for (UINT i = 0; i < need; i++)
            if (glyph_bits[i])
                any = 1;
        if (!any) {
            out("text glyph bitmap empty\n");
            ExitProcess(14);
        }
    }
    RECT calc = {0, 0, 0, 0};
    if (DrawTextA(dc, "Hello", -1, &calc, DT_CALCRECT | DT_LEFT) <= 0 ||
        calc.right <= 0 || calc.bottom <= 0) {
        out("text draw calc failed\n");
        ExitProcess(11);
    }
    RECT draw = {10, 100, 300, 200};
    if (DrawTextA(dc, "Hello", -1, &draw, DT_LEFT | DT_SINGLELINE | DT_NOCLIP) <= 0) {
        out("text draw failed\n");
        ExitProcess(12);
    }
    DeleteObject(font2);

    ReleaseDC(h, dc);
    DeleteObject(font);
    DestroyWindow(h);
    out("text ok\n");
    ExitProcess(0);
}
