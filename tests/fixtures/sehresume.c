#include <windows.h>

struct Reg {
    struct Reg* next;
    void* handler;
};

static struct Reg g_reg;
static char g_recover_stack[4096];

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

__attribute__((naked)) static void recover_entry(void) {
    __asm__ __volatile__(
        "pushl $0\n"
        "call _ExitProcess@4\n");
}

static int __cdecl seh_handler(EXCEPTION_RECORD* rec, void* frame, CONTEXT* ctx, void* disp) {
    (void)frame;
    (void)disp;
    if (rec->ExceptionCode == 0xE0001234) {
        ctx->Eip = (DWORD)(ULONG_PTR)recover_entry;
        ctx->Esp = (DWORD)(ULONG_PTR)(g_recover_stack + sizeof(g_recover_stack) - 16);
        ctx->EFlags = 0x202;
        out("sehresume handler ok\n");
        return 0;
    }
    return 1;
}

void entry(void) {
    unsigned old;
    __asm__ __volatile__("movl %%fs:0, %0" : "=r"(old));
    g_reg.next = (struct Reg*)old;
    g_reg.handler = (void*)seh_handler;
    __asm__ __volatile__("movl %0, %%fs:0" :: "r"(&g_reg));

    RaiseException(0xE0001234, 0, 0, 0);
    out("sehresume failed\n");
    ExitProcess(1);
}
