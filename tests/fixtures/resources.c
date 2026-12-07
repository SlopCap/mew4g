#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static BOOL CALLBACK enum_name(HMODULE module, LPCSTR type, LPSTR name, LONG_PTR param) {
    (void)module; (void)type;
    if (param == 0x12345678 && (ULONG_PTR)name > 0xffff && !lstrcmpA(name, "TEST"))
        return TRUE;
    ExitProcess(6);
}

static BOOL CALLBACK enum_lang(HMODULE module, LPCSTR type, LPCSTR name, WORD language, LONG_PTR param) {
    (void)module; (void)type; (void)name;
    if (param != 0x12345678 || !language) ExitProcess(8);
    return TRUE;
}

void entry(void) {
    HRSRC r = FindResourceA(0, "TEST", MAKEINTRESOURCEA(10));
    if (!r) { out("resource find failed\n"); ExitProcess(1); }
    DWORD size = SizeofResource(0, r);
    HGLOBAL data = LoadResource(0, r);
    const char* p = (const char*)LockResource(data);
    if (!p || size < 14 || p[0] != 'h' || p[5] != ' ' || p[13] != 'e') {
        out("resource data failed\n");
        ExitProcess(2);
    }
    char str[64];
    if (LoadStringA(0, 101, str, sizeof(str)) <= 0 || lstrcmpA(str, "resource string") != 0) {
        out("resource string failed\n");
        ExitProcess(3);
    }
    {
        HICON app_icon = LoadIconA(GetModuleHandleA(0), MAKEINTRESOURCEA(1));
        ICONINFO info;
        if (!app_icon || !GetIconInfo(app_icon, &info) || !info.hbmColor || !info.hbmMask) {
            out("resource icon failed\n");
            ExitProcess(12);
        }
        DeleteObject(info.hbmColor);
        DeleteObject(info.hbmMask);
        if (!DestroyIcon(app_icon)) {
            out("resource icon destroy failed\n");
            ExitProcess(13);
        }
    }
    {
        typedef DWORD (WINAPI *SizeFn)(LPCWSTR, LPDWORD);
        typedef BOOL (WINAPI *InfoFn)(LPCWSTR, DWORD, DWORD, LPVOID);
        typedef BOOL (WINAPI *QueryFn)(LPCVOID, LPCWSTR, LPVOID*, PUINT);
        HMODULE version = LoadLibraryA("version.dll");
        SizeFn get_size = (SizeFn)GetProcAddress(version, "GetFileVersionInfoSizeW");
        InfoFn get_info = (InfoFn)GetProcAddress(version, "GetFileVersionInfoW");
        QueryFn query = (QueryFn)GetProcAddress(version, "VerQueryValueW");
        static BYTE buffer[4096];
        const WCHAR* version_path = L"C:\\gamedir\\tests\\fixtures\\resources.rc";
        DWORD size = get_size ? get_size(version_path, 0) : 0;
        if (!get_size || get_size(L"C:\\mew4g-nonexistent-version-file.exe", 0)) {
            out("version nonexistent file failed\n"); ExitProcess(11);
        }
        void* value = 0;
        UINT length = 0;
        if (!size || size > sizeof(buffer) || !get_info || !query ||
            !get_info(version_path, 0, size, buffer) ||
            !query(buffer, L"\\", &value, &length) || length != sizeof(VS_FIXEDFILEINFO) ||
            ((VS_FIXEDFILEINFO*)value)->dwSignature != 0xFEEF04BD ||
            !query(buffer, L"\\\\VarFileInfo\\\\Translation", &value, &length) || length != 4 ||
            ((WORD*)value)[0] != 0x0409 || ((WORD*)value)[1] != 0x04b0 ||
            !query(buffer, L"\\\\stringfileinfo\\\\040904b0\\\\productname", &value, &length) ||
            length != 15 || lstrcmpW((WCHAR*)value, L"Rayman Origins") != 0) {
            out("version resource query failed\n"); ExitProcess(4);
        }
        {
            struct { BYTE data[92]; BYTE guard[16]; } short_buffer;
            memset(&short_buffer, 0xa5, sizeof(short_buffer));
            if (size <= sizeof(short_buffer.data) ||
                !get_info(version_path, 0, sizeof(short_buffer.data), short_buffer.data) ||
                *(WORD*)short_buffer.data > sizeof(short_buffer.data) ||
                short_buffer.guard[0] != 0xa5 || short_buffer.guard[15] != 0xa5 ||
                !query(short_buffer.data, L"\\", &value, &length) || length != sizeof(VS_FIXEDFILEINFO) ||
                query(short_buffer.data, L"\\StringFileInfo\\040904B0\\ProductName", &value, &length)) {
                out("version truncated resource failed\n"); ExitProcess(5);
            }
        }
        FreeLibrary(version);
    }
    {
        typedef BOOL (WINAPI *EnumNamesEx)(HMODULE, LPCSTR, ENUMRESNAMEPROCA, LONG_PTR, DWORD, LANGID);
        EnumNamesEx names = (EnumNamesEx)GetProcAddress(GetModuleHandleA("kernel32.dll"), "EnumResourceNamesExA");
        typedef BOOL (WINAPI *EnumLangEx)(HMODULE, LPCSTR, LPCSTR, ENUMRESLANGPROCA, LONG_PTR, DWORD, LANGID);
        EnumLangEx langs = (EnumLangEx)GetProcAddress(GetModuleHandleA("kernel32.dll"), "EnumResourceLanguagesExA");
        if (!names || !names(0, RT_RCDATA, enum_name, 0x12345678, 0, 0) ||
            !langs || !langs(0, RT_RCDATA, "TEST", enum_lang, 0x12345678, 0, 0)) {
            out("resource enumeration failed\n"); ExitProcess(7);
        }
    }
    {
        typedef BOOL (WINAPI *WidthI)(HDC, UINT, UINT, LPWORD, LPINT);
        typedef BOOL (WINAPI *AbcI)(HDC, UINT, UINT, LPWORD, LPABC);
        typedef int (WINAPI *StartDocFn)(HDC, const DOCINFOA*);
        HMODULE gdi = LoadLibraryA("gdi32.dll");
        WidthI width = (WidthI)GetProcAddress(gdi, "GetCharWidthI");
        AbcI abc = (AbcI)GetProcAddress(gdi, "GetCharABCWidthsI");
        StartDocFn start = (StartDocFn)GetProcAddress(gdi, "StartDocA");
        struct { int value; int guard; } w = {0, 0x12345678};
        struct { ABC value; DWORD guard; } a = {{0}, 0x12345678};
        DOCINFOA doc = {sizeof(doc), "document", 0, 0, 0};
        RECT r = {0, 0, 10, 10}, other = {20, 20, 30, 30}, result;
        if (!width || !abc || !start || !width(0, 100, 1, 0, &w.value) ||
            !abc(0, 100, 1, 0, &a.value) || w.guard != 0x12345678 ||
            a.guard != 0x12345678 || start(0, &doc) <= 0 ||
            !SubtractRect(&result, &r, &other) || result.right != 10 ||
            SubtractRect(&result, &r, &r)) {
            out("resource graphics API guards failed\n"); ExitProcess(9);
        }
        HMENU menu = CreatePopupMenu();
        struct { char text[4]; DWORD guard; } buf = {{0}, 0x12345678};
        MENUITEMINFOA item = {0};
        item.cbSize = sizeof(item); item.fMask = MIIM_STRING | MIIM_ID;
        item.dwTypeData = buf.text; item.cch = sizeof(buf.text);
        if (!menu || !AppendMenuA(menu, MF_STRING, 100, "abc") ||
            !GetMenuItemInfoA(menu, 100, FALSE, &item) || lstrcmpA(buf.text, "abc") ||
            buf.guard != 0x12345678 || item.wID != 100) {
            out("resource menu info guard failed\n"); ExitProcess(10);
        }
        DestroyMenu(menu);
    }
    out("resources ok\n");
    ExitProcess(0);
}
