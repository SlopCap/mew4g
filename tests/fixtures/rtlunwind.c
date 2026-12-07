#include <windows.h>

struct Reg {
    struct Reg* next;
    void* handler;
};

static struct Reg g_outer;
static struct Reg g_inner;
static int g_outer_unwound = 0;
static int g_inner_unwound = 0;

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static int __cdecl seh_handler(EXCEPTION_RECORD* rec, void* frame, CONTEXT* ctx, void* disp) {
    (void)ctx;
    (void)disp;
    if ((rec->ExceptionFlags & 2) != 0) {
        if (frame == (void*)&g_outer)
            g_outer_unwound = 1;
        if (frame == (void*)&g_inner)
            g_inner_unwound = 1;
    }
    return 1;
}

void entry(void) {
    unsigned old;
    __asm__ __volatile__("movl %%fs:0, %0" : "=r"(old));
    g_outer.next = (struct Reg*)old;
    g_outer.handler = (void*)seh_handler;
    g_inner.next = &g_outer;
    g_inner.handler = (void*)seh_handler;
    __asm__ __volatile__("movl %0, %%fs:0" :: "r"(&g_inner));

    EXCEPTION_RECORD rec;
    memset(&rec, 0, sizeof(rec));
    rec.ExceptionCode = 0xE0005678;
    RtlUnwind((void*)old, 0, &rec, 0);
    __asm__ __volatile__("movl %0, %%fs:0" :: "r"(old));

    if (!g_inner_unwound || !g_outer_unwound) {
        out("rtlunwind handlers failed\n");
        ExitProcess(1);
    }
    out("rtlunwind ok\n");
    ExitProcess(0);
}
