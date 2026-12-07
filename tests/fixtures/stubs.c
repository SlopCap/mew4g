#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    HMODULE kernel = GetModuleHandleA("kernel32.dll");
    FARPROC placeholder = kernel ? GetProcAddress(kernel, "SetDefaultDllDirectories") : 0;
    if (!placeholder) {
        out("stub lookup failed\n");
        ExitProcess(3);
    }
    if (GetProcAddress(kernel, "AddDllDirectory") ||
        GetLastError() != ERROR_PROC_NOT_FOUND ||
        GetProcAddress(kernel, "getcurrentprocess") ||
        GetLastError() != ERROR_PROC_NOT_FOUND ||
        GetProcAddress(kernel, "mew4g_missing_test_export") ||
        GetLastError() != ERROR_PROC_NOT_FOUND ||
        GetProcAddress(kernel, (const char*)65535) ||
        GetLastError() != ERROR_PROC_NOT_FOUND) {
        out("missing lookup failed\n");
        ExitProcess(4);
    }
    out("stub lookup complete\n");
    if (SetDefaultDllDirectories(0) || GetLastError() != ERROR_CALL_NOT_IMPLEMENTED) {
        out("stub import failed\n");
        ExitProcess(1);
    }
    if (((BOOL (WINAPI*)(DWORD))placeholder)(0) || GetLastError() != ERROR_CALL_NOT_IMPLEMENTED) {
        out("stub function pointer failed\n");
        ExitProcess(2);
    }
    out("stub ok\n");
    ExitProcess(0);
}
