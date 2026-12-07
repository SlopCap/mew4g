#include <windows.h>

__declspec(dllimport) int __cdecl dep_value(void);

__declspec(dllexport) int __cdecl user_value(void) {
    return dep_value() + 1;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst;
    (void)reason;
    (void)reserved;
    return TRUE;
}
