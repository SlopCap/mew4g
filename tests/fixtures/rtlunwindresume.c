#include <windows.h>

struct Reg {
    struct Reg* next;
    void* handler;
};

static struct Reg g_reg;
static char g_stack[4096];
static int g_unwound = 0;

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
    (void)ctx;
    (void)disp;
    if ((rec->ExceptionFlags & 2) != 0)
        g_unwound = 1;
    return 1;
}

void entry(void) {
    unsigned old;
    __asm__ __volatile__("movl %%fs:0, %0" : "=r"(old));
    g_reg.next = (struct Reg*)old;
    g_reg.handler = (void*)seh_handler;
    __asm__ __volatile__("movl %0, %%fs:0" :: "r"(&g_reg));

    EXCEPTION_RECORD rec;
    memset(&rec, 0, sizeof(rec));
    rec.ExceptionCode = 0xE0005678;
    RtlUnwind((void*)(g_stack + sizeof(g_stack) - 16), (void*)recover_entry, &rec, 0);
    out("rtlunwindresume failed\n");
    ExitProcess(1);
}
