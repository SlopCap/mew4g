#include <windows.h>
#include <commctrl.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_WIN95_CLASSES;
    if (!InitCommonControlsEx(&icc)) {
        out("comctl init failed\n");
        ExitProcess(1);
    }

    HIMAGELIST il = ImageList_Create(16, 16, ILC_COLOR32, 2, 2);
    if (!il) {
        out("comctl imagelist failed\n");
        ExitProcess(2);
    }
    if (ImageList_Add(il, (HBITMAP)0x1111, 0) != 0 ||
        ImageList_Add(il, (HBITMAP)0x2222, 0) != 1) {
        out("comctl image add failed\n");
        ExitProcess(3);
    }
    if (ImageList_GetImageCount(il) != 2) {
        out("comctl image count failed\n");
        ExitProcess(4);
    }
    int cx = 0, cy = 0;
    if (!ImageList_GetIconSize(il, &cx, &cy) || cx != 16 || cy != 16) {
        out("comctl icon size failed\n");
        ExitProcess(5);
    }
    if (!ImageList_SetIconSize(il, 32, 32) || ImageList_GetImageCount(il) != 0 ||
        !ImageList_GetIconSize(il, &cx, &cy) || cx != 32 || cy != 32) {
        out("comctl icon size reset failed\n");
        ExitProcess(6);
    }
    ImageList_Destroy(il);

    SYSTEMTIME st;
    memset(&st, 0, sizeof(st));
    st.wYear = 2020;
    st.wMonth = 5;
    st.wDay = 17;
    st.wHour = 12;
    st.wMinute = 34;
    st.wSecond = 56;
    FILETIME ft;
    SYSTEMTIME back;
    if (!SystemTimeToFileTime(&st, &ft) || !FileTimeToSystemTime(&ft, &back) ||
        back.wYear != 2020 || back.wMonth != 5 || back.wDay != 17 ||
        back.wHour != 12 || back.wMinute != 34) {
        out("comctl time conversion failed\n");
        ExitProcess(6);
    }

    char locale[32];
    if (GetLocaleInfoA(0, LOCALE_SISO639LANGNAME, locale, sizeof(locale)) <= 0 ||
        lstrcmpA(locale, "en") != 0) {
        out("comctl locale failed\n");
        ExitProcess(7);
    }

    out("comctl ok\n");
    ExitProcess(0);
}
