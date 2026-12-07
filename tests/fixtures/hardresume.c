#include <windows.h>

struct Reg {
    struct Reg* next;
    void* handler;
};

static struct Reg g_reg;
static char g_recover_stack[4096];
static const DWORD g_expected[4] __attribute__((aligned(16))) = {
    0x12345678, 0xabcdef01, 0x87654321, 0xfedcba98
};
static DWORD g_restored[4] __attribute__((aligned(16), used));
static volatile int g_context_ok;

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

__attribute__((used)) static void check_recovery(void) {
    for (int i = 0; i < 4; ++i)
        if (!g_context_ok || g_restored[i] != g_expected[i]) {
            out("hardresume FP state failed\n");
            ExitProcess(1);
        }
    out("hardresume handler ok\n");
    ExitProcess(0);
}

__attribute__((naked)) static void recover_entry(void) {
    __asm__ __volatile__(
        "movdqu %xmm0, _g_restored\n"
        "call _check_recovery\n");
}

static int __cdecl seh_handler(EXCEPTION_RECORD* rec, void* frame, CONTEXT* ctx, void* disp) {
    (void)frame;
    (void)disp;
    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        ctx->Eip = (DWORD)(ULONG_PTR)recover_entry;
        ctx->Esp = (DWORD)(ULONG_PTR)(g_recover_stack + sizeof(g_recover_stack) - 16);
        ctx->EFlags = 0x202;
        const DWORD* xmm0 = (const DWORD*)(ctx->ExtendedRegisters + 160);
        g_context_ok = xmm0[0] == g_expected[0] && xmm0[1] == g_expected[1] &&
                       xmm0[2] == g_expected[2] && xmm0[3] == g_expected[3];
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
    __asm__ __volatile__("movdqu %0, %%xmm0\n\tmovl $1, 0" : : "m"(g_expected) : "xmm0", "memory");
    out("hardresume failed\n");
    ExitProcess(1);
}
