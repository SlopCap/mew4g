#include <windows.h>

typedef void* (__stdcall* WglGetProcAddressFn)(const char*);
typedef const char* (__stdcall* WglExtensionsFn)(HDC);
typedef const char* (__stdcall* WglExtensionsExtFn)(void);
typedef int (__stdcall* WglChoosePixelFormatFn)(HDC, const PIXELFORMATDESCRIPTOR*);
typedef void* (__stdcall* WglCreateContextFn)(HDC);
typedef BOOL (__stdcall* WglSwapIntervalFn)(int);

static int has(const char* hay, const char* needle) {
    int n = lstrlenA(needle);
    for (const char* p = hay; *p; p++) {
        int k = 0;
        while (k < n && p[k] && p[k] == needle[k])
            k++;
        if (k == n)
            return 1;
    }
    return 0;
}

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    HMODULE gl = LoadLibraryA("opengl32.dll");
    if (!gl) { out("wgl load failed\n"); ExitProcess(1); }
    if (!GetProcAddress(gl, "glClear") || !GetProcAddress(gl, "wglGetProcAddress")) {
        out("wgl exports failed\n"); ExitProcess(2);
    }
    WglGetProcAddressFn getproc =
        (WglGetProcAddressFn)GetProcAddress(gl, "wglGetProcAddress");
    if (!getproc || !getproc("glClear") || !getproc("glViewport") ||
        !getproc("wglCreateContextAttribsARB") || !getproc("wglSwapIntervalEXT")) {
        out("wgl proc lookup failed\n"); ExitProcess(3);
    }
    WglSwapIntervalFn swap_interval = (WglSwapIntervalFn)getproc("wglSwapIntervalEXT");
    if (!swap_interval || swap_interval(0)) {
        out("wgl swap interval without context accepted\n"); ExitProcess(7);
    }
    WglExtensionsFn ext =
        (WglExtensionsFn)GetProcAddress(gl, "wglGetExtensionsStringARB");
    if (!ext || !has(ext(0), "WGL_ARB_create_context") ||
        has(ext(0), "WGL_ARB_make_current_read")) {
        out("wgl extensions failed\n"); ExitProcess(4);
    }
    WglExtensionsExtFn ext_noargs = (WglExtensionsExtFn)getproc("wglGetExtensionsStringEXT");
    if (!ext_noargs || !has(ext_noargs(), "WGL_ARB_create_context")) {
        out("wgl EXT extensions failed\n"); ExitProcess(8);
    }
    typedef BOOL (__stdcall *MakeReadFn)(HDC, HDC, void*);
    MakeReadFn make_read = (MakeReadFn)getproc("wglMakeContextCurrentARB");
    if (!make_read || make_read((HDC)1, (HDC)2, (void*)1) || GetLastError() != ERROR_NOT_SUPPORTED) {
        out("wgl distinct read drawable accepted\n"); ExitProcess(9);
    }
    WglChoosePixelFormatFn choose =
        (WglChoosePixelFormatFn)GetProcAddress(gl, "wglChoosePixelFormat");
    PIXELFORMATDESCRIPTOR pfd;
    memset(&pfd, 0, sizeof(pfd));
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    if (!choose || choose(0, &pfd) != 1) {
        out("wgl pixel format failed\n"); ExitProcess(5);
    }
    WglCreateContextFn create =
        (WglCreateContextFn)GetProcAddress(gl, "wglCreateContext");
    if (!create || create(0) != 0) {
        out("wgl no-window context failed\n"); ExitProcess(6);
    }
    out("wgl ok\n");
    ExitProcess(0);
}
