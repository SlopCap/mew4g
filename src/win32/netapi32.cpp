#include "core/common.h"
#include "module/module.h"

extern "C" u8 MEW4GAPI Netbios(void* ncb) {
    if (!ncb) return 0x03; // NRC_ILLCMD
    u8* block = (u8*)ncb;
    block[1] = 0x03; // ncb_retcode: NRC_ILLCMD
    block[49] = 0x03; // ncb_cmd_cplt in the 32-bit NCB layout
    return 0x03;
}

static const ModuleExport g_netapi32_exports[] = {
    {"Netbios", 0, (void*)&Netbios, nullptr},
};

void netapi32_init(void) {
    module_register_builtin("netapi32.dll", g_netapi32_exports,
                            (u32)ARRAY_SIZE(g_netapi32_exports), 0, nullptr);
}
