#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static int same(const char* a, const char* b, int n) {
    for (int i = 0; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

static HANDLE race_start, race_done;
static volatile HANDLE race_mapping;
static volatile LONG race_error;
static DWORD WINAPI mapping_worker(void* unused) {
    (void)unused;
    for (int i = 0; i < 300; ++i) {
        WaitForSingleObject(race_start, INFINITE);
        HANDLE handle = race_mapping;
        char* view = (char*)MapViewOfFile(handle, FILE_MAP_ALL_ACCESS, 0, 0, 4096);
        if (view) {
            view[0] = 'R';
            if (!UnmapViewOfFile(view)) InterlockedIncrement(&race_error);
        } else if (GetLastError() != ERROR_INVALID_HANDLE) {
            InterlockedIncrement(&race_error);
        }
        HANDLE duplicate = 0;
        if (DuplicateHandle(GetCurrentProcess(), handle, GetCurrentProcess(), &duplicate,
                            0, FALSE, DUPLICATE_SAME_ACCESS)) {
            if (!CloseHandle(duplicate)) InterlockedIncrement(&race_error);
        }
        SetEvent(race_done);
    }
    return 0;
}

void entry(void) {
    const char* path = "C:\\mapping.bin";
    DeleteFileA(path);
    HANDLE f = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    if (f == INVALID_HANDLE_VALUE) { out("mapping create failed\n"); ExitProcess(1); }
    DWORD w = 0;
    if (!WriteFile(f, "mapping!", 8, &w, 0) || w != 8) { out("mapping write failed\n"); ExitProcess(2); }
    CloseHandle(f);

    f = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    if (f == INVALID_HANDLE_VALUE) { out("mapping reopen failed\n"); ExitProcess(3); }
    HANDLE map = CreateFileMappingA(f, 0, PAGE_READWRITE, 0, 4096, 0);
    if (!map) { out("mapping create object failed\n"); ExitProcess(4); }
    char* p = (char*)MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, 4096);
    if (!p || !same(p, "mapping!", 8)) { out("mapping view failed\n"); ExitProcess(5); }
    char* shared = (char*)MapViewOfFile(map, FILE_MAP_READ, 0, 0, 4096);
    char* copy = (char*)MapViewOfFile(map, FILE_MAP_COPY, 0, 0, 4096);
    if (!shared || !copy) { out("mapping views failed\n"); ExitProcess(12); }
    {
        MEMORY_BASIC_INFORMATION mview;
        if (!VirtualQuery(p, &mview, sizeof(mview)) || mview.Type != MEM_MAPPED ||
            mview.State != MEM_COMMIT) {
            out("mapping view query failed\n"); ExitProcess(33);
        }
    }
    DWORD view_protect = 0;
    if (!VirtualProtect(p, 4096, PAGE_READONLY, &view_protect) || view_protect != PAGE_READWRITE ||
        !VirtualProtect(p, 4096, PAGE_READWRITE, &view_protect)) {
        out("mapping view protection failed\n"); ExitProcess(32);
    }
    p[0] = 'M';
    if (shared[0] != 'M') { out("mapping coherence failed\n"); ExitProcess(13); }
    copy[1] = 'Z';
    if (!UnmapViewOfFile(copy) || !UnmapViewOfFile(shared)) {
        out("mapping private unmap failed\n"); ExitProcess(14);
    }
    if (!FlushViewOfFile(p + 1, 1) || !FlushViewOfFile(p + 2, 0) ||
        FlushViewOfFile(p + 4095, 2) ||
        !FlushViewOfFile(p, 4096) || !UnmapViewOfFile(p)) {
        out("mapping flush failed\n"); ExitProcess(6);
    }
    CloseHandle(map);
    CloseHandle(f);

    f = CreateFileA(path, GENERIC_READ, 0, 0, OPEN_EXISTING, 0, 0);
    if (f == INVALID_HANDLE_VALUE) { out("mapping verify open failed\n"); ExitProcess(7); }
    char buf[8];
    DWORD r = 0;
    if (!ReadFile(f, buf, 8, &r, 0) || r != 8 || buf[0] != 'M' || buf[1] != 'a') {
        out("mapping verify failed\n"); ExitProcess(8);
    }
    map = CreateFileMappingA(f, 0, PAGE_READONLY, 0, 0, 0);
    char* readonly = map ? (char*)MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0) : 0;
    if (!readonly || !UnmapViewOfFile(readonly)) {
        out("mapping readonly unmap failed\n"); ExitProcess(15);
    }
    CloseHandle(map);
    CloseHandle(f);
    DeleteFileA(path);

    HANDLE named = CreateFileMappingA(INVALID_HANDLE_VALUE, 0, PAGE_READWRITE, 0, 4096,
                                      "mew4g-mapping-access");
    if (!named) { out("mapping named failed\n"); ExitProcess(34); }
    SetLastError(0);
    if (OpenFileMappingA(FILE_MAP_EXECUTE, FALSE, "mew4g-mapping-access") ||
        GetLastError() != ERROR_ACCESS_DENIED) {
        out("mapping named access failed\n"); ExitProcess(35);
    }
    SetLastError(0);
    if (OpenFileMappingA(0x4000, FALSE, "mew4g-mapping-access") ||
        GetLastError() != ERROR_INVALID_PARAMETER) {
        out("mapping named flags failed\n"); ExitProcess(36);
    }
    {
        HANDLE reopen = OpenFileMappingA(FILE_MAP_READ, FALSE, "mew4g-mapping-access");
        if (!reopen || !CloseHandle(reopen)) {
            out("mapping named reopen failed\n"); ExitProcess(37);
        }
    }
    CloseHandle(named);

    HANDLE anon = CreateFileMappingA(INVALID_HANDLE_VALUE, 0, PAGE_READWRITE, 0, 4096, 0);
    if (!anon) { out("mapping anon failed\n"); ExitProcess(9); }
    HANDLE dup = 0;
    if (!DuplicateHandle(GetCurrentProcess(), anon, GetCurrentProcess(), &dup, 0, FALSE,
                         DUPLICATE_SAME_ACCESS) || !CloseHandle(anon)) {
        out("mapping duplicate failed\n"); ExitProcess(23);
    }
    anon = dup;
    char* a = (char*)MapViewOfFile(anon, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    if (!a || a[0] != 0 || a[4095] != 0) { out("mapping anon view failed\n"); ExitProcess(10); }
    a[0] = 'X';
    if (!UnmapViewOfFile(a)) { out("mapping anon unmap failed\n"); ExitProcess(11); }
    void* address = VirtualAlloc(0, 65536, MEM_RESERVE, PAGE_READWRITE);
    if (!address || MapViewOfFileEx(anon, FILE_MAP_READ, 0, 0, 4096, address)) {
        out("mapping fixed overlap failed\n"); ExitProcess(24);
    }
    if (!VirtualFree(address, 0, MEM_RELEASE)) ExitProcess(25);
    char* fixed = (char*)MapViewOfFileEx(anon, FILE_MAP_READ, 0, 0, 4096, address);
    if (fixed != address || !UnmapViewOfFile(fixed)) {
        out("mapping fixed address failed\n"); ExitProcess(26);
    }
    CloseHandle(anon);
    race_start = CreateEventA(0, FALSE, FALSE, 0);
    race_done = CreateEventA(0, FALSE, FALSE, 0);
    HANDLE worker = CreateThread(0, 0, mapping_worker, 0, 0, 0);
    if (!race_start || !race_done || !worker) {
        out("mapping race setup failed\n"); ExitProcess(29);
    }
    for (int i = 0; i < 300; ++i) {
        race_mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, 0, PAGE_READWRITE, 0, 4096, 0);
        if (!race_mapping || !SetEvent(race_start) || !CloseHandle(race_mapping) ||
            WaitForSingleObject(race_done, 5000) != WAIT_OBJECT_0 || race_error) {
            out("mapping close race failed\n"); ExitProcess(30);
        }
    }
    if (WaitForSingleObject(worker, 5000) != WAIT_OBJECT_0) {
        out("mapping race worker failed\n"); ExitProcess(31);
    }
    CloseHandle(worker); CloseHandle(race_done); CloseHandle(race_start);
    char* vm = (char*)VirtualAlloc(0, 8192, MEM_RESERVE, PAGE_READWRITE);
    MEMORY_BASIC_INFORMATION mbi;
    DWORD old_protect = 0xdeadbeef;
    if (!vm || VirtualProtect(vm, 4096, PAGE_READWRITE, &old_protect) ||
        GetLastError() != ERROR_INVALID_ADDRESS || old_protect != 0xdeadbeef ||
        VirtualProtect(vm, 4096, 0, &old_protect) || GetLastError() != ERROR_INVALID_PARAMETER ||
        VirtualProtect((void*)0xfffff000u, 0x2000, PAGE_READWRITE, &old_protect)) {
        out("virtual protect validation failed\n"); ExitProcess(27);
    }
    if (!VirtualQuery(vm, &mbi, sizeof(mbi)) || mbi.State != MEM_RESERVE ||
        mbi.AllocationBase != vm || mbi.AllocationProtect != PAGE_READWRITE || mbi.RegionSize < 8192 ||
        VirtualAlloc(vm, 4096, MEM_COMMIT, PAGE_READWRITE) != vm ||
        !VirtualQuery(vm, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
        mbi.Protect != PAGE_READWRITE || mbi.AllocationProtect != PAGE_READWRITE || mbi.RegionSize != 4096 ||
        !VirtualQuery(vm + 4096, &mbi, sizeof(mbi)) || mbi.State != MEM_RESERVE) {
        out("virtual query failed\n"); ExitProcess(16);
    }
    vm[0] = 'Q';
    if (VirtualProtect(vm, 8192, PAGE_READONLY, &old_protect) ||
        GetLastError() != ERROR_INVALID_ADDRESS || vm[0] != 'Q' ||
        VirtualAlloc(vm + 4096, 4096, MEM_COMMIT, PAGE_READWRITE) != vm + 4096 ||
        !VirtualQuery(vm + 4097, &mbi, sizeof(mbi)) || mbi.BaseAddress != vm + 4096 ||
        mbi.AllocationBase != vm || mbi.RegionSize != 4096 ||
        !VirtualProtect(vm, 8192, PAGE_READONLY, &old_protect) || old_protect != PAGE_READWRITE ||
        !VirtualProtect(vm, 8192, PAGE_READWRITE, &old_protect)) {
        out("virtual protect or interior query failed\n"); ExitProcess(28);
    }
    if (VirtualAlloc(vm, 4096, MEM_COMMIT, PAGE_READWRITE) != vm || vm[0] != 'Q') {
        out("virtual recommit failed\n"); ExitProcess(17);
    }
    if (VirtualAlloc(vm, 4096, MEM_RESERVE, PAGE_READWRITE)) {
        out("virtual fixed overlap failed\n"); ExitProcess(18);
    }
    if (!VirtualFree(vm, 0, MEM_RELEASE)) { out("virtual free failed\n"); ExitProcess(19); }
    vm = (char*)VirtualAlloc(0, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READONLY);
    if (!vm || vm[0] != 0) { out("virtual readonly failed\n"); ExitProcess(20); }
    if (!VirtualQuery(vm, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
        mbi.Protect != PAGE_READONLY) {
        out("virtual readonly query failed\n"); ExitProcess(21);
    }
    VirtualFree(vm, 0, MEM_RELEASE);
    if (!VirtualQuery(vm, &mbi, sizeof(mbi)) || mbi.State != MEM_FREE) {
        out("virtual free query failed\n"); ExitProcess(22);
    }
    out("mapping ok\n");
    ExitProcess(0);
}
