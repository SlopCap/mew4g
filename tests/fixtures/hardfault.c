#include <windows.h>

struct Reg {
    struct Reg* next;
    void* handler;
};

static struct Reg g_reg;
static volatile int g_handler_called = 0;

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static int __cdecl seh_handler(EXCEPTION_RECORD* rec, void* frame, CONTEXT* ctx, void* disp) {
    (void)frame;
    (void)ctx;
    (void)disp;
    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        g_handler_called = 1;
    }
    return 1; // ExceptionContinueSearch
}

static LONG WINAPI filter(EXCEPTION_POINTERS* ep) {
    if (ep && ep->ExceptionRecord &&
        ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        g_handler_called) {
        out("hardfault filter ok\n");
    } else {
        out("hardfault filter bad\n");
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

void entry(void) {
    unsigned old;
    __asm__ __volatile__("movl %%fs:0, %0" : "=r"(old));
    g_reg.next = (struct Reg*)old;
    g_reg.handler = (void*)seh_handler;
    __asm__ __volatile__("movl %0, %%fs:0" :: "r"(&g_reg));

    SetUnhandledExceptionFilter(filter);
    __asm__ __volatile__("movl $1, 0");
    out("hardfault survived\n");
    ExitProcess(2);
}
