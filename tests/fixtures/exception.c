#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static LONG WINAPI filter(EXCEPTION_POINTERS* ep) {
    if (ep && ep->ExceptionRecord && ep->ExceptionRecord->ExceptionCode == 0xE0001234 &&
        ep->ExceptionRecord->NumberParameters == 2 &&
        ep->ExceptionRecord->ExceptionInformation[0] == 0x1234 &&
        ep->ExceptionRecord->ExceptionInformation[1] == 0x5678) {
        out("exception filter ok\n");
        ExitProcess(0);
    }
    out("exception filter wrong code\n");
    ExitProcess(1);
}

void entry(void) {
    typedef void (WINAPI *RaiseFn)(EXCEPTION_RECORD*);
    RaiseFn raise = (RaiseFn)GetProcAddress(GetModuleHandleA("kernel32.dll"), "RtlRaiseException");
    EXCEPTION_RECORD record = {0};
    record.ExceptionCode = 0xE0001234;
    record.NumberParameters = 2;
    record.ExceptionInformation[0] = 0x1234;
    record.ExceptionInformation[1] = 0x5678;
    if (!raise) { out("exception raise export missing\n"); ExitProcess(3); }
    SetUnhandledExceptionFilter(filter);
    raise(&record);
    out("exception survived\n");
    ExitProcess(2);
}
