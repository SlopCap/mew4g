#include <windows.h>
#include <psapi.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    HMODULE modules[256];
    DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed) ||
        needed < sizeof(HMODULE)) {
        out("psapi modules failed\n");
        ExitProcess(1);
    }
    HMODULE small[2] = {0, (HMODULE)0x12345678};
    DWORD small_needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), small, sizeof(HMODULE), &small_needed) ||
        small_needed != needed || !small[0] || small[1] != (HMODULE)0x12345678) {
        out("psapi partial module enumeration failed\n"); ExitProcess(10);
    }
    for (DWORD i = 0; i < needed / sizeof(HMODULE); i++)
        if (!modules[i]) { out("psapi null module\n"); ExitProcess(11); }
    HMODULE main_module = GetModuleHandleA(0);
    int found = 0;
    for (DWORD i = 0; i < needed / sizeof(HMODULE); i++)
        if (modules[i] == main_module)
            found = 1;
    if (!found) { out("psapi main module failed\n"); ExitProcess(2); }

    MODULEINFO mi;
    if (!GetModuleInformation(GetCurrentProcess(), main_module, &mi, sizeof(mi)) ||
        mi.lpBaseOfDll != (void*)main_module || mi.SizeOfImage == 0) {
        out("psapi module info failed\n");
        ExitProcess(3);
    }
    char file[MAX_PATH];
    if (GetModuleFileNameExA(GetCurrentProcess(), main_module, file, sizeof(file)) == 0) {
        out("psapi file name failed\n");
        ExitProcess(5);
    }
    const char* expected = file;
    for (const char* p = file; *p; ++p)
        if (*p == '\\' || *p == '/')
            expected = p + 1;
    char base[MAX_PATH];
    if (GetModuleBaseNameA(GetCurrentProcess(), main_module, base, sizeof(base)) == 0 ||
        lstrcmpiA(base, expected) != 0) {
        out("psapi base name failed\n");
        ExitProcess(4);
    }

    WCHAR short_base[3] = {0, 0, 0x5a5a};
    if (GetModuleBaseNameW(GetCurrentProcess(), main_module, short_base, 2) != 1 ||
        short_base[1] || short_base[2] != 0x5a5a) {
        out("psapi wide truncated name failed\n"); ExitProcess(11);
    }

    PROCESS_MEMORY_COUNTERS pmc;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)) ||
        pmc.WorkingSetSize == 0) {
        out("psapi memory failed\n");
        ExitProcess(6);
    }
    DWORD pids[4], pid_needed = 0;
    if (!EnumProcesses(pids, sizeof(pids), &pid_needed) || pid_needed < 4 || pids[0] != 1) {
        out("psapi processes failed\n");
        ExitProcess(7);
    }
    if (!EmptyWorkingSet(GetCurrentProcess())) {
        out("psapi empty working set failed\n");
        ExitProcess(8);
    }
    struct { PERFORMANCE_INFORMATION info; DWORD guard; } perf;
    memset(&perf, 0xa5, sizeof(perf));
    if (GetPerformanceInfo(&perf.info, sizeof(perf.info) - 1) ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER || perf.guard != 0xa5a5a5a5 ||
        !GetPerformanceInfo(&perf.info, sizeof(perf.info)) ||
        perf.info.cb != sizeof(perf.info) || perf.info.PageSize != 4096 ||
        !perf.info.PhysicalTotal || perf.info.PhysicalAvailable > perf.info.PhysicalTotal ||
        !perf.info.ProcessCount || !perf.info.ThreadCount || perf.guard != 0xa5a5a5a5) {
        out("psapi performance failed\n");
        ExitProcess(9);
    }
    out("psapi ok\n");
    ExitProcess(0);
}
