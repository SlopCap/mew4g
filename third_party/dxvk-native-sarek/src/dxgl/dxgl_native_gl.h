#pragma once

// Native (mew4g) compatibility layer for the OpenGL backend.
//
// Upstream DXVK-Sarek builds the GL backend as a Windows DLL and links it
// against opengl32/gdi32. In mew4g the same entry points come from the
// runtime's built-in user32/gdi32/opengl32 implementations, and the system GL
// headers on Linux describe the cdecl ABI. The wrappers in mew4g's opengl32
// module use the Windows stdcall ABI, so include the GL headers as if this
// were a Win32 build and provide the Win32 declarations the backend uses.

#ifdef DXVK_NATIVE

#include <windows.h>
#include <stdlib.h>

static inline void* _aligned_malloc(size_t size, size_t alignment) {
    if (alignment < sizeof(void*))
        alignment = sizeof(void*);
    void* ptr = nullptr;
    if (posix_memalign(&ptr, alignment, size ? size : 1) != 0)
        return nullptr;
    return ptr;
}

static inline void _aligned_free(void* ptr) {
    free(ptr);
}


#ifndef HDC
typedef HANDLE HDC;
#endif
#ifndef HGLRC
typedef HANDLE HGLRC;
#endif
#ifndef HICON
typedef HANDLE HICON;
#endif
#ifndef HBRUSH
typedef HANDLE HBRUSH;
#endif
#ifndef HGLRC_DECLARED
#define HGLRC_DECLARED
#endif

#ifndef APIENTRY
#define APIENTRY __attribute__((stdcall, force_align_arg_pointer))
#endif

#ifndef CHAR
typedef char CHAR;
#endif
#ifndef INT32
typedef int32_t INT32;
#endif
#ifndef INT64
typedef int64_t INT64;
#endif
#ifndef UINT32
typedef uint32_t UINT32;
#endif
#ifndef UINT64
typedef uint64_t UINT64;
#endif

#ifndef DECLARE_HANDLE
#define DECLARE_HANDLE(name) typedef HANDLE name
#endif

typedef uintptr_t WPARAM;
typedef intptr_t LPARAM;
typedef intptr_t LRESULT;

#define WS_POPUP 0x80000000u
#define CS_OWNDC 0x00000020u

#define PFD_DOUBLEBUFFER 0x00000001u
#define PFD_DRAW_TO_WINDOW 0x00000004u
#define PFD_SUPPORT_OPENGL 0x00000020u
#define PFD_TYPE_RGBA 0
#define PFD_MAIN_PLANE 0

#define PM_REMOVE 0x0001u
#define QS_ALLINPUT 0x04FFu
#define MWMO_INPUTAVAILABLE 0x0004u

#ifndef INFINITE
#define INFINITE 0xFFFFFFFFu
#endif
#ifndef WAIT_OBJECT_0
#define WAIT_OBJECT_0 0u
#endif
#ifndef WAIT_TIMEOUT
#define WAIT_TIMEOUT 258u
#endif

typedef int32_t (APIENTRY *WNDPROC)(void*, UINT, WPARAM, LPARAM);

struct PIXELFORMATDESCRIPTOR {
    uint16_t nSize;
    uint16_t nVersion;
    uint32_t dwFlags;
    uint8_t  iPixelType;
    uint8_t  cColorBits;
    uint8_t  cRedBits;
    uint8_t  cRedShift;
    uint8_t  cGreenBits;
    uint8_t  cGreenShift;
    uint8_t  cBlueBits;
    uint8_t  cBlueShift;
    uint8_t  cAlphaBits;
    uint8_t  cAlphaShift;
    uint8_t  cAccumBits;
    uint8_t  cAccumRedBits;
    uint8_t  cAccumGreenBits;
    uint8_t  cAccumBlueBits;
    uint8_t  cAccumAlphaBits;
    uint8_t  cDepthBits;
    uint8_t  cStencilBits;
    uint8_t  cAuxBuffers;
    uint8_t  iLayerType;
    uint8_t  bReserved;
    uint32_t dwLayerMask;
    uint32_t dwVisibleMask;
    uint32_t dwDamageMask;
};

struct WNDCLASSEXA {
    UINT   cbSize;
    UINT   style;
    WNDPROC lpfnWndProc;
    int    cbClsExtra;
    int    cbWndExtra;
    HINSTANCE hInstance;
    HICON  hIcon;
    HCURSOR hCursor;
    HBRUSH hbrBackground;
    LPCSTR lpszMenuName;
    LPCSTR lpszClassName;
    HICON  hIconSm;
};

struct MSG {
    void*  hwnd;
    UINT   message;
    WPARAM wParam;
    LPARAM lParam;
    DWORD  time;
    POINT  pt;
};

extern "C" {


UINT    __attribute__((stdcall, force_align_arg_pointer)) RegisterClassExA(const WNDCLASSEXA* wc);
void*   __attribute__((stdcall, force_align_arg_pointer)) CreateWindowExA(DWORD exstyle, LPCSTR cls, LPCSTR title, DWORD style, int x, int y, int w, int h, void* parent, void* menu, HINSTANCE inst, void* param);
BOOL    __attribute__((stdcall, force_align_arg_pointer)) DestroyWindow(void* hwnd);
int32_t __attribute__((stdcall, force_align_arg_pointer)) DefWindowProcA(void* hwnd, UINT msg, WPARAM wp, LPARAM lp);
BOOL    __attribute__((stdcall, force_align_arg_pointer)) IsWindow(void* hwnd);
BOOL    __attribute__((stdcall, force_align_arg_pointer)) GetClientRect(void* hwnd, RECT* rect);

HDC     __attribute__((stdcall, force_align_arg_pointer)) GetDC(void* hwnd);
int     __attribute__((stdcall, force_align_arg_pointer)) ReleaseDC(void* hwnd, HDC dc);
BOOL    __attribute__((stdcall, force_align_arg_pointer)) SwapBuffers(HDC dc);

int     __attribute__((stdcall, force_align_arg_pointer)) ChoosePixelFormat(HDC dc, const PIXELFORMATDESCRIPTOR* pfd);
int     __attribute__((stdcall, force_align_arg_pointer)) DescribePixelFormat(HDC dc, int format, UINT size, PIXELFORMATDESCRIPTOR* pfd);
int     __attribute__((stdcall, force_align_arg_pointer)) GetPixelFormat(HDC dc);
BOOL    __attribute__((stdcall, force_align_arg_pointer)) SetPixelFormat(HDC dc, int format, const PIXELFORMATDESCRIPTOR* pfd);

HGLRC   __attribute__((stdcall, force_align_arg_pointer)) wglCreateContext(HDC dc);
BOOL    __attribute__((stdcall, force_align_arg_pointer)) wglDeleteContext(HGLRC ctx);
HGLRC   __attribute__((stdcall, force_align_arg_pointer)) wglGetCurrentContext(void);
HDC     __attribute__((stdcall, force_align_arg_pointer)) wglGetCurrentDC(void);
void*   __attribute__((stdcall, force_align_arg_pointer)) wglGetProcAddress(LPCSTR name);
BOOL    __attribute__((stdcall, force_align_arg_pointer)) wglMakeCurrent(HDC dc, HGLRC ctx);
BOOL    __attribute__((stdcall, force_align_arg_pointer)) wglShareLists(HGLRC a, HGLRC b);
BOOL    __attribute__((stdcall, force_align_arg_pointer)) wglSwapBuffers(HDC dc);

HANDLE  __attribute__((stdcall, force_align_arg_pointer)) CreateEventW(void* sa, BOOL manual, BOOL initial, const wchar_t* name);
BOOL    __attribute__((stdcall, force_align_arg_pointer)) CloseHandle(HANDLE handle);
BOOL    __attribute__((stdcall, force_align_arg_pointer)) SetEvent(HANDLE handle);
BOOL    __attribute__((stdcall, force_align_arg_pointer)) ResetEvent(HANDLE handle);
DWORD   __attribute__((stdcall, force_align_arg_pointer)) GetCurrentThreadId(void);

BOOL    __attribute__((stdcall, force_align_arg_pointer)) PeekMessageW(MSG* msg, void* hwnd, UINT min, UINT max, UINT remove);
BOOL    __attribute__((stdcall, force_align_arg_pointer)) TranslateMessage(const MSG* msg);
LRESULT __attribute__((stdcall, force_align_arg_pointer)) DispatchMessageW(const MSG* msg);
DWORD   __attribute__((stdcall, force_align_arg_pointer)) MsgWaitForMultipleObjectsEx(DWORD count, const HANDLE* handles, DWORD ms, DWORD wake_mask, DWORD flags);

}

#endif // DXVK_NATIVE
