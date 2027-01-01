#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

typedef struct {
    DWORD Mask;
    WORD Group;
    WORD Reserved[3];
} TestGroupAffinity;

typedef BOOL (WINAPI *SetThreadGroupAffinityFn)(HANDLE, const TestGroupAffinity*, TestGroupAffinity*);
typedef BOOL (WINAPI *GetThreadGroupAffinityFn)(HANDLE, TestGroupAffinity*);

static int has_env(const char* block, const char* want) {
    const char* p = block;
    while (*p) {
        if (lstrcmpA(p, want) == 0)
            return 1;
        p += lstrlenA(p) + 1;
    }
    return 0;
}

void entry(void) {
    if (GetProcessId(GetCurrentProcess()) != 1) { out("proc id failed\n"); ExitProcess(1); }
    if (GetThreadId(GetCurrentThread()) == 0) { out("proc thread id failed\n"); ExitProcess(2); }
    {
        DWORD count = 0x12345678, exit_code = 0;
        BOOL wow64 = TRUE;
        if (TerminateProcess((HANDLE)0x1234, 99) || GetLastError() != ERROR_INVALID_HANDLE ||
            TerminateProcess(GetCurrentThread(), 99) || GetLastError() != ERROR_INVALID_HANDLE ||
            !GetExitCodeProcess(GetCurrentProcess(), &exit_code) || exit_code != STILL_ACTIVE ||
            GetExitCodeProcess(0, &exit_code) || GetLastError() != ERROR_INVALID_HANDLE ||
            GetExitCodeProcess(GetCurrentProcess(), 0) || GetLastError() != ERROR_INVALID_PARAMETER ||
            IsWow64Process((HANDLE)0x1234, &wow64) || GetLastError() != ERROR_INVALID_HANDLE || !wow64 ||
            !IsWow64Process(GetCurrentProcess(), &wow64) || wow64 ||
            GetProcessId((HANDLE)0x1234) || GetLastError() != ERROR_INVALID_HANDLE ||
            GetThreadId((HANDLE)0x1234) || GetLastError() != ERROR_INVALID_HANDLE ||
            GetProcessHandleCount((HANDLE)0x1234, &count) || GetLastError() != ERROR_INVALID_HANDLE ||
            count != 0x12345678 || GetProcessHandleCount(GetCurrentProcess(), 0) ||
            GetLastError() != ERROR_INVALID_PARAMETER) {
            out("proc invalid handle failed\n"); ExitProcess(12);
        }
    }
    {
        typedef LONG (WINAPI *QueryProcess)(HANDLE, ULONG, void*, ULONG, ULONG*);
        typedef LONG (WINAPI *QuerySystem)(ULONG, void*, ULONG, ULONG*);
        typedef void (WINAPI *GetNtVersion)(DWORD*, DWORD*, DWORD*);
        HMODULE ntdll = GetModuleHandleA("ntdll.dll");
        QueryProcess query = (QueryProcess)GetProcAddress(ntdll, "NtQueryInformationProcess");
        QuerySystem system = (QuerySystem)GetProcAddress(ntdll, "NtQuerySystemInformation");
        GetNtVersion version = (GetNtVersion)GetProcAddress(ntdll, "RtlGetNtVersionNumbers");
        DWORD major = 0, minor = 99, build = 0;
        if (!version) { out("proc nt version export missing\n"); ExitProcess(13); }
        version(&major, &minor, &build);
        /* Windows 7 is reported here on purpose so Windows 7-era CRT DLLs
         * accept the version in their DllMain; GetVersionExW reports 10.0. */
        if (major != 6 || minor != 1 || build != (0xf0000000u | 7601u)) {
            out("proc nt version failed\n"); ExitProcess(13);
        }
        typedef LONG (WINAPI *QueryFile)(HANDLE, void*, void*, ULONG, ULONG);
        QueryFile file = (QueryFile)GetProcAddress(ntdll, "NtQueryInformationFile");
        DWORD basic[6] = {0}, result = 0, length = 0;
        BYTE sys[44] = {0}; SYSTEM_INFO si;
        GetSystemInfo(&si);
        if (!query || !system || !file ||
            file(INVALID_HANDLE_VALUE, 0, 0, 0, 0) != (LONG)0xc0000002 ||
            query(GetCurrentProcess(), 0, basic, 4, &length) != (LONG)0xc0000004 || length != 24 ||
            query(GetCurrentProcess(), 0, basic, sizeof(basic), &length) ||
            length != sizeof(basic) || !basic[1] || basic[4] != GetCurrentProcessId() ||
            query(GetCurrentProcess(), 7, &result, sizeof(result), &length) || result != 0 ||
            query((HANDLE)0x1234, 0, basic, sizeof(basic), &length) != (LONG)0xc0000008 ||
            system(0, sys, 24, &length) != (LONG)0xc0000004 || length != 44 ||
            system(0, sys, sizeof(sys), &length) || length != 44 ||
            *(DWORD*)(sys + 8) != si.dwPageSize || sys[40] != si.dwNumberOfProcessors ||
            system(4, sys, sizeof(sys), &length) == 0) {
            out("proc ntdll information failed\n"); ExitProcess(11);
        }
    }
    FILETIME a, b, c, d, now;
    Sleep(250);
    GetSystemTimeAsFileTime(&now);
    if (!GetProcessTimes(GetCurrentProcess(), &a, &b, &c, &d) ||
        ((((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime) -
         (((ULONGLONG)a.dwHighDateTime << 32) | a.dwLowDateTime)) < 2000000ULL) {
        out("proc creation time failed\n"); ExitProcess(26);
    }
    if (!GetThreadTimes(GetCurrentThread(), &a, &b, &c, &d)) {
        out("proc times failed\n");
        ExitProcess(3);
    }
    {
        DWORD pm = 0x1234, sm = 0x5678;
        DWORD real_pm = 0, real_sm = 0;
        if (!GetProcessAffinityMask(GetCurrentProcess(), &real_pm, &real_sm) || !real_sm) {
            out("proc affinity query failed\n"); ExitProcess(14);
        }
        if (!SetThreadAffinityMask(GetCurrentThread(), real_pm) ||
            !SetProcessAffinityMask(GetCurrentProcess(), 1) ||
            !GetProcessAffinityMask(GetCurrentProcess(), &pm, &sm) || pm != 1 || sm != real_sm ||
            !SetProcessAffinityMask(GetCurrentProcess(), real_pm)) {
            out("proc affinity restoration failed\n"); ExitProcess(25);
        }
        pm = 0x1234; sm = 0x5678;
        if (GetProcessTimes((HANDLE)0x1234, &a, &b, &c, &d) || GetLastError() != ERROR_INVALID_HANDLE ||
            GetThreadTimes((HANDLE)0x1234, &a, &b, &c, &d) || GetLastError() != ERROR_INVALID_HANDLE ||
            GetProcessTimes(GetCurrentProcess(), 0, &b, &c, &d) || GetLastError() != ERROR_INVALID_PARAMETER ||
            GetThreadTimes(GetCurrentThread(), &a, 0, &c, &d) || GetLastError() != ERROR_INVALID_PARAMETER ||
            GetPriorityClass((HANDLE)0x1234) || GetLastError() != ERROR_INVALID_HANDLE ||
            SetPriorityClass(GetCurrentProcess(), 0) || GetLastError() != ERROR_INVALID_PARAMETER ||
            SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS) || GetLastError() != ERROR_CALL_NOT_IMPLEMENTED ||
            !SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS) ||
            GetProcessAffinityMask((HANDLE)0x1234, &pm, &sm) || GetLastError() != ERROR_INVALID_HANDLE ||
            pm != 0x1234 || sm != 0x5678 ||
            SetProcessAffinityMask(GetCurrentProcess(), 0) || GetLastError() != ERROR_INVALID_PARAMETER ||
            SetProcessAffinityMask(GetCurrentProcess(), ~real_sm) || GetLastError() != ERROR_INVALID_PARAMETER ||
            SetThreadAffinityMask((HANDLE)0x1234, 1) || GetLastError() != ERROR_INVALID_HANDLE ||
            SetThreadAffinityMask(GetCurrentThread(), 0) || GetLastError() != ERROR_INVALID_PARAMETER ||
            !SetThreadAffinityMask(GetCurrentThread(), 1)) {
            out("proc times priority affinity validation failed\n"); ExitProcess(14);
        }
        {
            SetThreadGroupAffinityFn set_group = (SetThreadGroupAffinityFn)(void*)GetProcAddress(
                GetModuleHandleA("kernel32.dll"), "SetThreadGroupAffinity");
            GetThreadGroupAffinityFn get_group = (GetThreadGroupAffinityFn)(void*)GetProcAddress(
                GetModuleHandleA("kernel32.dll"), "GetThreadGroupAffinity");
            TestGroupAffinity ga = {0, 0, {0, 0, 0}}, prev, got;
            if (!set_group || !get_group) {
                out("proc group affinity exports missing\n"); ExitProcess(27);
            }
            got.Mask = 0xcccccccc;
            got.Group = 0xcccc;
            got.Reserved[0] = got.Reserved[1] = got.Reserved[2] = 0xcccc;
            if (!get_group(GetCurrentThread(), &got) || got.Mask != 1 || got.Group != 0 ||
                got.Reserved[0] || got.Reserved[1] || got.Reserved[2]) {
                out("proc group affinity query failed\n"); ExitProcess(28);
            }
            ga.Mask = real_pm;
            prev.Mask = 0xcccccccc;
            prev.Group = 0xcccc;
            prev.Reserved[0] = prev.Reserved[1] = prev.Reserved[2] = 0xcccc;
            if (!set_group(GetCurrentThread(), &ga, &prev) || prev.Mask != 1 || prev.Group != 0 ||
                prev.Reserved[0] || prev.Reserved[1] || prev.Reserved[2] ||
                !get_group(GetCurrentThread(), &got) || got.Mask != real_pm || got.Group != 0) {
                out("proc group affinity set failed\n"); ExitProcess(29);
            }
            ga.Mask = 0;
            if (set_group((HANDLE)0x1234, &ga, &prev) || GetLastError() != ERROR_INVALID_HANDLE ||
                set_group(GetCurrentThread(), 0, &prev) || GetLastError() != ERROR_INVALID_PARAMETER ||
                set_group(GetCurrentThread(), &ga, &prev) || GetLastError() != ERROR_INVALID_PARAMETER) {
                out("proc group affinity validation failed\n"); ExitProcess(30);
            }
            ga.Mask = real_pm;
            ga.Group = 1;
            if (set_group(GetCurrentThread(), &ga, &prev) || GetLastError() != ERROR_INVALID_PARAMETER ||
                get_group((HANDLE)0x1234, &got) || GetLastError() != ERROR_INVALID_HANDLE ||
                get_group(GetCurrentThread(), 0) || GetLastError() != ERROR_INVALID_PARAMETER) {
                out("proc group affinity group validation failed\n"); ExitProcess(31);
            }
        }
    }
    {
        unsigned long long cpu =
            (((unsigned long long)c.dwHighDateTime << 32) | c.dwLowDateTime) +
            (((unsigned long long)d.dwHighDateTime << 32) | d.dwLowDateTime);
        if (cpu > 10ull * 365 * 24 * 3600 * 10000000ull) {
            out("proc thread times failed\n"); ExitProcess(20);
        }
        if (!SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST) ||
            GetThreadPriority(GetCurrentThread()) != THREAD_PRIORITY_HIGHEST) {
            out("proc thread priority failed\n"); ExitProcess(21);
        }
        SetLastError(0);
        if (SetThreadPriority(GetCurrentThread(), 3) ||
            GetLastError() != ERROR_INVALID_PARAMETER) {
            out("proc thread priority value failed\n"); ExitProcess(22);
        }
        SetLastError(0);
        if (GetThreadPriority((HANDLE)0x1234) != 0x7fffffff ||
            GetLastError() != ERROR_INVALID_HANDLE) {
            out("proc thread priority handle failed\n"); ExitProcess(23);
        }
        if (!SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL)) {
            out("proc thread priority restore failed\n"); ExitProcess(24);
        }
    }
    DWORD handles = 0;
    if (!GetProcessHandleCount(GetCurrentProcess(), &handles) || handles == 0) {
        out("proc handles failed\n");
        ExitProcess(4);
    }
    if (GetPriorityClass(GetCurrentProcess()) != NORMAL_PRIORITY_CLASS) {
        out("proc priority failed\n");
        ExitProcess(5);
    }
    DWORD pmask = 0, smask = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &pmask, &smask) ||
        !pmask || !smask || (pmask & ~smask) || pmask != smask) {
        out("proc affinity failed\n");
        ExitProcess(6);
    }
    {
        char value[64];
        if (GetEnvironmentVariableA("OS", value, sizeof(value)) != 10 ||
            lstrcmpA(value, "Windows_NT") || !SetEnvironmentVariableA("TEMP", 0) ||
            GetEnvironmentVariableA("TEMP", value, sizeof(value)) ||
            GetLastError() != ERROR_ENVVAR_NOT_FOUND ||
            SetEnvironmentVariableW(L"TEMP", 0) || GetLastError() != ERROR_ENVVAR_NOT_FOUND) {
            out("proc environment default deletion failed\n"); ExitProcess(15);
        }
        char* snapshot = GetEnvironmentStringsA();
        if (!snapshot || has_env(snapshot, "TEMP=C:\\users\\user\\Temp")) {
            out("proc deleted default snapshot failed\n"); ExitProcess(16);
        }
        FreeEnvironmentStringsA(snapshot);
        if (!SetEnvironmentVariableA("TEMP", "restored") ||
            GetEnvironmentVariableA("temp", value, sizeof(value)) != 8 ||
            lstrcmpA(value, "restored")) {
            out("proc environment default recreation failed\n"); ExitProcess(17);
        }
        snapshot = GetEnvironmentStringsA();
        if (!snapshot || !has_env(snapshot, "TEMP=restored")) {
            out("proc recreated default snapshot failed\n"); ExitProcess(18);
        }
        FreeEnvironmentStringsA(snapshot);
        if (!SetEnvironmentVariableA("TEMP", "C:\\users\\user\\Temp")) {
            out("proc environment default restore failed\n"); ExitProcess(19);
        }
    }
    if (!SetEnvironmentVariableA("MEW4G_FIXTURE", "present")) {
        out("proc set env failed\n"); ExitProcess(10);
    }
    char* env = GetEnvironmentStringsA();
    if (!env || !has_env(env, "OS=Windows_NT") ||
        !has_env(env, "USERPROFILE=C:\\users\\user") ||
        !has_env(env, "MEW4G_FIXTURE=present")) {
        out("proc env failed\n");
        ExitProcess(7);
    }
    FreeEnvironmentStringsA(env);
    WCHAR* wenv = GetEnvironmentStringsW();
    if (!wenv || wenv[0] == 0) { out("proc wide env failed\n"); ExitProcess(8); }
    FreeEnvironmentStringsW(wenv);
    if (GetCurrentProcessorNumber() != 0) { out("proc cpu failed\n"); ExitProcess(9); }
    out("proc ok\n");
    ExitProcess(0);
}
