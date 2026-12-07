#include <windows.h>

struct Reg {
    struct Reg* next;
    void* handler;
};

static struct Reg g_reg;
static int g_called = 0;
static DWORD g_esp_before, g_esp_after;
static char g_filter_stack[4096];

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static int __cdecl seh_handler(EXCEPTION_RECORD* rec, void* frame, CONTEXT* ctx, void* disp) {
    (void)frame;
    (void)ctx;
    (void)disp;
    if (rec->ExceptionCode == 0xE0001234) {
        g_called = 1;
        return 0; // ExceptionContinueExecution
    }
    return 1; // ExceptionContinueSearch
}

__attribute__((used)) static void filter_recovered(void) {
    out("seh ok\n");
    ExitProcess(0);
}

__attribute__((naked)) static void filter_target(void) {
    __asm__ __volatile__("call _filter_recovered\n");
}

static LONG WINAPI exception_filter(EXCEPTION_POINTERS* ep) {
    if (ep->ExceptionRecord->ExceptionCode != 0xE0004321)
        return EXCEPTION_CONTINUE_SEARCH;
    ep->ContextRecord->Eip = (DWORD)(ULONG_PTR)filter_target;
    ep->ContextRecord->Esp = (DWORD)(ULONG_PTR)(g_filter_stack + sizeof(g_filter_stack) - 16);
    ep->ContextRecord->EFlags = 0x202;
    return EXCEPTION_CONTINUE_EXECUTION;
}

void entry(void) {
    unsigned old;
    __asm__ __volatile__("movl %%fs:0, %0" : "=r"(old));
    g_reg.next = (struct Reg*)old;
    g_reg.handler = (void*)seh_handler;
    __asm__ __volatile__("movl %0, %%fs:0" :: "r"(&g_reg));

    __asm__ __volatile__("movl %%esp, %0" : "=m"(g_esp_before));
    RaiseException(0xE0001234, 0, 0, 0);
    __asm__ __volatile__("movl %%esp, %0" : "=m"(g_esp_after));

    __asm__ __volatile__("movl %0, %%fs:0" :: "r"(old));
    if (!g_called || g_esp_before != g_esp_after) {
        out("seh handler or stack restoration failed\n");
        ExitProcess(1);
    }
    SetUnhandledExceptionFilter(exception_filter);
    RaiseException(0xE0004321, 0, 0, 0);
    out("seh filter resume failed\n");
    ExitProcess(2);
}
