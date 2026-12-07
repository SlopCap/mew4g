#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    HKEY key = 0;
    DWORD disp = 0;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, "Software\\Mew4gTest", 0, 0, 0,
                        KEY_ALL_ACCESS, 0, &key, &disp) != 0) {
        out("registry create failed\n");
        ExitProcess(1);
    }
    const char text[] = "hello registry";
    if (RegSetValueExA(key, "Text", 0, REG_SZ, (const BYTE*)text, sizeof(text)) != 0) {
        out("registry set text failed\n");
        ExitProcess(2);
    }
    {
        char guard[4] = {'X', 'X', 'X', 'X'};
        WCHAR wide_guard[4] = {L'X', L'X', L'X', L'X'};
        LONG bad = -1;
        if (RegSetValueA(key, 0, REG_SZ, "default value", 0) ||
            RegQueryValueA(key, 0, guard, &bad) != ERROR_INVALID_PARAMETER ||
            guard[0] != 'X' || bad != -1 ||
            RegQueryValueW(key, 0, wide_guard, &bad) != ERROR_INVALID_PARAMETER ||
            wide_guard[0] != L'X' || RegQueryValueA(key, 0, guard, 0) != ERROR_INVALID_PARAMETER ||
            RegQueryValueW(key, 0, wide_guard, 0) != ERROR_INVALID_PARAMETER ||
            RegDeleteValueA(key, 0)) {
            out("registry negative query size failed\n"); ExitProcess(32);
        }
    }
    DWORD number = 123456;
    if (RegSetValueExA(key, "Number", 0, REG_DWORD, (const BYTE*)&number, 4) != 0) {
        out("registry set dword failed\n");
        ExitProcess(3);
    }

    char buf[64];
    DWORD type = 0;
    DWORD size = sizeof(buf);
    if (RegQueryValueExA(key, "Text", 0, &type, (BYTE*)buf, &size) != 0 ||
        type != REG_SZ || lstrcmpA(buf, text) != 0) {
        out("registry query text failed\n");
        ExitProcess(4);
    }
    DWORD value = 0;
    size = sizeof(value);
    if (RegQueryValueExA(key, "Number", 0, &type, (BYTE*)&value, &size) != 0 ||
        type != REG_DWORD || value != 123456) {
        out("registry query dword failed\n");
        ExitProcess(5);
    }

    HKEY sub = 0;
    if (RegCreateKeyExA(key, "Child", 0, 0, 0, KEY_ALL_ACCESS, 0, &sub, &disp) != 0) {
        out("registry child failed\n");
        ExitProcess(6);
    }

    char name[64];
    DWORD short_len = 3;
    name[0] = 'X';
    if (RegEnumKeyExA(key, 0, name, &short_len, 0, 0, 0, 0) != ERROR_MORE_DATA ||
        name[0] != 'X') {
        out("registry short enum failed\n");
        ExitProcess(11);
    }
    WCHAR wname[64];
    DWORD wide_len = 64;
    if (RegEnumKeyExW(key, 99, wname, &wide_len, 0, 0, 0, 0) != ERROR_NO_MORE_ITEMS) {
        out("registry wide enum end failed\n");
        ExitProcess(12);
    }
    DWORD name_len = sizeof(name);
    if (RegEnumKeyExA(key, 0, name, &name_len, 0, 0, 0, 0) != 0 ||
        lstrcmpA(name, "Child") != 0 || name_len != 5) {
        out("registry enum key failed\n");
        ExitProcess(7);
    }

    DWORD subkeys = 0, values = 0;
    if (RegQueryInfoKeyA(key, 0, 0, 0, &subkeys, 0, 0, &values, 0, 0, 0, 0) != 0 ||
        subkeys != 1 || values != 2) {
        out("registry info failed\n");
        ExitProcess(8);
    }

    {
        WCHAR exact_key[6], exact_value[5];
        DWORD key_len = 6, value_len = 5;
        if (RegEnumKeyExW(key, 0, exact_key, &key_len, 0, 0, 0, 0) ||
            key_len != 5 || lstrcmpW(exact_key, L"Child") ||
            RegEnumValueW(key, 0, exact_value, &value_len, 0, 0, 0, 0) ||
            value_len != 4 || lstrcmpW(exact_value, L"Text")) {
            out("registry wide exact buffer failed\n"); ExitProcess(18);
        }
        HKEY unicode_child = 0;
        const WCHAR* unicode_key = L"\x9577\x9577\x9577\x9577\x9577\x9577";
        const WCHAR* unicode_value = L"\x5024\x5024\x5024\x5024\x5024\x5024\x5024";
        DWORD max_key = 0, max_name = 0, max_class = 99, class_len = 8;
        WCHAR cls[8] = { L'X' };
        if (RegCreateKeyExW(key, unicode_key, 0, 0, 0, KEY_ALL_ACCESS, 0, &unicode_child, 0) ||
            RegSetValueExW(key, unicode_value, 0, REG_DWORD, (const BYTE*)&number, sizeof(number)) ||
            RegQueryInfoKeyW(key, cls, &class_len, 0, 0, &max_key, &max_class, 0,
                             &max_name, 0, 0, 0) || max_key != 6 || max_name != 7 ||
            max_class != 0 || class_len != 0 || cls[0] != 0 ||
            RegCloseKey(unicode_child) || RegDeleteKeyW(key, unicode_key) ||
            RegDeleteValueW(key, unicode_value)) {
            out("registry wide info failed\n"); ExitProcess(19);
        }
        char cls_a[2] = { 'X', 0 };
        class_len = sizeof(cls_a);
        if (RegQueryInfoKeyA(key, cls_a, &class_len, 0, 0, 0, 0, 0, 0, 0, 0, 0) ||
            class_len != 0 || cls_a[0] != 0) {
            out("registry ansi class failed\n"); ExitProcess(20);
        }
    }

    {
        const BYTE ansi[] = {0x80, 0x00, 0xe9, 0x00, 0x00};
        const WCHAR expected[] = {0x20ac, 0, 0x00e9, 0, 0};
        WCHAR wide[5]; BYTE back[5];
        DWORD bytes = sizeof(wide);
        if (RegSetValueExA(key, "Encoding", 0, REG_MULTI_SZ, ansi, sizeof(ansi)) ||
            RegQueryValueExW(key, L"Encoding", 0, &type, (BYTE*)wide, &bytes) ||
            bytes != sizeof(expected) || type != REG_MULTI_SZ ||
            wide[0] != expected[0] || wide[1] != 0 || wide[2] != expected[2] ||
            wide[3] != 0 || wide[4] != 0) {
            out("registry ansi to wide encoding failed\n"); ExitProcess(21);
        }
        bytes = sizeof(back);
        if (RegSetValueExW(key, L"Encoding", 0, REG_MULTI_SZ, (const BYTE*)expected, sizeof(expected)) ||
            RegQueryValueExA(key, "Encoding", 0, &type, back, &bytes) ||
            bytes != sizeof(ansi) || back[0] != 0x80 || back[1] != 0 ||
            back[2] != 0xe9 || back[3] != 0 || back[4] != 0 ||
            RegDeleteValueA(key, "Encoding")) {
            out("registry wide to ansi encoding failed\n"); ExitProcess(22);
        }
    }
    {
        char username[5]; WCHAR wide_name[5]; DWORD alen = 4, wlen = 4;
        if (GetUserNameA(username, &alen) || GetLastError() != ERROR_INSUFFICIENT_BUFFER || alen != 5 ||
            GetUserNameW(wide_name, &wlen) || GetLastError() != ERROR_INSUFFICIENT_BUFFER || wlen != 5 ||
            !GetUserNameA(username, &alen) || alen != 5 || lstrcmpA(username, "user") ||
            !GetUserNameW(wide_name, &wlen) || wlen != 5 || lstrcmpW(wide_name, L"user")) {
            out("registry username sizing failed\n"); ExitProcess(30);
        }
        HKEY connected = 0;
        if (RegConnectRegistryA("\\\\remote", HKEY_LOCAL_MACHINE, &connected) != ERROR_BAD_NETPATH || connected ||
            RegConnectRegistryA(0, HKEY_LOCAL_MACHINE, &connected) || !connected || RegCloseKey(connected)) {
            out("registry remote connection failed\n"); ExitProcess(31);
        }
    }
    {
        typedef LSTATUS (WINAPI *GetA)(HKEY,LPCSTR,LPCSTR,DWORD,LPDWORD,PVOID,LPDWORD);
        typedef LSTATUS (WINAPI *GetW)(HKEY,LPCWSTR,LPCWSTR,DWORD,LPDWORD,PVOID,LPDWORD);
        HMODULE adv = GetModuleHandleA("advapi32.dll");
        GetA get_a = (GetA)GetProcAddress(adv, "RegGetValueA");
        GetW get_w = (GetW)GetProcAddress(adv, "RegGetValueW");
        BYTE short_text[] = {'a', 'b'}; WCHAR wide_text[4];
        DWORD bytes = 2; char short_buf[4] = {'X','X','X','X'};
        if (!get_a || !get_w || RegSetValueExA(key, "Raw", 0, REG_SZ, short_text, 2) ||
            get_a(key, 0, "Raw", 2 | 0x20000000u, &type, short_buf, &bytes) != ERROR_MORE_DATA ||
            bytes != 3 || short_buf[0] || short_buf[1] || short_buf[2] != 'X') {
            out("registry get short string failed\n"); ExitProcess(23);
        }
        bytes = sizeof(wide_text);
        if (get_w(key, 0, L"Raw", 2, &type, wide_text, &bytes) || bytes != 6 ||
            wide_text[0] != 'a' || wide_text[1] != 'b' || wide_text[2] ||
            RegDeleteValueA(key, "Raw")) {
            out("registry get wide termination failed\n"); ExitProcess(24);
        }
        bytes = sizeof(value); value = 0xffffffffu;
        if (get_a(key, 0, "Number", 2 | 0x20000000u, &type, &value, &bytes) != ERROR_UNSUPPORTED_TYPE ||
            value != 0 || type != REG_DWORD) {
            out("registry get type restriction failed\n"); ExitProcess(25);
        }
        const WCHAR expand[] = L"%MEW4G_EXPAND%/tail";
        WCHAR result[32];
        if (!SetEnvironmentVariableW(L"MEW4G_EXPAND", L"hello") ||
            RegSetValueExW(key, L"Expand", 0, REG_EXPAND_SZ, (const BYTE*)expand, sizeof(expand))) {
            out("registry get expand setup failed\n"); ExitProcess(26);
        }
        bytes = sizeof(result);
        if (get_w(key, 0, L"Expand", 2, &type, result, &bytes) || type != REG_SZ ||
            lstrcmpW(result, L"hello/tail") || bytes != 22) {
            out("registry get expand failed\n"); ExitProcess(27);
        }
        bytes = sizeof(result);
        if (get_w(key, 0, L"Expand", 4 | 0x10000000u, &type, result, &bytes) ||
            type != REG_EXPAND_SZ || lstrcmpW(result, expand) ||
            RegDeleteValueW(key, L"Expand") || !SetEnvironmentVariableW(L"MEW4G_EXPAND", 0)) {
            out("registry get noexpand failed\n"); ExitProcess(28);
        }
        if (RegSaveKeyA(key, "C:\\not-created.hiv", 0) != ERROR_CALL_NOT_IMPLEMENTED ||
            RegLoadKeyA(HKEY_CURRENT_USER, "unused", "C:\\absent.hiv") != ERROR_CALL_NOT_IMPLEMENTED ||
            RegNotifyChangeKeyValue(key, FALSE, REG_NOTIFY_CHANGE_LAST_SET, 0, FALSE) != ERROR_CALL_NOT_IMPLEMENTED) {
            out("registry unsupported operations failed\n"); ExitProcess(29);
        }
    }
    const char multi[] = {'a', 0, 'b', 0, 0};
    char multi_out[sizeof(multi)];
    if (RegSetValueExA(key, "Multi", 0, REG_MULTI_SZ, (const BYTE*)multi, sizeof(multi)) != 0) {
        out("registry multi set failed\n");
        ExitProcess(13);
    }
    size = sizeof(multi_out);
    if (RegQueryValueExA(key, "Multi", 0, &type, (BYTE*)multi_out, &size) != 0 ||
        size != sizeof(multi) || multi_out[0] != 'a' || multi_out[1] != 0 ||
        multi_out[2] != 'b' || multi_out[3] != 0 || multi_out[4] != 0) {
        out("registry multi query failed\n");
        ExitProcess(14);
    }
    if (RegDeleteKeyA(key, "Child") != 0 ||
        RegQueryInfoKeyA(sub, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0) == 0) {
        out("registry deleted handle failed\n");
        ExitProcess(15);
    }
    HKEY replacement = 0;
    if (RegCreateKeyExA(key, "Child", 0, 0, 0, KEY_ALL_ACCESS, 0, &replacement, &disp) != 0 ||
        RegCloseKey(sub) != 0 || RegCloseKey(replacement) != 0 || RegDeleteKeyA(key, "Child") != 0) {
        out("registry recreate failed\n");
        ExitProcess(16);
    }
    HANDLE event = CreateEventA(0, FALSE, FALSE, 0);
    if (!event || RegCloseKey((HKEY)event) != ERROR_INVALID_HANDLE || !SetEvent(event) ||
        !CloseHandle(event)) {
        out("registry invalid handle failed\n");
        ExitProcess(17);
    }

    RegCloseKey(key);
    if (RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\Mew4gTest", 0, KEY_READ, &key) != 0) {
        out("registry reopen failed\n");
        ExitProcess(9);
    }
    RegCloseKey(key);
    if (RegDeleteKeyA(HKEY_CURRENT_USER, "Software\\Mew4gTest") != 0) {
        out("registry delete failed\n");
        ExitProcess(10);
    }

    out("registry ok\n");
    ExitProcess(0);
}
