#include <windows.h>

#ifndef ERROR_BUSY
#define ERROR_BUSY 170
#endif

typedef void* (__stdcall* WglCreateContextFn)(HDC);
typedef BOOL (__stdcall* WglMakeCurrentFn)(HDC, void*);
typedef void* (__stdcall* WglGetCurrentContextFn)(void);
typedef BOOL (__stdcall* WglShareListsFn)(void*, void*);
typedef BOOL (__stdcall* WglDeleteContextFn)(void*);
typedef void (__stdcall* GlGenTexturesFn)(int, unsigned*);
typedef void (__stdcall* GlBindTextureFn)(unsigned, unsigned);
typedef unsigned char (__stdcall* GlIsTextureFn)(unsigned);

static HDC g_dc;
static void* g_ctx2;
static int g_shared = -1;
static int g_cross_result = -1;
static DWORD g_cross_error;
static HANDLE g_ready;
static HANDLE g_release;

static DWORD __stdcall shared_worker(void* arg) {
    WglMakeCurrentFn make_current =
        (WglMakeCurrentFn)GetProcAddress(GetModuleHandleA("opengl32.dll"), "wglMakeCurrent");
    GlIsTextureFn is_texture =
        (GlIsTextureFn)GetProcAddress(GetModuleHandleA("opengl32.dll"), "glIsTexture");
    if (!make_current || !is_texture || !make_current(g_dc, g_ctx2))
        return 1;
    g_shared = is_texture(*(unsigned*)arg) ? 1 : 0;
    make_current(0, 0);
    return 0;
}

/* The main thread has ctx1 current. A second context for the same window is
 * driver dependent: GLX allows one context per thread on the same drawable,
 * EGL rejects it with EGL_BAD_ACCESS which the runtime reports as ERROR_BUSY.
 * Either way the main thread's binding must survive. */
static DWORD __stdcall busy_worker(void* arg) {
    (void)arg;
    WglMakeCurrentFn make_current =
        (WglMakeCurrentFn)GetProcAddress(GetModuleHandleA("opengl32.dll"), "wglMakeCurrent");
    if (!make_current)
        return 1;
    BOOL ok = make_current(g_dc, g_ctx2);
    g_cross_result = ok ? 1 : 0;
    g_cross_error = ok ? 0 : GetLastError();
    if (ok)
        make_current(0, 0);
    return 0;
}

/* Keep ctx2 current across a main-thread delete attempt. */
static DWORD __stdcall hold_worker(void* arg) {
    (void)arg;
    WglMakeCurrentFn make_current =
        (WglMakeCurrentFn)GetProcAddress(GetModuleHandleA("opengl32.dll"), "wglMakeCurrent");
    if (!make_current || !make_current(g_dc, g_ctx2))
        return 1;
    SetEvent(g_ready);
    if (WaitForSingleObject(g_release, 5000) != WAIT_OBJECT_0)
        return 2;
    make_current(0, 0);
    return 0;
}

/* Returning with a current context exercises the guest thread-exit release. */
static DWORD __stdcall exit_worker(void* arg) {
    (void)arg;
    WglMakeCurrentFn make_current =
        (WglMakeCurrentFn)GetProcAddress(GetModuleHandleA("opengl32.dll"), "wglMakeCurrent");
    if (!make_current || !make_current(g_dc, g_ctx2))
        return 1;
    return 0;
}

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    HMODULE gl = LoadLibraryA("opengl32.dll");
    if (!gl) { out("wglshare load failed\n"); ExitProcess(1); }
    WglCreateContextFn create = (WglCreateContextFn)GetProcAddress(gl, "wglCreateContext");
    WglMakeCurrentFn make_current = (WglMakeCurrentFn)GetProcAddress(gl, "wglMakeCurrent");
    WglGetCurrentContextFn get_current =
        (WglGetCurrentContextFn)GetProcAddress(gl, "wglGetCurrentContext");
    WglShareListsFn share = (WglShareListsFn)GetProcAddress(gl, "wglShareLists");
    WglDeleteContextFn destroy = (WglDeleteContextFn)GetProcAddress(gl, "wglDeleteContext");
    GlGenTexturesFn gen_textures = (GlGenTexturesFn)GetProcAddress(gl, "glGenTextures");
    GlBindTextureFn bind_texture = (GlBindTextureFn)GetProcAddress(gl, "glBindTexture");
    if (!create || !make_current || !get_current || !share || !destroy ||
        !gen_textures || !bind_texture) {
        out("wglshare exports failed\n"); ExitProcess(2);
    }

    HINSTANCE inst = GetModuleHandleA(0);
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = inst;
    wc.lpszClassName = "MewGlShare";
    if (!RegisterClassA(&wc)) { out("wglshare class failed\n"); ExitProcess(3); }
    HWND hwnd = CreateWindowExA(0, wc.lpszClassName, "wglshare", WS_OVERLAPPEDWINDOW,
                                0, 0, 64, 64, 0, 0, inst, 0);
    if (!hwnd) { out("wglshare window failed\n"); ExitProcess(4); }
    g_dc = GetDC(hwnd);
    if (!g_dc) { out("wglshare dc failed\n"); ExitProcess(5); }

    PIXELFORMATDESCRIPTOR pfd;
    memset(&pfd, 0, sizeof(pfd));
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    if (!SetPixelFormat(g_dc, ChoosePixelFormat(g_dc, &pfd), &pfd)) {
        out("wglshare pixel format failed\n"); ExitProcess(6);
    }

    void* ctx1 = create(g_dc);
    if (!ctx1) { out("wglshare create1 failed\n"); ExitProcess(7); }
    if (!make_current(g_dc, ctx1)) {
        out("wglshare skipped (OpenGL context unavailable)\n");
        ExitProcess(0);
    }
    if (make_current(g_dc, ctx1) != TRUE || get_current() != ctx1) {
        out("wglshare duplicate make-current failed\n"); ExitProcess(8);
    }
    // Growing the visible window makes wglMakeCurrent resize its private
    // drawable and retry. The retry must release the context-table lock.
    if (!SetWindowPos(hwnd, 0, 0, 0, 256, 256, SWP_NOMOVE | SWP_NOZORDER) ||
        !make_current(g_dc, ctx1) || get_current() != ctx1) {
        out("wglshare resized make-current failed\n"); ExitProcess(22);
    }

    unsigned tex = 0;
    gen_textures(1, &tex);
    bind_texture(0x0DE1 /*GL_TEXTURE_2D*/, tex);

    g_ctx2 = create(g_dc);
    if (!g_ctx2) { out("wglshare create2 failed\n"); ExitProcess(9); }
    /* ctx1 is current on this thread; WGL allows sharing with it anyway. */
    if (!share(ctx1, g_ctx2)) { out("wglshare share failed\n"); ExitProcess(10); }

    /* ctx1 stays current here: the worker must not reach the same window. */
    DWORD tid = 0;
    g_cross_result = -1;
    HANDLE th = CreateThread(0, 0, busy_worker, 0, 0, &tid);
    if (!th) { out("wglshare busy thread failed\n"); ExitProcess(11); }
    if (WaitForSingleObject(th, 5000) != WAIT_OBJECT_0) {
        out("wglshare busy thread timeout\n"); ExitProcess(12);
    }
    CloseHandle(th);
    if (g_cross_result < 0 || (!g_cross_result && g_cross_error != ERROR_BUSY) ||
        get_current() != ctx1) {
        out("wglshare cross-thread make-current changed the main binding\n");
        ExitProcess(13);
    }
    make_current(0, 0);

    th = CreateThread(0, 0, shared_worker, &tex, 0, &tid);
    if (!th) { out("wglshare thread failed\n"); ExitProcess(14); }
    if (WaitForSingleObject(th, 5000) != WAIT_OBJECT_0) {
        out("wglshare shared thread timeout\n"); ExitProcess(15);
    }
    CloseHandle(th);
    if (g_shared != 1) { out("wglshare: texture not shared\n"); ExitProcess(16); }

    g_ready = CreateEventA(0, FALSE, FALSE, 0);
    g_release = CreateEventA(0, FALSE, FALSE, 0);
    if (!g_ready || !g_release) {
        out("wglshare event failed\n"); ExitProcess(17);
    }
    th = CreateThread(0, 0, hold_worker, 0, 0, &tid);
    if (!th) { out("wglshare hold thread failed\n"); ExitProcess(18); }
    if (WaitForSingleObject(g_ready, 5000) != WAIT_OBJECT_0) {
        out("wglshare hold thread not ready\n"); ExitProcess(19);
    }
    SetLastError(0);
    if (destroy(g_ctx2) != FALSE || GetLastError() != ERROR_BUSY) {
        out("wglshare cross-thread delete not busy\n"); ExitProcess(20);
    }
    SetEvent(g_release);
    if (WaitForSingleObject(th, 5000) != WAIT_OBJECT_0) {
        out("wglshare hold thread timeout\n"); ExitProcess(21);
    }
    CloseHandle(th);
    CloseHandle(g_ready);
    CloseHandle(g_release);

    /* The worker returns without releasing; thread teardown must do it. */
    th = CreateThread(0, 0, exit_worker, 0, 0, &tid);
    if (!th) { out("wglshare exit thread failed\n"); ExitProcess(22); }
    if (WaitForSingleObject(th, 5000) != WAIT_OBJECT_0) {
        out("wglshare exit thread timeout\n"); ExitProcess(23);
    }
    CloseHandle(th);
    if (!make_current(g_dc, g_ctx2) || get_current() != g_ctx2) {
        out("wglshare thread-exit release failed\n"); ExitProcess(24);
    }
    /* Deleting the calling thread's current context releases it first. */
    if (!destroy(g_ctx2) || get_current() != 0) {
        out("wglshare current delete failed\n"); ExitProcess(25);
    }
    destroy(ctx1);
    ReleaseDC(hwnd, g_dc);
    DestroyWindow(hwnd);

    out("wglshare ok\n");
    ExitProcess(0);
}
