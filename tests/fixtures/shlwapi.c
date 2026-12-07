#include <windows.h>
#include <shlwapi.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    char path[260];
    if (!PathCombineA(path, "C:\\foo", "bar.txt") ||
        lstrcmpA(path, "C:\\foo\\bar.txt") != 0) {
        out("shlwapi combine failed\n"); ExitProcess(1);
    }
    if (!PathRemoveFileSpecA(path) || lstrcmpA(path, "C:\\foo") != 0) {
        out("shlwapi removedir failed\n"); ExitProcess(2);
    }
    if (lstrcmpA(PathFindExtensionA("C:\\foo\\bar.txt"), ".txt") != 0 ||
        lstrcmpA(PathFindFileNameA("C:\\foo\\bar.txt"), "bar.txt") != 0) {
        out("shlwapi find failed\n"); ExitProcess(3);
    }
    char strip[260];
    lstrcpyA(strip, "C:\\foo\\bar.txt");
    PathStripPathA(strip);
    if (lstrcmpA(strip, "bar.txt") != 0) { out("shlwapi strip failed\n"); ExitProcess(4); }

    char canon[260];
    if (!PathCanonicalizeA(canon, "C:\\foo\\..\\bar") || lstrcmpA(canon, "C:\\bar") != 0) {
        out("shlwapi canonicalize failed\n"); ExitProcess(5);
    }
    {
        char rooted[260];
        if (!PathCanonicalizeA(canon, "C:foo") || lstrcmpA(canon, "C:foo") != 0 ||
            !PathCanonicalizeA(canon, "C:\\") || lstrcmpA(canon, "C:\\") != 0 ||
            !PathCombineA(rooted, "\\", "file") || lstrcmpA(rooted, "\\file") != 0 ||
            !PathCanonicalizeA(rooted, "\\foo\\..\\bar") || lstrcmpA(rooted, "\\bar") != 0 ||
            !PathCanonicalizeA(rooted, "\\\\server\\share\\dir\\..\\file") ||
            lstrcmpA(rooted, "\\\\server\\share\\file") != 0 ||
            !PathCanonicalizeA(rooted, "C:a\\..\\..") ||
            lstrcmpA(rooted, "C:..") != 0) {
            out("shlwapi canonicalize roots failed\n"); ExitProcess(21);
        }
        {
            WCHAR wpath[260], wcanon[260];
            int i;
            lstrcpyW(wpath, L"C:\\");
            for (i = 0; i < 140; i++)
                wpath[3 + i] = 0x00E9;
            lstrcpyW(wpath + 143, L"\\..\\x");
            if (!PathCanonicalizeW(wcanon, wpath) || lstrcmpW(wcanon, L"C:\\x") != 0) {
                out("shlwapi canonicalize wide length failed\n"); ExitProcess(24);
            }
        }
        if (!PathMatchSpecA("subdir", "*.*") || !PathMatchSpecA("a.txt", "*.txt") ||
            PathMatchSpecA("a.txt", "*.doc") ||
            !PathMatchSpecA("axbyc", "a*b*c") || !PathMatchSpecA("axxb", "a**b") ||
            PathMatchSpecA("axbyd", "a*b*c") || !PathMatchSpecW(L"axbyc", L"a*b*c")) {
            out("shlwapi wildcard rules failed\n"); ExitProcess(22);
        }
    }
    if (!PathMatchSpecA("C:\\foo\\bar.txt", "*.txt") ||
        !PathFileExistsA("C:\\") || !PathIsDirectoryA("C:\\") ||
        !PathIsRelativeA("foo\\bar")) {
        out("shlwapi path checks failed\n"); ExitProcess(6);
    }
    if (PathFileExistsW(0) || PathIsDirectoryW(0) ||
        PathIsDirectoryA("C:\\") != FILE_ATTRIBUTE_DIRECTORY ||
        PathIsDirectoryW(L"C:\\") != FILE_ATTRIBUTE_DIRECTORY) {
        out("shlwapi directory attributes failed\n"); ExitProcess(20);
    }
    if (StrCmpIW(L"AbC", L"abc") != 0 || !StrStrIA("HelloWorld", "world") ||
        !StrStrA("HelloWorld", "World")) {
        out("shlwapi string checks failed\n"); ExitProcess(7);
    }
    {
        const char sample[] = "abaac";
        if (StrRChrA(sample, sample + 3, 'a') != sample + 2 ||
            StrRChrA(sample, sample + 2, 'a') != sample ||
            StrRChrA(sample, sample, 'a') || StrRChrA(sample, 0, 'a') != sample + 3) {
            out("shlwapi reverse search bound failed\n"); ExitProcess(23);
        }
    }
    char* dup = StrDupA("duplicate");
    if (!dup || lstrcmpA(dup, "duplicate") != 0) { out("shlwapi dup failed\n"); ExitProcess(8); }
    LocalFree(dup);
    char cat[64];
    lstrcpyA(cat, "abc");
    if (!StrCatBuffA(cat, "def", sizeof(cat)) || lstrcmpA(cat, "abcdef") != 0) {
        out("shlwapi cat failed\n"); ExitProcess(9);
    }
    char add[64];
    lstrcpyA(add, "C:\\foo");
    if (!PathAddBackslashA(add) || lstrcmpA(add, "C:\\foo\\") != 0) {
        out("shlwapi backslash failed\n"); ExitProcess(10);
    }
    {
        struct { WCHAR path[MAX_PATH]; WCHAR guard; } wide;
        wide.guard = 0x5a5a;
        if (PathCombineW(wide.path, 0, L"file") != wide.path ||
            lstrcmpW(wide.path, L"file") || wide.guard != 0x5a5a ||
            PathAppendW(wide.path, L"\\next") != TRUE ||
            lstrcmpW(wide.path, L"file\\next") || wide.guard != 0x5a5a) {
            out("shlwapi wide paths failed\n"); ExitProcess(11);
        }
        if (PathCanonicalizeA(canon, "C:\\foo\\..\\bar") != TRUE ||
            PathAppendA(path, "child") != TRUE) {
            out("shlwapi path BOOL result failed\n"); ExitProcess(12);
        }
        for (int i = 0; i < MAX_PATH - 1; ++i) wide.path[i] = L'a';
        wide.path[MAX_PATH - 1] = 0;
        if (PathAppendW(wide.path, L"x") || wide.guard != 0x5a5a) {
            out("shlwapi path overflow failed\n"); ExitProcess(13);
        }
    }
    {
        struct { char path[MAX_PATH]; char guard; } narrow;
        struct { WCHAR path[MAX_PATH]; WCHAR guard; } wide;
        narrow.guard = 0x5a; wide.guard = 0x5a5a;
        for (int i = 0; i < MAX_PATH - 1; ++i) { narrow.path[i] = 'a'; wide.path[i] = L'a'; }
        narrow.path[MAX_PATH - 1] = 0; wide.path[MAX_PATH - 1] = 0;
        if (PathAddBackslashA(narrow.path) || PathAddBackslashW(wide.path) ||
            narrow.guard != 0x5a || wide.guard != 0x5a5a ||
            narrow.path[MAX_PATH - 1] || wide.path[MAX_PATH - 1]) {
            out("shlwapi backslash bounds failed\n"); ExitProcess(14);
        }
        lstrcpyA(narrow.path, "C:\\file"); lstrcpyW(wide.path, L"C:\\file");
        if (!PathRemoveFileSpecA(narrow.path) || lstrcmpA(narrow.path, "C:\\") ||
            !PathRemoveFileSpecW(wide.path) || lstrcmpW(wide.path, L"C:\\") ||
            PathRemoveFileSpecA(narrow.path) || PathRemoveFileSpecW(wide.path)) {
            out("shlwapi remove root failed\n"); ExitProcess(15);
        }
        lstrcpyA(narrow.path, "C:\\dir\\file"); lstrcpyW(wide.path, L"C:\\dir\\file");
        if (PathStripToRootA(narrow.path) != TRUE || lstrcmpA(narrow.path, "C:\\") ||
            PathStripToRootW(wide.path) != TRUE || lstrcmpW(wide.path, L"C:\\")) {
            out("shlwapi strip root failed\n"); ExitProcess(16);
        }
        lstrcpyA(narrow.path, "relative\\file"); lstrcpyW(wide.path, L"relative\\file");
        if (PathStripToRootA(narrow.path) || PathStripToRootW(wide.path)) {
            out("shlwapi relative root failed\n"); ExitProcess(17);
        }
        if (!PathIsUNCServerShareW(L"\\\\server\\share") ||
            PathIsUNCServerShareW(L"\\\\server") ||
            PathIsUNCServerShareW(L"\\\\server\\share\\file")) {
            out("shlwapi wide unc failed\n"); ExitProcess(18);
        }
    }
    {
        typedef BOOL (WINAPI *NetworkPathA)(LPCSTR);
        typedef BOOL (WINAPI *NetworkPathW)(LPCWSTR);
        HMODULE shlwapi = LoadLibraryA("shlwapi.dll");
        NetworkPathA network_a = shlwapi ? (NetworkPathA)GetProcAddress(shlwapi, "PathIsNetworkPathA") : 0;
        NetworkPathW network_w = shlwapi ? (NetworkPathW)GetProcAddress(shlwapi, "PathIsNetworkPathW") : 0;
        if (!network_a || !network_w ||
            !network_a("\\\\server\\share\\file") || !network_w(L"\\\\server\\share\\file") ||
            !network_a("\\\\server") || !network_w(L"\\\\server") ||
            network_a("C:\\local") || network_w(L"C:\\local") ||
            network_a("relative") || network_w(L"relative") ||
            network_a("") || network_w(L"")) {
            out("shlwapi network path failed\n"); ExitProcess(19);
        }
    }
    {
        DWORD n = sizeof(canon);
        if (UrlCanonicalizeA("http://example.com/a/b", canon, &n, 0) != S_OK ||
            lstrcmpA(canon, "http://example.com/a/b")) {
            out("shlwapi url canonicalization failed\n"); ExitProcess(21);
        }
        n = sizeof(canon);
        if (UrlCanonicalizeA("http://example.com/a/../b?x=../y#frag/../z", canon, &n, 0) != S_OK ||
            lstrcmpA(canon, "http://example.com/b?x=../y#frag/../z")) {
            out("shlwapi url query preservation failed\n"); ExitProcess(24);
        }
        n = sizeof(canon);
        if (UrlCombineA("http://example.com/a/file", "next", canon, &n, 0) != S_OK ||
            lstrcmpA(canon, "http://example.com/a/next")) {
            out("shlwapi url combine failed\n"); ExitProcess(22);
        }
    }
    {
        char slash_path[64] = "dir/sub/file.txt";
        PathRemoveExtensionA(slash_path);
        if (lstrcmpA(slash_path, "dir/sub/file")) {
            out("shlwapi forward slash extension failed\n"); ExitProcess(23);
        }
    }
    out("shlwapi ok\n");
    ExitProcess(0);
}
