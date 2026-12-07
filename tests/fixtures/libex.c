#include <windows.h>

typedef int(__cdecl* AddFn)(int, int);

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    HMODULE h = LoadLibraryExA("C:\\plugin.dll", 0, LOAD_LIBRARY_AS_DATAFILE);
    if (!h) { out("libex load failed\n"); ExitProcess(1); }
    AddFn add = (AddFn)GetProcAddress(h, "add");
    if (!add || add(1, 2) != 3) { out("libex proc failed\n"); ExitProcess(2); }
    HMODULE h2 = 0;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCSTR)add, &h2) ||
        h2 != h) {
        out("libex handle failed\n"); ExitProcess(3);
    }
    FreeLibrary(h);
    out("libex ok\n");
    ExitProcess(0);
}
