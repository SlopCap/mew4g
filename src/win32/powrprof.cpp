#include "core/common.h"
#include "win32/win32.h"
#include "module/module.h"

namespace {
i32 MEW4GAPI CallNtPowerInformation(u32 level, void* in, u32 in_size, void* out, u32 out_size) {
    (void)level; (void)in; (void)in_size; (void)out; (void)out_size;
    return (i32)0xc0000002u; // STATUS_NOT_IMPLEMENTED
}
i32 MEW4GAPI GetPwrCapabilities(void* caps) {
    if (!caps) return 0;
    memset(caps, 0, 76); // SYSTEM_POWER_CAPABILITIES on 32-bit Windows
    return 1;
}
}
static const ModuleExport g_powrprof_exports[] = {
    {"CallNtPowerInformation", 0, (void*)&CallNtPowerInformation, nullptr},
    {"GetPwrCapabilities", 0, (void*)&GetPwrCapabilities, nullptr},
};
void powrprof_init(void) {
    Module* m = module_find("powrprof.dll");
    if (!m)
        m = module_register_builtin("powrprof.dll", g_powrprof_exports,
                                    (u32)ARRAY_SIZE(g_powrprof_exports), 0, nullptr);
    if (!m)
        return;
    for (u32 i = 0; i < ARRAY_SIZE(g_powrprof_exports); i++) {
        if (!module_set_export_fn(m, g_powrprof_exports[i].name,
                                  g_powrprof_exports[i].fn))
            module_add_export(m, g_powrprof_exports[i].name,
                              g_powrprof_exports[i].fn);
    }
    static const ModuleOrdinal ordinals[] = {
        {1, "CallNtPowerInformation"},
    };
    module_install_ordinals(m, ordinals, (u32)ARRAY_SIZE(ordinals));
}
