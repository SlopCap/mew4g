#include <windows.h>

typedef int(__cdecl* AddFn)(int, int);

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    HMODULE h = LoadLibraryA("C:\\plugin.dll");
    if (!h) { out("absload load failed\n"); ExitProcess(1); }
    AddFn add = (AddFn)GetProcAddress(h, "add");
    if (!add || add(20, 22) != 42) { out("absload symbol failed\n"); ExitProcess(2); }
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(h, path, sizeof(path));
    if (n < 3 || path[0] != 'C' || path[1] != ':') {
        out("absload path failed\n"); ExitProcess(3);
    }
    FreeLibrary(h);
    out("absload ok\n");
    ExitProcess(0);
}
