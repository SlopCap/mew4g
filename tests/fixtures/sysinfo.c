#include <windows.h>

static char* put_u32(char* p, DWORD v) {
    char tmp[12];
    int n = 0;
    if (!v)
        *p++ = '0';
    while (v) {
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
    }
    while (n)
        *p++ = tmp[--n];
    return p;
}


static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

// Sort keys are compared as byte strings; the key never contains a NUL byte
// before its terminator.
static int sort_key_cmp(const BYTE* a, const BYTE* b) {
    int i = 0;
    while (a[i] && a[i] == b[i])
        i++;
    return (int)a[i] - (int)b[i];
}

void entry(void) {
    {
        CPINFO cp;
        struct { CPINFOEXA info; DWORD guard; } a = {{0}, 0x12345678};
        struct { CPINFOEXW info; DWORD guard; } w = {{0}, 0x12345678};
        CPINFOEXA ca;
        CPINFOEXW cw;
        if (!GetCPInfo(CP_UTF8, &cp) || cp.MaxCharSize != 4 ||
            !GetCPInfoExA(CP_UTF8, 0, &ca) || ca.MaxCharSize != 4 || ca.CodePage != CP_UTF8 ||
            !GetCPInfoExW(CP_UTF8, 0, &cw) || cw.MaxCharSize != 4 || cw.CodePage != CP_UTF8 ||
            !GetCPInfoExA(CP_UTF8, 0, &a.info) || a.guard != 0x12345678 ||
            !GetCPInfoExW(CP_UTF8, 0, &w.info) || w.guard != 0x12345678 ||
            !GetCPInfoExA(CP_OEMCP, 0, &ca) || ca.CodePage != GetOEMCP()) {
            out("sysinfo code page metadata failed\n"); ExitProcess(46);
        }
        SetLastError(0);
        if (GetCPInfoExA(CP_UTF8, 1, &ca) || GetLastError() != ERROR_INVALID_PARAMETER) {
            out("sysinfo code page flags failed\n"); ExitProcess(47);
        }
    }
    {
        UINT input_cp = GetConsoleCP(), output_cp = GetConsoleOutputCP();
        if (!input_cp || !output_cp || !SetConsoleCP(CP_UTF8) || GetConsoleCP() != CP_UTF8 ||
            GetConsoleOutputCP() != output_cp || !SetConsoleOutputCP(1252) ||
            GetConsoleOutputCP() != 1252 || GetConsoleCP() != CP_UTF8) {
            out("sysinfo console code page state failed\n"); ExitProcess(48);
        }
        SetLastError(0);
        if (SetConsoleCP(0xffffffffu) || GetLastError() != ERROR_INVALID_PARAMETER ||
            GetConsoleCP() != CP_UTF8) {
            out("sysinfo console input invalid page failed\n"); ExitProcess(49);
        }
        SetLastError(0);
        if (SetConsoleOutputCP(0) || GetLastError() != ERROR_INVALID_PARAMETER ||
            GetConsoleOutputCP() != 1252 || !SetConsoleCP(input_cp) ||
            !SetConsoleOutputCP(output_cp)) {
            out("sysinfo console output invalid page failed\n"); ExitProcess(50);
        }
    }
    {
        typedef struct { ULONG size; ULONG* buffer; } Bitmap;
        typedef struct { USHORT len, max; char* buffer; } AString;
        typedef struct { USHORT len, max; WCHAR* buffer; } WString;
        typedef void (WINAPI *InitBitmap)(Bitmap*, ULONG*, ULONG);
        typedef void (WINAPI *SetBits)(Bitmap*, ULONG, ULONG);
        typedef BOOLEAN (WINAPI *AreBits)(const Bitmap*, ULONG, ULONG);
        typedef LONG (WINAPI *ToAnsi)(AString*, const WString*, BOOLEAN);
        typedef LONG (WINAPI *ToWide)(WString*, const AString*, BOOLEAN);
        HMODULE ntdll = GetModuleHandleA("ntdll.dll");
        InitBitmap init = (InitBitmap)GetProcAddress(ntdll, "RtlInitializeBitMap");
        SetBits set = (SetBits)GetProcAddress(ntdll, "RtlSetBits");
        AreBits clear = (AreBits)GetProcAddress(ntdll, "RtlAreBitsClear");
        AreBits is_set = (AreBits)GetProcAddress(ntdll, "RtlAreBitsSet");
        ToAnsi to_ansi = (ToAnsi)GetProcAddress(ntdll, "RtlUnicodeStringToAnsiString");
        ToWide to_wide = (ToWide)GetProcAddress(ntdll, "RtlAnsiStringToUnicodeString");
        ULONG words[2] = {0, 0}; Bitmap bitmap = {0};
        char out_a[4] = {0}; WCHAR out_w[4] = {0};
        WCHAR source_w[3] = {'A', 0x20ac, 'B'};
        char source_a[3] = {'A', (char)0x80, 'B'};
        AString a = {0, sizeof(out_a), out_a}, asrc = {3, 3, source_a};
        WString w = {0, sizeof(out_w), out_w}, wsrc = {6, 6, source_w};
        if (!init || !set || !clear || !is_set || !to_ansi || !to_wide) {
            out("sysinfo ntdll exports failed\n"); ExitProcess(30);
        }
        init(&bitmap, words, 64);
        if (!clear(&bitmap, 30, 4) || is_set(&bitmap, 30, 4)) {
            out("sysinfo bitmap initial failed\n"); ExitProcess(31);
        }
        set(&bitmap, 30, 4);
        if (!is_set(&bitmap, 30, 4) || clear(&bitmap, 30, 4) ||
            words[0] != 0xc0000000u || words[1] != 3 || is_set(&bitmap, 63, 2)) {
            out("sysinfo bitmap set failed\n"); ExitProcess(32);
        }
        if (clear(&bitmap, 0, 0) || is_set(&bitmap, 0, 0)) {
            out("sysinfo bitmap empty range failed\n"); ExitProcess(36);
        }
        if (to_ansi(&a, &wsrc, FALSE) || a.len != 3 ||
            (BYTE)out_a[1] != 0x80 || out_a[3] ||
            to_wide(&w, &asrc, FALSE) || w.len != 6 || out_w[1] != 0x20ac || out_w[3]) {
            out("sysinfo nt string conversion failed\n"); ExitProcess(33);
        }
        a.max = 3; a.buffer = out_a;
        if (to_ansi(&a, &wsrc, FALSE) != (LONG)0x80000005 || a.len != 2 ||
            a.buffer != out_a || out_a[2] || out_a[3]) {
            out("sysinfo nt string capacity failed\n"); ExitProcess(34);
        }
        w.max = 4; w.buffer = out_w;
        if (to_wide(&w, &asrc, FALSE) != (LONG)0x80000005 || w.len != 2 ||
            out_w[1]) {
            out("sysinfo nt string wide capacity failed\n"); ExitProcess(37);
        }
        w.max = 0; w.buffer = 0;
        if (to_wide(&w, &asrc, FALSE) != (LONG)0x80000005 || w.buffer) {
            out("sysinfo nt string unexpected allocation\n"); ExitProcess(35);
        }
    }
    {
        WCHAR first[] = {0x0101, 0}, second[] = {1, 0};
        if (lstrcmpiW(first, second) == 0 || lstrcmpiW(L"HELLO", L"hello") != 0 ||
            IsProcessorFeaturePresent(0xffffffffu) || IsProcessorFeaturePresent(24) ||
            IsProcessorFeaturePresent(39) || GetTempPathA(1, 0) != 0 || GetLastError() != ERROR_INVALID_PARAMETER ||
            GetTempPathW(1, 0) != 0 || GetLastError() != ERROR_INVALID_PARAMETER) {
            out("sysinfo wide comparison and temp validation failed\n"); ExitProcess(36);
        }
    }
    if (MulDiv(1, 1, 3) != 0 || MulDiv(2, 1, 3) != 1 ||
        MulDiv(-1, 1, 3) != 0 || MulDiv(-2, 1, 3) != -1 ||
        MulDiv(1, 1, 2) != 1 || MulDiv(-1, 1, 2) != -1 ||
        MulDiv(3, -1, -2) != 2 || MulDiv(3, 1, -2) != -2 ||
        MulDiv(2147483647, 2147483647, 2147483647) != 2147483647 ||
        MulDiv(2147483647, 2, 1) != -1 || MulDiv(1, 1, 0) != -1) {
        out("sysinfo MulDiv rounding failed\n"); ExitProcess(38);
    }
    {
        HANDLE heap = GetProcessHeap();
        BYTE* p = (BYTE*)HeapAlloc(heap, 0, 32);
        if (!p || HeapReAlloc(heap, 0, 0, 16)) {
            out("sysinfo heap allocation failed\n"); ExitProcess(39);
        }
        p[0] = 0x5a;
        SetLastError(0x12345678);
        if (HeapAlloc(heap, 0, (SIZE_T)-1) || GetLastError() != 0x12345678) {
            out("sysinfo heap allocation last error failed\n"); ExitProcess(41);
        }
        SetLastError(0x12345678);
        if (HeapReAlloc(heap, HEAP_REALLOC_IN_PLACE_ONLY, p, 0x10000) ||
            GetLastError() != 0x12345678 || p[0] != 0x5a) {
            out("sysinfo heap realloc last error failed\n"); ExitProcess(42);
        }
        SetLastError(0x12345678);
        if (HeapReAlloc(heap, 0, 0, 16) || GetLastError() != 0x12345678) {
            out("sysinfo null heap realloc last error failed\n"); ExitProcess(43);
        }
        BYTE* shrunk = (BYTE*)HeapReAlloc(heap, HEAP_REALLOC_IN_PLACE_ONLY, p, 0);
        if (!shrunk || shrunk != p || shrunk[0] != 0x5a ||
            HeapSize(heap, 0, shrunk) == (SIZE_T)-1 || !HeapFree(heap, 0, shrunk)) {
            out("sysinfo zero heap realloc failed\n"); ExitProcess(40);
        }
    }
    {
        HANDLE process_heap = GetProcessHeap();
        DWORD peb;
        __asm__ volatile("movl %%fs:0x30, %0" : "=r"(peb));
        if (!peb || *(HANDLE*)(peb + 0x18) != process_heap) {
            out("sysinfo peb process heap failed\n"); ExitProcess(49);
        }
        DWORD before = GetProcessHeaps(0, 0);
        HANDLE first = HeapCreate(0, 0, 0);
        HANDLE second = HeapCreate(0, 0, 0);
        HANDLE heaps[64];
        DWORD total = GetProcessHeaps(0, 0);
        DWORD i;
        BOOL found_process = FALSE, found_first = FALSE, found_second = FALSE;
        if (!before || !first || !second || first == second || total != before + 2 ||
            total > 64 || GetProcessHeaps(64, heaps) != total) {
            out("sysinfo private heap enumeration failed\n"); ExitProcess(44);
        }
        for (i = 0; i < total; ++i) {
            found_process |= heaps[i] == process_heap;
            found_first |= heaps[i] == first;
            found_second |= heaps[i] == second;
        }
        if (!found_process || !found_first || !found_second ||
            GetProcessHeaps(1, heaps) != total || heaps[0] != process_heap) {
            out("sysinfo private heap enumeration contents failed\n"); ExitProcess(45);
        }
        BYTE* small = (BYTE*)HeapAlloc(first, 0, 32);
        BYTE* large = (BYTE*)HeapAlloc(first, 0, 0x30000);
        BYTE* other = (BYTE*)HeapAlloc(second, 0, 64);
        if (!small || !large || !other || !HeapValidate(first, 0, small) ||
            HeapValidate(second, 0, small) || HeapValidate(process_heap, 0, small) ||
            HeapSize(second, 0, small) != (SIZE_T)-1 || HeapFree(second, 0, small) ||
            HeapReAlloc(second, 0, small, 64)) {
            out("sysinfo private heap ownership failed\n"); ExitProcess(46);
        }
        small[0] = 0x5a;
        small = (BYTE*)HeapReAlloc(first, 0, small, 0x40000);
        if (!small || small[0] != 0x5a || !HeapValidate(first, 0, small) ||
            HeapValidate(process_heap, 0, small) || CloseHandle(first)) {
            out("sysinfo private heap realloc failed\n"); ExitProcess(47);
        }
        if (!HeapDestroy(first) || HeapDestroy(first) || HeapDestroy(process_heap) ||
            HeapAlloc(first, 0, 16) || HeapValidate(first, 0, 0) ||
            HeapValidate(process_heap, 0, large) || HeapValidate(process_heap, 0, small) ||
            !HeapValidate(second, 0, other) || GetProcessHeaps(0, 0) != before + 1 ||
            !HeapFree(second, 0, other) || !HeapDestroy(second) ||
            GetProcessHeaps(0, 0) != before) {
            out("sysinfo private heap destruction failed\n"); ExitProcess(48);
        }
    }
    OSVERSIONINFOA vi;
    memset(&vi, 0, sizeof(vi));
    vi.dwOSVersionInfoSize = sizeof(vi);
    if (!GetVersionExA(&vi) || vi.dwMajorVersion != 10 || vi.dwBuildNumber != 19045) {
        out("sysinfo version failed\n");
        ExitProcess(1);
    }
    {
        DWORD packed = GetVersion();
        if (LOBYTE(LOWORD(packed)) != vi.dwMajorVersion ||
            HIBYTE(LOWORD(packed)) != vi.dwMinorVersion || HIWORD(packed) != vi.dwBuildNumber) {
            out("sysinfo packed version failed\n"); ExitProcess(26);
        }
        OSVERSIONINFOEXA a; OSVERSIONINFOEXW w;
        memset(&a, 0xa5, sizeof(a)); memset(&w, 0xa5, sizeof(w));
        a.dwOSVersionInfoSize = sizeof(a); w.dwOSVersionInfoSize = sizeof(w);
        if (!GetVersionExA((OSVERSIONINFOA*)&a) || !GetVersionExW((OSVERSIONINFOW*)&w) ||
            a.dwMajorVersion != 10 || w.dwMajorVersion != 10 ||
            a.wProductType != VER_NT_WORKSTATION || w.wProductType != VER_NT_WORKSTATION ||
            a.wServicePackMajor || w.wServicePackMajor || a.wSuiteMask || w.wSuiteMask ||
            a.wReserved || w.wReserved) {
            out("sysinfo extended version failed\n"); ExitProcess(25);
        }
    }
    STARTUPINFOA si;
    GetStartupInfoA(&si);
    if (si.cb != sizeof(si)) {
        out("sysinfo startup failed\n");
        ExitProcess(2);
    }
    char name[64];
    DWORD n = sizeof(name);
    if (!GetComputerNameA(name, &n) || lstrcmpA(name, "MEW4G") != 0) {
        out("sysinfo computer failed\n");
        ExitProcess(3);
    }
    {
        WCHAR wide[16];
        DWORD na = sizeof(name), nw = 16;
        if (!GetComputerNameA(name, &na) || na != 5 ||
            !GetComputerNameW(wide, &nw) || nw != 5 || lstrcmpW(wide, L"MEW4G")) {
            out("sysinfo computer name length failed\n"); ExitProcess(23);
        }
        na = 5; nw = 5;
        if (GetComputerNameA(name, &na) || GetLastError() != ERROR_BUFFER_OVERFLOW || na != 6 ||
            GetComputerNameW(wide, &nw) || GetLastError() != ERROR_BUFFER_OVERFLOW || nw != 6) {
            out("sysinfo computer name buffer failed\n"); ExitProcess(24);
        }
    }
    char volume[64], fs[64];
    DWORD serial = 0, max_component = 0, flags = 0;
    if (!GetVolumeInformationA("C:\\", volume, sizeof(volume), &serial, &max_component,
                               &flags, fs, sizeof(fs)) ||
        lstrcmpA(fs, "NTFS") != 0 || serial != 0x12345678) {
        out("sysinfo volume failed\n");
        ExitProcess(4);
    }
    if (!GetVolumeInformationA(0, 0, 0, &serial, 0, 0, 0, 0) ||
        serial != 0x12345678 ||
        !GetVolumeInformationW(0, 0, 0, &serial, 0, 0, 0, 0) || serial != 0x12345678) {
        out("sysinfo current volume failed\n"); ExitProcess(51);
    }
    if (GetDriveTypeA("C:\\") != DRIVE_FIXED || !(GetLogicalDrives() & 4)) {
        out("sysinfo drives failed\n");
        ExitProcess(5);
    }
    if (GetDriveTypeA(0) != DRIVE_FIXED || GetDriveTypeW(0) != DRIVE_FIXED ||
        GetDriveTypeA("c:\\") != DRIVE_FIXED || GetDriveTypeW(L"c:\\") != DRIVE_FIXED ||
        GetDriveTypeA("cats") != DRIVE_NO_ROOT_DIR || GetDriveTypeW(L"cats") != DRIVE_NO_ROOT_DIR ||
        GetDriveTypeA("C:") != DRIVE_NO_ROOT_DIR || GetDriveTypeW(L"C:") != DRIVE_NO_ROOT_DIR ||
        GetDriveTypeA("Z:\\") != DRIVE_NO_ROOT_DIR || GetDriveTypeW(L"Z:\\") != DRIVE_NO_ROOT_DIR) {
        out("sysinfo drive type failed\n"); ExitProcess(22);
    }
    char dir[MAX_PATH];
    if (GetSystemDirectoryA(dir, sizeof(dir)) == 0 || dir[0] != 'C') {
        out("sysinfo directory failed\n");
        ExitProcess(6);
    }
    {
        char ansi[MAX_PATH]; WCHAR wide[MAX_PATH];
        UINT sys = lstrlenA("C:\\Windows\\System32");
        UINT win = lstrlenA("C:\\Windows");
        if (GetSystemDirectoryA(0, 0) != sys + 1 || GetSystemDirectoryW(0, 0) != sys + 1 ||
            GetSystemDirectoryA(ansi, sys) != sys + 1 || GetSystemDirectoryW(wide, sys) != sys + 1 ||
            GetSystemDirectoryA(ansi, sys + 1) != sys || lstrcmpA(ansi, "C:\\Windows\\System32") ||
            GetSystemDirectoryW(wide, sys + 1) != sys || lstrcmpW(wide, L"C:\\Windows\\System32") ||
            GetWindowsDirectoryA(0, 0) != win + 1 || GetWindowsDirectoryW(0, 0) != win + 1 ||
            GetWindowsDirectoryA(ansi, win) != win + 1 || GetWindowsDirectoryW(wide, win) != win + 1 ||
            GetWindowsDirectoryA(ansi, win + 1) != win || lstrcmpA(ansi, "C:\\Windows") ||
            GetWindowsDirectoryW(wide, win + 1) != win || lstrcmpW(wide, L"C:\\Windows")) {
            out("sysinfo directory sizing failed\n"); ExitProcess(19);
        }
    }
    {
        char drives[5] = {1,1,1,1,1}; WCHAR wdrives[5] = {1,1,1,1,1};
        if (GetLogicalDriveStringsA(0, 0) != 5 || GetLogicalDriveStringsW(0, 0) != 5 ||
            GetLogicalDriveStringsA(4, drives) != 5 || GetLogicalDriveStringsW(4, wdrives) != 5 ||
            GetLogicalDriveStringsA(5, drives) != 4 || GetLogicalDriveStringsW(5, wdrives) != 4 ||
            drives[0] != 'C' || drives[1] != ':' || drives[2] != '\\' || drives[3] || drives[4] ||
            wdrives[0] != L'C' || wdrives[1] != L':' || wdrives[2] != L'\\' || wdrives[3] || wdrives[4]) {
            out("sysinfo drive strings failed\n"); ExitProcess(20);
        }
        WCHAR wide[MAX_PATH];
        DWORD length = GetTempPathW(MAX_PATH, wide);
        if (!length || wide[length - 1] != L'\\' || wide[length] != 0 ||
            GetTempPathW(0, 0) != length + 1 || GetTempPathW(length, wide) != length + 1 ||
            GetTempPathW(length + 1, wide) != length || wide[length] != 0) {
            out("sysinfo wide temp sizing failed\n"); ExitProcess(21);
        }
    }
    char temp[MAX_PATH];
    DWORD tl = GetTempPathA(sizeof(temp), temp);
    if (tl == 0 || temp[tl - 1] != '\\') {
        out("sysinfo temp failed\n");
        ExitProcess(7);
    }
    char value[256];
    if (GetEnvironmentVariableA("USERPROFILE", value, sizeof(value)) == 0 ||
        lstrcmpA(value, "C:\\users\\user") != 0) {
        out("sysinfo env failed\n");
        ExitProcess(8);
    }
    {
        WCHAR wvalue[64];
        DWORD length = lstrlenA("C:\\users\\user");
        if (GetEnvironmentVariableA("USERPROFILE", 0, 0) != length + 1 ||
            GetEnvironmentVariableA("USERPROFILE", value, length) != length + 1 ||
            GetEnvironmentVariableW(L"USERPROFILE", 0, 0) != length + 1 ||
            GetEnvironmentVariableW(L"USERPROFILE", wvalue, length) != length + 1 ||
            GetEnvironmentVariableW(L"USERPROFILE", wvalue, length + 1) != length ||
            lstrcmpW(wvalue, L"C:\\users\\user")) {
            out("sysinfo environment sizing failed\n"); ExitProcess(22);
        }
        SetLastError(0);
        if (GetEnvironmentVariableA("MEW4G_UNKNOWN_TEST_VAR", value, sizeof(value)) != 0 ||
            GetLastError() != ERROR_ENVVAR_NOT_FOUND) {
            out("sysinfo missing environment failed\n"); ExitProcess(23);
        }
    }
    {
        WCHAR wide[32];
        if (!SetEnvironmentVariableA("MEW4G_EMPTY_TEST", "") ||
            GetEnvironmentVariableA("MEW4G_EMPTY_TEST", 0, 0) != 1 ||
            GetEnvironmentVariableW(L"MEW4G_EMPTY_TEST", 0, 0) != 1) {
            out("sysinfo empty environment query failed\n"); ExitProcess(27);
        }
        value[0] = 'x'; wide[0] = L'x';
        SetLastError(ERROR_ENVVAR_NOT_FOUND);
        if (GetEnvironmentVariableA("MEW4G_EMPTY_TEST", value, sizeof(value)) || value[0] ||
            GetLastError() == ERROR_ENVVAR_NOT_FOUND) {
            out("sysinfo empty environment ansi failed\n"); ExitProcess(28);
        }
        SetLastError(ERROR_ENVVAR_NOT_FOUND);
        if (GetEnvironmentVariableW(L"MEW4G_EMPTY_TEST", wide, 32) || wide[0] ||
            GetLastError() == ERROR_ENVVAR_NOT_FOUND ||
            ExpandEnvironmentStringsW(L"a%MEW4G_EMPTY_TEST%b", wide, 32) != 3 || lstrcmpW(wide, L"ab") ||
            !SetEnvironmentVariableA("MEW4G_EMPTY_TEST", 0) ||
            GetEnvironmentVariableA("MEW4G_EMPTY_TEST", value, sizeof(value)) || GetLastError() != ERROR_ENVVAR_NOT_FOUND ||
            SetEnvironmentVariableA("MEW4G_NEVER_SET_XYZ", 0) ||
            GetLastError() != ERROR_ENVVAR_NOT_FOUND) {
            out("sysinfo empty environment wide failed\n"); ExitProcess(29);
        }
    }
    {
        char expanded[64];
        const char* undef = "%MEW4G_UNDEF_XYZ%PATH%";
        if (!SetEnvironmentVariableA("MEW4G_EXPAND_TEST", "value") ||
            ExpandEnvironmentStringsA("%MEW4G_EXPAND_TEST%", expanded, sizeof(expanded)) != 6 ||
            lstrcmpA(expanded, "value") ||
            ExpandEnvironmentStringsA(undef, expanded, sizeof(expanded)) !=
                (UINT)lstrlenA(undef) + 1 ||
            lstrcmpA(expanded, undef) ||
            !SetEnvironmentVariableA("MEW4G_EXPAND_TEST", 0)) {
            out("sysinfo environment expansion failed\n"); ExitProcess(60);
        }
    }
    {
        HMODULE mod = (HMODULE)1;
        SetLastError(0);
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_PIN |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               "kernel32.dll", &mod) ||
            GetLastError() != ERROR_INVALID_PARAMETER || mod != (HMODULE)1) {
            out("sysinfo module handle flag combo failed\n"); ExitProcess(58);
        }
    }
    {
        static char name[256];
        static WCHAR longer[257], result[16];
        for (int i = 0; i < 255; ++i) { name[i] = 'N'; longer[i] = L'N'; }
        longer[255] = L'X';
        if (!SetEnvironmentVariableA(name, "prefix") ||
            GetEnvironmentVariableW(longer, result, 16) || GetLastError() != ERROR_ENVVAR_NOT_FOUND ||
            !SetEnvironmentVariableA(name, 0)) {
            out("sysinfo wide environment name truncation failed\n"); ExitProcess(50);
        }
    }
    {
        static char large[1025];
        static WCHAR wide_large[1025];
        for (int i = 0; i < 1024; ++i) { large[i] = 'x'; wide_large[i] = L'x'; }
        if (SetEnvironmentVariableA("", "x") || SetEnvironmentVariableA("bad=name", "x") ||
            SetEnvironmentVariableW(0, L"x") || SetEnvironmentVariableW(L"bad=name", L"x") ||
            SetEnvironmentVariableA("MEW4G_LONG_TEST", large) ||
            SetEnvironmentVariableW(L"MEW4G_LONG_TEST", wide_large) ||
            GetEnvironmentVariableA("MEW4G_LONG_TEST", value, sizeof(value)) ||
            GetLastError() != ERROR_ENVVAR_NOT_FOUND) {
            out("sysinfo invalid environment setter failed\n"); ExitProcess(34);
        }
    }
    char expanded[512];
    if (ExpandEnvironmentStringsA("%USERPROFILE%\\save", expanded, sizeof(expanded)) == 0 ||
        lstrcmpA(expanded, "C:\\users\\user\\save") != 0) {
        out("sysinfo expand failed\n");
        ExitProcess(9);
    }
    {
        const char* unknown = "before %MEW4G_UNKNOWN_TEST_VAR% after";
        WCHAR wide[128];
        DWORD required = lstrlenA(unknown) + 1;
        if (ExpandEnvironmentStringsA(unknown, expanded, sizeof(expanded)) != required ||
            lstrcmpA(expanded, unknown) ||
            ExpandEnvironmentStringsW(L"before %MEW4G_UNKNOWN_TEST_VAR% after", wide, 128) != required ||
            lstrcmpW(wide, L"before %MEW4G_UNKNOWN_TEST_VAR% after")) {
            out("sysinfo unknown expansion failed\n"); ExitProcess(24);
        }
    }
    {
        static char src[4200], result[4200], name[180], token[184];
        static WCHAR wsrc[4200], wresult[4200];
        for (int i = 0; i < 3500; ++i) { src[i] = 'q'; wsrc[i] = L'q'; }
        src[3500] = 0; wsrc[3500] = 0;
        for (int i = 0; i < 170; ++i) name[i] = 'N';
        name[170] = 0; token[0] = '%';
        for (int i = 0; i < 170; ++i) token[i + 1] = name[i];
        token[171] = '%'; token[172] = 0;
        if (!SetEnvironmentVariableA(name, "long-name") ||
            ExpandEnvironmentStringsA(token, result, sizeof(result)) != 10 ||
            lstrcmpA(result, "long-name") ||
            ExpandEnvironmentStringsA(src, 0, 0) != 3501 ||
            ExpandEnvironmentStringsA(src, result, sizeof(result)) != 3501 ||
            lstrcmpA(result, src) ||
            ExpandEnvironmentStringsW(wsrc, 0, 0) != 3501 ||
            ExpandEnvironmentStringsW(wsrc, wresult, 4200) != 3501 ||
            lstrcmpW(wresult, wsrc) || !SetEnvironmentVariableA(name, 0)) {
            out("sysinfo long environment expansion failed\n"); ExitProcess(37);
        }
    }
    // Feature 0 denotes the obsolete Pentium floating-point precision erratum,
    // not generic floating-point support; the runtime does not advertise it.
    if (IsDebuggerPresent() || IsProcessorFeaturePresent(0)) {
        out("sysinfo feature failed\n");
        ExitProcess(10);
    }
    {
        WCHAR wide[4]; char narrow[4]; BOOL used = FALSE;
        if (MultiByteToWideChar(1252, 0, "\xe9", -1, wide, 4) != 2 ||
            wide[0] != 0x00e9 || wide[1] != 0 ||
            WideCharToMultiByte(1252, 0, wide, -1, narrow, 4, 0, &used) != 2 ||
            (unsigned char)narrow[0] != 0xe9 || used) {
            out("sysinfo codepage failed\n"); ExitProcess(14);
        }
        wide[0] = L'A'; wide[1] = 0;
        SetLastError(0);
        if (MultiByteToWideChar(CP_ACP, 0, (char*)wide, 1, wide, 4) ||
            GetLastError() != ERROR_INVALID_PARAMETER || wide[0] != L'A') {
            out("sysinfo in-place multibyte conversion failed\n"); ExitProcess(48);
        }
        SetLastError(0);
        if (WideCharToMultiByte(CP_ACP, 0, wide, 1, (char*)wide, sizeof(wide), 0, 0) ||
            GetLastError() != ERROR_INVALID_PARAMETER || wide[0] != L'A') {
            out("sysinfo in-place wide conversion failed\n"); ExitProcess(49);
        }
        if (MultiByteToWideChar(CP_UTF8, 0, "abc", -1, wide, 2) != 0 ||
            GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            out("sysinfo conversion buffer failed\n"); ExitProcess(15);
        }
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, "\xc0\x80", 2, wide, 4) ||
            GetLastError() != ERROR_NO_UNICODE_TRANSLATION) {
            out("sysinfo invalid utf8 failed\n"); ExitProcess(16);
        }
        if (MultiByteToWideChar(CP_UTF8, 0, "\xc2" "A", 2, wide, 4) != 2 ||
            wide[0] != 0xfffd || wide[1] != L'A' ||
            MultiByteToWideChar(CP_UTF8, 0, "\xed\xb2\x80", 3, wide, 4) != 3 ||
            wide[0] != 0xfffd || wide[1] != 0xfffd || wide[2] != 0xfffd) {
            out("sysinfo utf8 replacement failed\n"); ExitProcess(17);
        }
        wide[0] = 0xd800;
        if (WideCharToMultiByte(CP_UTF8, 0, wide, 1, narrow, 4, 0, 0) != 3 ||
            (unsigned char)narrow[0] != 0xef || (unsigned char)narrow[1] != 0xbf ||
            (unsigned char)narrow[2] != 0xbd) {
            out("sysinfo utf16 replacement failed\n"); ExitProcess(18);
        }
    }
    {
        // Windows-1250/1251/1256 single-byte tables, both directions, plus the
        // default-character path for a character the code page lacks.
        WCHAR wide[8]; char narrow[8]; BOOL used = FALSE;
        if (MultiByteToWideChar(1250, 0, "\xa3\xf3" "d\x9f", 4, wide, 8) != 4 ||
            wide[0] != 0x0141 || wide[1] != 0x00f3 || wide[2] != L'd' || wide[3] != 0x017a ||
            WideCharToMultiByte(1250, 0, wide, 4, narrow, 8, 0, 0) != 4 ||
            (unsigned char)narrow[0] != 0xa3 || (unsigned char)narrow[1] != 0xf3 ||
            narrow[2] != 'd' || (unsigned char)narrow[3] != 0x9f) {
            out("sysinfo windows-1250 conversion failed\n"); ExitProcess(51);
        }
        if (MultiByteToWideChar(1251, 0, "\xcf\xf0\xe8\xe2\xe5\xf2", 6, wide, 8) != 6 ||
            wide[0] != 0x041f || wide[1] != 0x0440 || wide[5] != 0x0442 ||
            WideCharToMultiByte(1251, 0, wide, 6, narrow, 8, 0, &used) != 6 ||
            (unsigned char)narrow[0] != 0xcf || (unsigned char)narrow[5] != 0xf2 || used) {
            out("sysinfo windows-1251 conversion failed\n"); ExitProcess(52);
        }
        if (MultiByteToWideChar(1256, 0, "\xe3\xd1\xcd\xc8\xc7", 5, wide, 8) != 5 ||
            wide[0] != 0x0645 || wide[4] != 0x0627 ||
            WideCharToMultiByte(1256, 0, wide, 5, narrow, 8, 0, 0) != 5 ||
            (unsigned char)narrow[0] != 0xe3 || (unsigned char)narrow[4] != 0xc7) {
            out("sysinfo windows-1256 conversion failed\n"); ExitProcess(53);
        }
        // CJK has no Windows-1251 mapping: default char, flag set. (The euro
        // sign does map, at 0x88.)
        wide[0] = 0x4e2d; used = FALSE;
        if (WideCharToMultiByte(1251, 0, wide, 1, narrow, 4, 0, &used) != 1 ||
            narrow[0] != '?' || !used) {
            out("sysinfo codepage default character failed\n"); ExitProcess(54);
        }
    }
    {
        // Linguistic collation: case and accents break ties after the base
        // letters, so "abc" < "ABC" but they compare equal ignoring case, and
        // "cafe" < "caf\u00e9" unless nonspacing marks are ignored.
        BYTE key1[128], key2[128];
        int len1, len2;
        if (CompareStringW(0, 0, L"abc", -1, L"abd", -1) != CSTR_LESS_THAN ||
            CompareStringW(0, 0, L"abc", -1, L"ABC", -1) != CSTR_LESS_THAN ||
            CompareStringW(0, NORM_IGNORECASE, L"abc", -1, L"ABC", -1) != CSTR_EQUAL ||
            CompareStringW(0, 0, L"a", -1, L"ab", -1) != CSTR_LESS_THAN ||
            CompareStringW(0, 0, L"cafe", -1, L"caf\u00e9", -1) != CSTR_LESS_THAN ||
            CompareStringW(0, NORM_IGNORENONSPACE, L"cafe", -1, L"caf\u00e9", -1) != CSTR_EQUAL ||
            CompareStringW(0, 0, L"abc", -1, L"abc", -1) != CSTR_EQUAL) {
            out("sysinfo collation failed\n"); ExitProcess(55);
        }
        len1 = LCMapStringW(0, LCMAP_SORTKEY, L"abc", -1, (LPWSTR)key1, sizeof(key1));
        len2 = LCMapStringW(0, LCMAP_SORTKEY, L"abd", -1, (LPWSTR)key2, sizeof(key2));
        if (len1 <= 0 || len2 <= 0 || len1 > (int)sizeof(key1) || len2 > (int)sizeof(key2) ||
            sort_key_cmp(key1, key2) >= 0) {
            out("sysinfo sort key order failed\n"); ExitProcess(56);
        }
        len1 = LCMapStringW(0, LCMAP_SORTKEY | NORM_IGNORECASE, L"abc", -1, (LPWSTR)key1, sizeof(key1));
        len2 = LCMapStringW(0, LCMAP_SORTKEY | NORM_IGNORECASE, L"ABC", -1, (LPWSTR)key2, sizeof(key2));
        if (len1 != len2 || sort_key_cmp(key1, key2) != 0) {
            out("sysinfo sort key case fold failed\n"); ExitProcess(57);
        }
        len1 = LCMapStringW(0, LCMAP_SORTKEY, L"cafe", -1, (LPWSTR)key1, sizeof(key1));
        len2 = LCMapStringW(0, LCMAP_SORTKEY, L"caf\u00e9", -1, (LPWSTR)key2, sizeof(key2));
        if (len1 <= 0 || len2 <= 0 || sort_key_cmp(key1, key2) >= 0) {
            out("sysinfo sort key accents failed\n"); ExitProcess(58);
        }
        // Word sort drops punctuation; SORT_STRINGSORT keeps it weighted.
        // NORM_IGNOREWIDTH unifies halfwidth and fullwidth katakana.
        if (CompareStringW(0, 0, L"ab", -1, L"a-b", -1) != CSTR_EQUAL ||
            CompareStringW(0, SORT_STRINGSORT, L"ab", -1, L"a-b", -1) != CSTR_GREATER_THAN ||
            CompareStringW(0, NORM_IGNOREWIDTH, L"\u30a2", -1, L"\uff71", -1) != CSTR_EQUAL ||
            CompareStringW(0, 0, L"\u30a2", -1, L"\uff71", -1) == CSTR_EQUAL) {
            out("sysinfo collation flags failed\n"); ExitProcess(59);
        }
        len1 = LCMapStringW(0, LCMAP_SORTKEY, L"ab", -1, (LPWSTR)key1, sizeof(key1));
        len2 = LCMapStringW(0, LCMAP_SORTKEY, L"a-b", -1, (LPWSTR)key2, sizeof(key2));
        if (len1 <= 0 || len1 != len2 || sort_key_cmp(key1, key2) != 0) {
            out("sysinfo sort key punctuation failed\n"); ExitProcess(60);
        }
    }
    {
        typedef int (WINAPI *IdnFn)(DWORD, LPCWSTR, int, LPWSTR, int);
        HMODULE kernel = GetModuleHandleA("kernel32.dll");
        HMODULE normaliz = LoadLibraryA("normaliz.dll");
        IdnFn to_ascii = (IdnFn)GetProcAddress(kernel, "IdnToAscii");
        IdnFn to_unicode = (IdnFn)GetProcAddress(kernel, "IdnToUnicode");
        IdnFn nameprep = (IdnFn)GetProcAddress(kernel, "IdnToNameprepUnicode");
        IdnFn norm_ascii = normaliz ? (IdnFn)GetProcAddress(normaliz, "IdnToAscii") : 0;
        IdnFn norm_ord = normaliz ? (IdnFn)GetProcAddress(normaliz, (LPCSTR)1) : 0;
        WCHAR result[16];
        for (int i = 0; i < 16; ++i) result[i] = 0x5a5a;
        if (!to_ascii || !to_unicode || !nameprep || !normaliz ||
            !norm_ascii || !norm_ord || norm_ascii != norm_ord ||
            to_ascii(0, L"Example.com", -1, 0, 0) != 12 ||
            to_ascii(0, L"Example.com", -1, result, 12) != 12 ||
            lstrcmpW(result, L"example.com") || result[12] != 0x5a5a ||
            nameprep(0, L"EXAMPLE", -1, 0, 0) != 8 ||
            to_ascii(0, L"example.com", -1, result, 4) || GetLastError() != ERROR_INSUFFICIENT_BUFFER ||
            to_ascii(2, L"bad_name", -1, result, 16) || GetLastError() != ERROR_INVALID_NAME) {
            out("sysinfo idn conversion failed\n"); ExitProcess(30);
        }
        for (int i = 0; i < 16; ++i) result[i] = 0x5a5a;
        if (to_unicode(0, L"test.com", 8, result, 8) != 8 ||
            result[0] != L't' || result[7] != L'm' || result[8] != 0x5a5a) {
            out("sysinfo idn explicit length failed\n"); ExitProcess(30);
        }
        for (int i = 0; i < 16; ++i) result[i] = 0x5a5a;
        if (to_ascii(0, L"t\u00e4st.de", -1, result, 16) != 15 ||
            lstrcmpW(result, L"xn--tst-qla.de") || result[15] != 0x5a5a ||
            norm_ascii(0, L"t\u00e4st.de", -1, 0, 0) != 15) {
            out("sysinfo idn punycode encode failed\n"); ExitProcess(30);
        }
        for (int i = 0; i < 16; ++i) result[i] = 0x5a5a;
        if (to_unicode(0, L"xn--tst-qla.de", -1, result, 16) != 8 ||
            lstrcmpW(result, L"t\u00e4st.de") || result[8] != 0x5a5a) {
            out("sysinfo idn punycode decode failed\n"); ExitProcess(30);
        }
        for (int i = 0; i < 16; ++i) result[i] = 0x5a5a;
        if (nameprep(0, L"EXAMPLE.com", -1, result, 16) != 12 ||
            lstrcmpW(result, L"example.com") || result[12] != 0x5a5a) {
            out("sysinfo idn nameprep failed\n"); ExitProcess(30);
        }
    }
    {
        typedef int (WINAPI *NormalizeFn)(int, LPCWSTR, int, LPWSTR, int);
        typedef BOOL (WINAPI *IsNormalizedFn)(int, LPCWSTR, int);
        HMODULE kernel = GetModuleHandleA("kernel32.dll");
        NormalizeFn normalize = (NormalizeFn)GetProcAddress(kernel, "NormalizeString");
        IsNormalizedFn is_normalized = (IsNormalizedFn)GetProcAddress(kernel, "IsNormalizedString");
        WCHAR output[5] = {0x5a5a, 0x5a5a, 0x5a5a, 0x5a5a, 0x5a5a};
        if (!normalize || !is_normalized || normalize(1, L"abc", 3, 0, 0) != 3 ||
            normalize(1, L"abc", 3, output, 3) != 3 || output[0] != L'a' ||
            output[2] != L'c' || output[3] != 0x5a5a ||
            normalize(1, L"abc", -1, output, 4) != 4 || output[3] != 0 || output[4] != 0x5a5a ||
            normalize(1, L"abc", -1, output, 2) >= 0 || GetLastError() != ERROR_INSUFFICIENT_BUFFER ||
            !is_normalized(1, L"abc", -1) ||
            // NFC keeps the precomposed form and composes the decomposed one.
            normalize(1, L"\u00e9", -1, output, 5) != 2 || output[0] != 0x00e9 || output[1] != 0 ||
            !is_normalized(1, L"\u00e9", -1) ||
            is_normalized(1, L"e\u0301", -1) ||
            normalize(1, L"e\u0301", 2, output, 5) != 1 || output[0] != 0x00e9 ||
            // Form 2 decomposes instead.
            normalize(2, L"\u00e9", 1, output, 5) != 2 ||
            output[0] != L'e' || output[1] != 0x0301 ||
            !is_normalized(2, L"e\u0301", 2)) {
            out("sysinfo normalization failed\n"); ExitProcess(33);
        }
    }
    {
        char ansi[32]; WCHAR wide[32]; DWORD number = 0;
        if (GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER, 0, 0) != 4 ||
            GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER, 0, 0) != 2 ||
            GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER, (char*)&number, 4) != 4 || number != 1252 ||
            GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_ILANGUAGE | LOCALE_RETURN_NUMBER, (WCHAR*)&number, 2) != 2 || number != 0x409 ||
            GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_ILANGUAGE | LOCALE_RETURN_NUMBER, (WCHAR*)&number, 1) || GetLastError() != ERROR_INSUFFICIENT_BUFFER ||
            GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_SDECIMAL, ansi, 32) != 2 || lstrcmpA(ansi, ".") ||
            GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_STHOUSAND, wide, 32) != 2 || lstrcmpW(wide, L",") ||
            !GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_IDEFAULTANSICODEPAGE, ansi, 32) || lstrcmpA(ansi, "1252") ||
            !GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_S1159, wide, 32) || lstrcmpW(wide, L"AM") ||
            !GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_S2359 | LOCALE_NOUSEROVERRIDE, ansi, 32) || lstrcmpA(ansi, "PM") ||
            GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_SDECIMAL, ansi, 1) || GetLastError() != ERROR_INSUFFICIENT_BUFFER ||
            GetLocaleInfoW(LOCALE_USER_DEFAULT, 0x123456, wide, 32)) {
            out("sysinfo locale values failed\n"); ExitProcess(35);
        }
    }
    OutputDebugStringA("sysinfo debug output\n");

    {
        MEMORYSTATUSEX memory;
        memset(&memory, 0, sizeof(memory));
        memory.dwLength = sizeof(memory) - 1;
        if (GlobalMemoryStatusEx(&memory) || GetLastError() != ERROR_INVALID_PARAMETER) {
            out("sysinfo memory size validation failed\n"); ExitProcess(31);
        }
        memory.dwLength = sizeof(memory);
        if (!GlobalMemoryStatusEx(&memory) || memory.dwLength != sizeof(memory) ||
            !memory.ullTotalPhys || memory.ullAvailPhys > memory.ullTotalPhys) {
            out("sysinfo memory status failed\n"); ExitProcess(32);
        }
    }
    SYSTEM_INFO si_cpu;
    memset(&si_cpu, 0, sizeof(si_cpu));
    GetSystemInfo(&si_cpu);
    if (si_cpu.dwPageSize != 4096 || si_cpu.dwNumberOfProcessors == 0 ||
        si_cpu.dwActiveProcessorMask == 0) {
        out("sysinfo cpu failed\n");
        ExitProcess(11);
    }
    DWORD bits = 0;
    for (DWORD i = 0; i < 32; i++) {
        if (si_cpu.dwActiveProcessorMask & ((DWORD)1 << i))
            bits++;
    }
    if (bits != si_cpu.dwNumberOfProcessors) {
        out("sysinfo cpu mask failed\n");
        ExitProcess(12);
    }
    SYSTEM_INFO si_native;
    memset(&si_native, 0, sizeof(si_native));
    GetNativeSystemInfo(&si_native);
    if (si_native.dwNumberOfProcessors != si_cpu.dwNumberOfProcessors ||
        si_native.dwActiveProcessorMask != si_cpu.dwActiveProcessorMask) {
        out("sysinfo native failed\n");
        ExitProcess(13);
    }
    /* A zero-sized module-name buffer reports insufficient buffer. */
    {
        char module_path[8];
        WCHAR module_path_w[8];
        SetLastError(0);
        if (GetModuleFileNameA(0, module_path, 0) != 0 ||
            GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            out("sysinfo module name buffer failed\n");
            ExitProcess(69);
        }
        SetLastError(0);
        if (GetModuleFileNameW(0, module_path_w, 0) != 0 ||
            GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            out("sysinfo module name wide buffer failed\n");
            ExitProcess(70);
        }
    }

    /* LocalDiscard keeps the block and its handle valid for LocalFree. */
    {
        HLOCAL m = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, 16);
        if (!m || LocalSize(m) < 16) {
            out("sysinfo local alloc failed\n");
            ExitProcess(64);
        }
        HLOCAL grown = LocalReAlloc(m, 32, LMEM_ZEROINIT);
        if (!grown || LocalSize(grown) < 32) {
            out("sysinfo local realloc failed\n");
            ExitProcess(65);
        }
        memset((BYTE*)grown, 0xAA, 32);
        HLOCAL zeroed = LocalReAlloc(grown, 64, LMEM_ZEROINIT);
        if (!zeroed || LocalSize(zeroed) != 64) {
            out("sysinfo local zero realloc failed\n");
            ExitProcess(71);
        }
        /* Zeroing must start at the requested old size (32), not at the
         * allocator's larger usable size. */
        for (int i = 32; i < 64; i++) {
            if (((BYTE*)zeroed)[i]) {
                out("sysinfo local zero gap failed\n");
                ExitProcess(72);
            }
        }
        grown = zeroed;
        HGLOBAL g = GlobalAlloc(GMEM_FIXED, 10);
        if (!g || GlobalSize(g) != 10) {
            out("sysinfo global size failed\n");
            ExitProcess(73);
        }
        GlobalFree(g);
        HGLOBAL mv = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, 8);
        if (!mv || GlobalLock(mv) != mv || GlobalLock(mv) != mv ||
            (GlobalFlags(mv) & 0xff) != 2) {
            out("sysinfo global lock failed\n");
            ExitProcess(74);
        }
        if (!GlobalUnlock(mv) || (GlobalFlags(mv) & 0xff) != 1) {
            out("sysinfo global unlock first failed\n");
            ExitProcess(75);
        }
        if (GlobalUnlock(mv) || (GlobalFlags(mv) & 0xff) != 0) {
            out("sysinfo global unlock last failed\n");
            ExitProcess(76);
        }
        SetLastError(0);
        if (GlobalUnlock(mv) || GetLastError() != ERROR_NOT_LOCKED) {
            out("sysinfo global unlock unlocked failed\n");
            ExitProcess(77);
        }
        GlobalFree(mv);
        /* LocalDiscard expands to LocalReAlloc(h, 0, LMEM_MOVEABLE): the
         * block is discarded but the handle must stay valid until LocalFree. */
        HLOCAL discarded = LocalReAlloc(grown, 0, LMEM_MOVEABLE);
        if (discarded != grown) {
            out("sysinfo local discard failed\n");
            ExitProcess(66);
        }
        if (LocalFree(grown) != 0) {
            out("sysinfo local free failed\n");
            ExitProcess(67);
        }
        SetLastError(0);
        if (LocalDiscard(0) != 0 || GetLastError() != ERROR_INVALID_HANDLE) {
            out("sysinfo local discard null failed\n");
            ExitProcess(68);
        }
    }
    {
        char line[64];
        char* p = line;
        const char* tag = "sysinfo cpus=";
        while (*tag)
            *p++ = *tag++;
        p = put_u32(p, si_cpu.dwNumberOfProcessors);
        *p++ = '\n';
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, (DWORD)(p - line), &written, 0);
    }
    out("sysinfo ok\n");
    ExitProcess(0);
}
