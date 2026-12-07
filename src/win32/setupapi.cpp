#include "core/common.h"
#include "win32/win32.h"
#include "module/module.h"
#include "core/teb.h"

namespace {
u32 MEW4GAPI SetupDiGetClassDevsA(const void* cls, const char* enumr, u32 hwnd, u32 flags) {
    (void)cls; (void)enumr; (void)hwnd; (void)flags;
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return 0xffffffffu;
}
BOOL MEW4GAPI SetupDiEnumDeviceInterfaces(u32 set, void* data, const void* cls, u32 index, void* info) {
    (void)set; (void)data; (void)cls; (void)index; (void)info;
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return FALSE_;
}
BOOL MEW4GAPI SetupDiGetDeviceInterfaceDetailA(u32 set, void* info, void* detail, u32 size, u32* needed, void* device_info) {
    (void)set; (void)info; (void)detail; (void)size; (void)device_info;
    if (needed) *needed = 0;
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return FALSE_;
}
BOOL MEW4GAPI SetupDiDestroyDeviceInfoList(u32 set) { (void)set; return TRUE_; }
}

static const ModuleExport g_setupapi_exports[] = {
    {"SetupDiGetClassDevsA", 0, (void*)&SetupDiGetClassDevsA, nullptr},
    {"SetupDiEnumDeviceInterfaces", 0, (void*)&SetupDiEnumDeviceInterfaces, nullptr},
    {"SetupDiGetDeviceInterfaceDetailA", 0, (void*)&SetupDiGetDeviceInterfaceDetailA, nullptr},
    {"SetupDiDestroyDeviceInfoList", 0, (void*)&SetupDiDestroyDeviceInfoList, nullptr},
};

void setupapi_init(void) {
    module_register_builtin("setupapi.dll", g_setupapi_exports,
                            (u32)ARRAY_SIZE(g_setupapi_exports), 0, nullptr);
}
