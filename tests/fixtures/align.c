#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

// Deliberately enter the host function with ESP % 16 == 4.
__attribute__((naked)) static DWORD call_with_misaligned_stack(void) {
    __asm__ __volatile__(
        "pushl %ebp\n"
        "movl %esp, %ebp\n"
        "andl $-16, %esp\n"
        "subl $4, %esp\n"
        "pushl $0xfffffff5\n"
        "call _GetStdHandle@4\n"
        "leave\n"
        "ret\n");
}

void entry(void) {
    DWORD h = call_with_misaligned_stack();
    if (h != STD_OUTPUT_HANDLE) {
        out("align test failed\n");
        ExitProcess(1);
    }
    out("align ok\n");
    ExitProcess(0);
}
