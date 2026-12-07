#include <windows.h>

void entry(void) {
    const char msg[] = "hello from PE\n";
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), msg, sizeof(msg) - 1, &written, 0);
    ExitProcess(0);
}
