#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    // dep.dll stays loaded, so ExitProcess has to deliver DLL_PROCESS_DETACH
    // before the process goes away.
    if (!LoadLibraryA("dep.dll")) {
        out("dllexit load failed\n");
        ExitProcess(1);
    }
    out("dllexit running\n");
    ExitProcess(0);
}
