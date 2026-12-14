// wintrust.dll: WinVerifyTrust.
//
// The runtime has no Authenticode verifier and no certificate store, so every
// trust query succeeds. Games use this to decide whether they may start, not
// to inspect the returned trust data, so ERROR_SUCCESS is the useful answer.

#include "win32/wintrust.h"
#include "win32/win32.h"
#include "module/module.h"

extern "C" i32 MEW4GAPI WinVerifyTrust(void* hwnd, void* action, void* data) {
    (void)hwnd;
    (void)action;
    (void)data;
    return 0; // ERROR_SUCCESS
}

extern "C" void* MEW4GAPI WTHelperProvDataFromStateData(void* state_data) {
    (void)state_data;
    return nullptr;
}

extern "C" void* MEW4GAPI WTHelperGetProvSignerFromChain(void* prov_data, u32 idx_signer,
                                                         BOOL counter_signer,
                                                         u32 idx_counter_signer) {
    (void)prov_data;
    (void)idx_signer;
    (void)counter_signer;
    (void)idx_counter_signer;
    return nullptr;
}

extern "C" void* MEW4GAPI WTHelperGetProvCertFromChain(void* sgnr, u32 idx_cert) {
    (void)sgnr;
    (void)idx_cert;
    return nullptr;
}

static const ModuleExport g_wintrust_exports[] = {
    {"WinVerifyTrust", 0, (void*)(uptr)&WinVerifyTrust, nullptr},
    {"WTHelperProvDataFromStateData", 0, (void*)(uptr)&WTHelperProvDataFromStateData, nullptr},
    {"WTHelperGetProvSignerFromChain", 0, (void*)(uptr)&WTHelperGetProvSignerFromChain, nullptr},
    {"WTHelperGetProvCertFromChain", 0, (void*)(uptr)&WTHelperGetProvCertFromChain, nullptr},
};

void wintrust_init(void) {
    module_register_builtin("wintrust.dll", g_wintrust_exports,
                            (u32)ARRAY_SIZE(g_wintrust_exports), 0, nullptr);
}
