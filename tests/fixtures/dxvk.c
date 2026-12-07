#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    HMODULE dxgi = LoadLibraryA("dxgi.dll");
    HMODULE d3d11 = LoadLibraryA("d3d11.dll");
    HMODULE d3d9 = LoadLibraryA("d3d9.dll");
    HMODULE d3d8 = LoadLibraryA("d3d8.dll");
    HMODULE ddraw = LoadLibraryA("ddraw.dll");
    if (!dxgi || !d3d11 || !d3d9 || !d3d8 || !ddraw) {
        out("dxvk load failed\n"); ExitProcess(1);
    }
    if (!GetProcAddress(dxgi, "CreateDXGIFactory") ||
        !GetProcAddress(dxgi, "CreateDXGIFactory1") ||
        !GetProcAddress(d3d11, "D3D11CreateDevice") ||
        !GetProcAddress(d3d11, "D3D11CreateDeviceAndSwapChain") ||
        !GetProcAddress(d3d9, "Direct3DCreate9") ||
        !GetProcAddress(d3d9, "Direct3DCreate9Ex") ||
        !GetProcAddress(d3d8, "Direct3DCreate8") ||
        !GetProcAddress(ddraw, "DirectDrawCreate") ||
        !GetProcAddress(ddraw, "DirectDrawCreateEx")) {
        out("dxvk exports failed\n"); ExitProcess(2);
    }
    out("dxvk ok\n");
    ExitProcess(0);
}
