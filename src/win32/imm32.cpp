#include "core/common.h"
#include "win32/win32.h"
#include "module/module.h"

namespace {
u32 MEW4GAPI ImmCreateContext(void) { return 0; }
u32 MEW4GAPI ImmGetContext(u32 hwnd) { (void)hwnd; return 0; }
BOOL MEW4GAPI ImmDestroyContext(u32 himc) { (void)himc; return TRUE_; }
i32 MEW4GAPI ImmGetCompositionStringW(u32 himc, u32 index, void* buf, u32 len) {
    (void)himc; (void)index; (void)buf; (void)len;
    return 0;
}
i32 MEW4GAPI ImmGetCompositionStringA(u32 himc, u32 index, void* buf, u32 len) {
    (void)himc; (void)index; (void)buf; (void)len;
    return 0;
}
u32 MEW4GAPI ImmGetDefaultIMEWnd(u32 hwnd) { (void)hwnd; return 0; }
BOOL MEW4GAPI ImmReleaseContext(u32 hwnd, u32 himc) { (void)hwnd; (void)himc; return TRUE_; }
u32 MEW4GAPI ImmAssociateContext(u32 hwnd, u32 himc) { (void)hwnd; (void)himc; return 0; }
BOOL MEW4GAPI ImmIsUIMessageW(u32 hwnd, u32 msg, u32 wparam, i32 lparam) {
    (void)hwnd; (void)msg; (void)wparam; (void)lparam;
    return FALSE_;
}
BOOL MEW4GAPI ImmIsUIMessageA(u32 hwnd, u32 msg, u32 wparam, i32 lparam) {
    (void)hwnd; (void)msg; (void)wparam; (void)lparam;
    return FALSE_;
}
BOOL MEW4GAPI ImmSetCompositionStringW(u32 himc, u32 index, const void* set, u32 set_len,
                                       const void* read, u32 read_len) {
    (void)himc; (void)index; (void)set; (void)set_len; (void)read; (void)read_len;
    return FALSE_;
}
}

static const ModuleExport g_imm32_exports[] = {
    {"ImmCreateContext", 0, (void*)&ImmCreateContext, nullptr},
    {"ImmGetContext", 0, (void*)&ImmGetContext, nullptr},
    {"ImmDestroyContext", 0, (void*)&ImmDestroyContext, nullptr},
    {"ImmGetCompositionStringW", 0, (void*)&ImmGetCompositionStringW, nullptr},
    {"ImmGetCompositionStringA", 0, (void*)&ImmGetCompositionStringA, nullptr},
    {"ImmGetDefaultIMEWnd", 0, (void*)&ImmGetDefaultIMEWnd, nullptr},
    {"ImmReleaseContext", 0, (void*)&ImmReleaseContext, nullptr},
    {"ImmAssociateContext", 0, (void*)&ImmAssociateContext, nullptr},
    {"ImmIsUIMessageW", 0, (void*)&ImmIsUIMessageW, nullptr},
    {"ImmIsUIMessageA", 0, (void*)&ImmIsUIMessageA, nullptr},
    {"ImmSetCompositionStringW", 0, (void*)&ImmSetCompositionStringW, nullptr},
};

void imm32_init(void) {
    module_register_builtin("imm32.dll", g_imm32_exports,
                            (u32)ARRAY_SIZE(g_imm32_exports), 0, nullptr);
}
