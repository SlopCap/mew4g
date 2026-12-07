#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static int contains(const char* block, const char* s) {
    for (const char* p = block; *p; p += lstrlenA(p) + 1) {
        if (lstrcmpA(p, s) == 0)
            return 1;
    }
    return 0;
}

void entry(void) {
    const char* file = "C:\\profile_test.ini";
    DeleteFileA(file);

    if (!WritePrivateProfileStringA("Game", "Name", "Bio", file) ||
        !WritePrivateProfileStringA("Game", "Count", "42", file)) {
        out("profile write failed\n"); ExitProcess(1);
    }
    char buf[256];
    if (GetPrivateProfileStringA("Game", "Name", "none", buf, sizeof(buf), file) == 0 ||
        lstrcmpA(buf, "Bio") != 0) {
        out("profile string failed\n"); ExitProcess(2);
    }
    if (GetPrivateProfileIntA("Game", "Count", 0, file) != 42) {
        out("profile int failed\n"); ExitProcess(3);
    }
    /* Leading zeros are decimal on Windows, not octal. */
    if (!WritePrivateProfileStringA("Game", "LeadingZero", "010", file) ||
        GetPrivateProfileIntA("Game", "LeadingZero", 0, file) != 10 ||
        GetPrivateProfileIntA("Game", "Missing", 9, file) != 9 ||
        !WritePrivateProfileStringA("Game", "LeadingZero", NULL, file)) {
        out("profile int decimal failed\n");
        ExitProcess(3);
    }
    char section[512];
    if (GetPrivateProfileSectionA("Game", section, sizeof(section), file) == 0 ||
        !contains(section, "Name=Bio") || !contains(section, "Count=42")) {
        out("profile section failed\n"); ExitProcess(4);
    }
    {
        char keys[64], sections[64]; WCHAR wkeys[64], wsections[64];
        DWORD n = GetPrivateProfileStringA("Game", NULL, NULL, keys, sizeof(keys), file);
        if (n != 11 || lstrcmpA(keys, "Name") || lstrcmpA(keys + 5, "Count") || keys[n] ||
            GetPrivateProfileStringW(L"Game", NULL, NULL, wkeys, 64, L"C:\\profile_test.ini") != 11 ||
            lstrcmpW(wkeys, L"Name") || lstrcmpW(wkeys + 5, L"Count") || wkeys[11] ||
            GetPrivateProfileStringA(NULL, NULL, NULL, sections, sizeof(sections), file) != 5 ||
            lstrcmpA(sections, "Game") || sections[5] ||
            GetPrivateProfileStringW(NULL, NULL, NULL, wsections, 64, L"C:\\profile_test.ini") != 5 ||
            lstrcmpW(wsections, L"Game") || wsections[5]) {
            out("profile enumeration failed\n"); ExitProcess(11);
        }
        struct { WCHAR buf[4]; WCHAR guard[2]; } shortbuf = {{1,1,1,1},{0x5555,0x7777}};
        if (GetPrivateProfileStringW(L"Game", NULL, NULL, shortbuf.buf, 4, L"C:\\profile_test.ini") != 2 ||
            shortbuf.buf[0] != L'N' || shortbuf.buf[1] != L'a' || shortbuf.buf[2] || shortbuf.buf[3] ||
            shortbuf.guard[0] != 0x5555 || shortbuf.guard[1] != 0x7777 ||
            GetPrivateProfileSectionW(L"Game", shortbuf.buf, 4, L"C:\\profile_test.ini") != 2 ||
            shortbuf.buf[2] || shortbuf.buf[3] || shortbuf.guard[0] != 0x5555 ||
            GetPrivateProfileSectionNamesW(shortbuf.buf, 4, L"C:\\profile_test.ini") != 2 ||
            shortbuf.buf[2] || shortbuf.buf[3] || shortbuf.guard[0] != 0x5555) {
            out("profile wide bounds failed\n"); ExitProcess(12);
        }
        char short_a[4];
        if (GetPrivateProfileSectionA("Game", short_a, 4, file) != 2 ||
            short_a[2] || short_a[3] ||
            GetPrivateProfileSectionNamesA(short_a, 4, file) != 2 || short_a[2] || short_a[3]) {
            out("profile ansi bounds failed\n"); ExitProcess(13);
        }
    }
    {
        WCHAR wide[32];
        if (!WritePrivateProfileStringA("Quoted", "Double", "\" hello \"", file) ||
            !WritePrivateProfileStringA("Quoted", "Single", "'value'", file) ||
            !WritePrivateProfileStringA("Quoted", "Unmatched", "'value\"", file) ||
            GetPrivateProfileStringA("Quoted", "Double", "", buf, sizeof(buf), file) != 7 ||
            lstrcmpA(buf, " hello ") ||
            GetPrivateProfileStringW(L"Quoted", L"Single", L"", wide, 32, L"C:\\profile_test.ini") != 5 ||
            lstrcmpW(wide, L"value") ||
            GetPrivateProfileStringA("Quoted", "Unmatched", "", buf, sizeof(buf), file) != 7 ||
            lstrcmpA(buf, "'value\"") ||
            GetPrivateProfileStringA("Quoted", "Single", "", buf, 3, file) != 2 ||
            lstrcmpA(buf, "va") ||
            !GetPrivateProfileSectionA("Quoted", section, sizeof(section), file) ||
            !contains(section, "Single='value'")) {
            out("profile quoted value failed\n"); ExitProcess(14);
        }
    }
    {
        WCHAR wide[32];
        if (GetPrivateProfileStringA("Game", "Missing", "  default  ", buf, sizeof(buf), file) != 9 ||
            lstrcmpA(buf, "  default") ||
            GetPrivateProfileStringW(L"Game", L"Missing", L" \t  ", wide, 32, L"C:\\profile_test.ini") != 2 ||
            lstrcmpW(wide, L" \t") ||
            GetPrivateProfileStringA("Game", "Missing", "   ", buf, sizeof(buf), file) != 0 || buf[0] ||
            GetPrivateProfileStringA("Game", "Missing", "abc  ", buf, 3, file) != 2 ||
            lstrcmpA(buf, "ab") ||
            GetPrivateProfileStringA("Game", "Missing", " default ", buf, sizeof(buf), NULL) != 8 ||
            lstrcmpA(buf, " default")) {
            out("profile default whitespace failed\n"); ExitProcess(15);
        }
    }
    if (!WritePrivateProfileStringA("Game", "Name", "New", file) ||
        GetPrivateProfileStringA("Game", "Name", "none", buf, sizeof(buf), file) == 0 ||
        lstrcmpA(buf, "New") != 0) {
        out("profile replace failed\n"); ExitProcess(5);
    }
    if (!WritePrivateProfileStringA("Game", "Count", NULL, file) ||
        GetPrivateProfileIntA("Game", "Count", 7, file) != 7) {
        out("profile delete key failed\n"); ExitProcess(6);
    }

    if (!WritePrivateProfileStringW(L"Wide", L"Key", L"Value", L"C:\\profile_test.ini")) {
        out("profile wide write failed\n"); ExitProcess(7);
    }
    WCHAR wbuf[256];
    if (GetPrivateProfileStringW(L"Wide", L"Key", L"none", wbuf, 256,
                                 L"C:\\profile_test.ini") == 0 ||
        lstrcmpW(wbuf, L"Value") != 0) {
        out("profile wide read failed\n"); ExitProcess(8);
    }
    if (GetPrivateProfileSectionW(L"Wide", wbuf, 256, L"C:\\profile_test.ini") == 0 ||
        lstrcmpW(wbuf, L"Key=Value") != 0) {
        out("profile wide section failed\n"); ExitProcess(9);
    }

    if (!WritePrivateProfileStringA("Game", NULL, NULL, file) ||
        lstrcmpA(GetPrivateProfileStringA("Game", "Name", "gone", buf, sizeof(buf), file) == 0 ?
                 "" : buf, "gone") != 0) {
        out("profile delete section failed\n"); ExitProcess(10);
    }
    DeleteFileA(file);
    if (!WritePrivateProfileStringA("WinIni", "Key", "Value", NULL) ||
        GetPrivateProfileStringA("WinIni", "Key", "", buf, sizeof(buf), NULL) != 5 ||
        lstrcmpA(buf, "Value") ||
        !WritePrivateProfileStringA("WinIni", "Key", NULL, NULL)) {
        out("profile null file failed\n"); ExitProcess(60);
    }
    out("profile ok\n");
    ExitProcess(0);
}
