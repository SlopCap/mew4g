// secur32.dll / sspicli.dll: GetUserNameEx and SSPI security provider stubs.

#include "win32/secur32.h"
#include "win32/win32.h"
#include "core/strings.h"
#include "core/teb.h"
#include "module/module.h"

namespace {

constexpr i32 kSecEOk = 0;
constexpr i32 kSecEUnsupportedFunction = (i32)0x80090302u;
constexpr i32 kSecESecpkgNotFound = (i32)0x80090305u;
constexpr i32 kSecENoCredentials = (i32)0x8009030eu;
constexpr i32 kStatusNotImplemented = (i32)0xc0000002u;
constexpr u32 kErrorMoreData = 234;
constexpr u32 kErrorNoneMapped = 1332;

// EXTENDED_NAME_FORMAT values
constexpr u32 kNameUnknown = 0;
constexpr u32 kNameSamCompatible = 2;

const char* user_name_for_format(u32 format) {
    if (format == kNameSamCompatible)
        return "MEW4G\\user";
    return "user";
}

BOOL MEW4GAPI GetUserNameExA(u32 format, char* buf, u32* size) {
    if (!size || format == kNameUnknown) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    const char* name = user_name_for_format(format);
    u32 len = (u32)strlen(name);
    u32 need = len + 1;
    if (!buf || *size < need) {
        *size = need;
        teb_set_last_error(kErrorMoreData);
        return FALSE_;
    }
    memcpy(buf, name, need);
    *size = len;
    return TRUE_;
}

BOOL MEW4GAPI GetUserNameExW(u32 format, u16* buf, u32* size) {
    if (!size || format == kNameUnknown) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    const char* name = user_name_for_format(format);
    i32 len = utf8_to_utf16(name, -1, nullptr, 0);
    u32 need = (u32)len + 1;
    if (!buf || *size < need) {
        *size = need;
        teb_set_last_error(kErrorMoreData);
        return FALSE_;
    }
    utf8_to_utf16(name, -1, buf, (i32)*size);
    *size = (u32)len;
    return TRUE_;
}

BOOL MEW4GAPI GetComputerObjectNameA(u32 format, char* buf, u32* size) {
    (void)format;
    (void)buf;
    if (size)
        *size = 0;
    teb_set_last_error(kErrorNoneMapped);
    return FALSE_;
}

BOOL MEW4GAPI GetComputerObjectNameW(u32 format, u16* buf, u32* size) {
    (void)format;
    (void)buf;
    if (size)
        *size = 0;
    teb_set_last_error(kErrorNoneMapped);
    return FALSE_;
}

i32 MEW4GAPI EnumerateSecurityPackagesA(u32* count, void** info) {
    if (count)
        *count = 0;
    if (info)
        *info = nullptr;
    return kSecEOk;
}

i32 MEW4GAPI EnumerateSecurityPackagesW(u32* count, void** info) {
    if (count)
        *count = 0;
    if (info)
        *info = nullptr;
    return kSecEOk;
}

i32 MEW4GAPI QuerySecurityPackageInfoA(const char* name, void** info) {
    (void)name;
    if (info)
        *info = nullptr;
    return kSecESecpkgNotFound;
}

i32 MEW4GAPI QuerySecurityPackageInfoW(const u16* name, void** info) {
    (void)name;
    if (info)
        *info = nullptr;
    return kSecESecpkgNotFound;
}

i32 MEW4GAPI FreeContextBuffer(void* buf) {
    (void)buf;
    return kSecEOk;
}

i32 MEW4GAPI AcquireCredentialsHandleA(const char* principal, const char* package,
                                       u32 cred_use, void* logon_id, void* auth_data,
                                       void* get_key_fn, void* get_key_arg,
                                       void* cred, void* expiry) {
    (void)principal; (void)package; (void)cred_use; (void)logon_id;
    (void)auth_data; (void)get_key_fn; (void)get_key_arg; (void)cred; (void)expiry;
    return kSecENoCredentials;
}

i32 MEW4GAPI AcquireCredentialsHandleW(const u16* principal, const u16* package,
                                       u32 cred_use, void* logon_id, void* auth_data,
                                       void* get_key_fn, void* get_key_arg,
                                       void* cred, void* expiry) {
    (void)principal; (void)package; (void)cred_use; (void)logon_id;
    (void)auth_data; (void)get_key_fn; (void)get_key_arg; (void)cred; (void)expiry;
    return kSecENoCredentials;
}

i32 MEW4GAPI FreeCredentialsHandle(void* cred) {
    (void)cred;
    return kSecEOk;
}

i32 MEW4GAPI InitializeSecurityContextA(void* cred, void* ctx, const char* target,
                                        u32 ctx_req, u32 reserved1, u32 data_rep,
                                        void* input, u32 reserved2, void* new_ctx,
                                        void* output, u32* ctx_attr, void* expiry) {
    (void)cred; (void)ctx; (void)target; (void)ctx_req; (void)reserved1;
    (void)data_rep; (void)input; (void)reserved2; (void)new_ctx;
    (void)output; (void)ctx_attr; (void)expiry;
    return kSecEUnsupportedFunction;
}

i32 MEW4GAPI InitializeSecurityContextW(void* cred, void* ctx, const u16* target,
                                        u32 ctx_req, u32 reserved1, u32 data_rep,
                                        void* input, u32 reserved2, void* new_ctx,
                                        void* output, u32* ctx_attr, void* expiry) {
    (void)cred; (void)ctx; (void)target; (void)ctx_req; (void)reserved1;
    (void)data_rep; (void)input; (void)reserved2; (void)new_ctx;
    (void)output; (void)ctx_attr; (void)expiry;
    return kSecEUnsupportedFunction;
}

i32 MEW4GAPI AcceptSecurityContext(void* cred, void* ctx, void* input, u32 ctx_req,
                                   u32 data_rep, void* new_ctx, void* output,
                                   u32* ctx_attr, void* expiry) {
    (void)cred; (void)ctx; (void)input; (void)ctx_req; (void)data_rep;
    (void)new_ctx; (void)output; (void)ctx_attr; (void)expiry;
    return kSecEUnsupportedFunction;
}

i32 MEW4GAPI CompleteAuthToken(void* ctx, void* token) {
    (void)ctx;
    (void)token;
    return kSecEOk;
}

i32 MEW4GAPI DeleteSecurityContext(void* ctx) {
    (void)ctx;
    return kSecEOk;
}

i32 MEW4GAPI ApplyControlToken(void* ctx, void* input) {
    (void)ctx;
    (void)input;
    return kSecEUnsupportedFunction;
}

i32 MEW4GAPI QueryContextAttributesA(void* ctx, u32 attr, void* buf) {
    (void)ctx;
    (void)attr;
    (void)buf;
    return kSecEUnsupportedFunction;
}

i32 MEW4GAPI QueryContextAttributesW(void* ctx, u32 attr, void* buf) {
    (void)ctx;
    (void)attr;
    (void)buf;
    return kSecEUnsupportedFunction;
}

i32 MEW4GAPI QueryCredentialsAttributesA(void* cred, u32 attr, void* buf) {
    (void)cred;
    (void)attr;
    (void)buf;
    return kSecEUnsupportedFunction;
}

i32 MEW4GAPI QueryCredentialsAttributesW(void* cred, u32 attr, void* buf) {
    (void)cred;
    (void)attr;
    (void)buf;
    return kSecEUnsupportedFunction;
}

i32 MEW4GAPI ImpersonateSecurityContext(void* ctx) {
    (void)ctx;
    return kSecEUnsupportedFunction;
}

i32 MEW4GAPI RevertSecurityContext(void* ctx) {
    (void)ctx;
    return kSecEOk;
}

i32 MEW4GAPI MakeSignature(void* ctx, u32 qop, void* msg, u32 seq_no) {
    (void)ctx; (void)qop; (void)msg; (void)seq_no;
    return kSecEUnsupportedFunction;
}

i32 MEW4GAPI VerifySignature(void* ctx, void* msg, u32 seq_no, u32* qop) {
    (void)ctx; (void)msg; (void)seq_no; (void)qop;
    return kSecEUnsupportedFunction;
}

i32 MEW4GAPI EncryptMessage(void* ctx, u32 qop, void* msg, u32 seq_no) {
    (void)ctx; (void)qop; (void)msg; (void)seq_no;
    return kSecEUnsupportedFunction;
}

i32 MEW4GAPI DecryptMessage(void* ctx, void* msg, u32 seq_no, u32* qop) {
    (void)ctx; (void)msg; (void)seq_no; (void)qop;
    return kSecEUnsupportedFunction;
}

i32 MEW4GAPI LsaConnectUntrusted(void** handle) {
    if (handle)
        *handle = nullptr;
    return kStatusNotImplemented;
}

i32 MEW4GAPI LsaDeregisterLogonProcess(void* handle) {
    (void)handle;
    return 0;
}

i32 MEW4GAPI LsaFreeReturnBuffer(void* buf) {
    (void)buf;
    return 0;
}

i32 MEW4GAPI LsaLookupAuthenticationPackage(void* handle, void* name, u32* pkg) {
    (void)handle; (void)name;
    if (pkg)
        *pkg = 0;
    return kStatusNotImplemented;
}

i32 MEW4GAPI LsaCallAuthenticationPackage(void* handle, u32 pkg, void* submit_buf,
                                          u32 submit_len, void** ret_buf,
                                          u32* ret_len, i32* proto_status) {
    (void)handle; (void)pkg; (void)submit_buf; (void)submit_len;
    if (ret_buf) *ret_buf = nullptr;
    if (ret_len) *ret_len = 0;
    if (proto_status) *proto_status = 0;
    return kStatusNotImplemented;
}

struct SecurityFunctionTable {
    u32 dwVersion;
    void* EnumerateSecurityPackages;
    void* QueryCredentialsAttributes;
    void* AcquireCredentialsHandle;
    void* FreeCredentialsHandle;
    void* Reserved2;
    void* InitializeSecurityContext;
    void* AcceptSecurityContext;
    void* CompleteAuthToken;
    void* DeleteSecurityContext;
    void* ApplyControlToken;
    void* QueryContextAttributes;
    void* ImpersonateSecurityContext;
    void* RevertSecurityContext;
    void* MakeSignature;
    void* VerifySignature;
    void* FreeContextBuffer;
    void* QuerySecurityPackageInfo;
    void* Reserved3;
    void* Reserved4;
    void* ExportSecurityContext;
    void* ImportSecurityContext;
    void* AddCredentials;
    void* Reserved8;
    void* QuerySecurityContextToken;
    void* EncryptMessage;
    void* DecryptMessage;
    void* SetContextAttributes;
};

SecurityFunctionTable g_sft_a = {
    1,
    (void*)(uptr)&EnumerateSecurityPackagesA,
    (void*)(uptr)&QueryCredentialsAttributesA,
    (void*)(uptr)&AcquireCredentialsHandleA,
    (void*)(uptr)&FreeCredentialsHandle,
    nullptr,
    (void*)(uptr)&InitializeSecurityContextA,
    (void*)(uptr)&AcceptSecurityContext,
    (void*)(uptr)&CompleteAuthToken,
    (void*)(uptr)&DeleteSecurityContext,
    (void*)(uptr)&ApplyControlToken,
    (void*)(uptr)&QueryContextAttributesA,
    (void*)(uptr)&ImpersonateSecurityContext,
    (void*)(uptr)&RevertSecurityContext,
    (void*)(uptr)&MakeSignature,
    (void*)(uptr)&VerifySignature,
    (void*)(uptr)&FreeContextBuffer,
    (void*)(uptr)&QuerySecurityPackageInfoA,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    (void*)(uptr)&EncryptMessage,
    (void*)(uptr)&DecryptMessage,
    nullptr,
};

SecurityFunctionTable g_sft_w = {
    1,
    (void*)(uptr)&EnumerateSecurityPackagesW,
    (void*)(uptr)&QueryCredentialsAttributesW,
    (void*)(uptr)&AcquireCredentialsHandleW,
    (void*)(uptr)&FreeCredentialsHandle,
    nullptr,
    (void*)(uptr)&InitializeSecurityContextW,
    (void*)(uptr)&AcceptSecurityContext,
    (void*)(uptr)&CompleteAuthToken,
    (void*)(uptr)&DeleteSecurityContext,
    (void*)(uptr)&ApplyControlToken,
    (void*)(uptr)&QueryContextAttributesW,
    (void*)(uptr)&ImpersonateSecurityContext,
    (void*)(uptr)&RevertSecurityContext,
    (void*)(uptr)&MakeSignature,
    (void*)(uptr)&VerifySignature,
    (void*)(uptr)&FreeContextBuffer,
    (void*)(uptr)&QuerySecurityPackageInfoW,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    (void*)(uptr)&EncryptMessage,
    (void*)(uptr)&DecryptMessage,
    nullptr,
};

SecurityFunctionTable* MEW4GAPI InitSecurityInterfaceA(void) {
    return &g_sft_a;
}

SecurityFunctionTable* MEW4GAPI InitSecurityInterfaceW(void) {
    return &g_sft_w;
}

} // namespace

static const ModuleExport g_secur32_exports[] = {
    {"GetUserNameExA", 0, (void*)(uptr)&GetUserNameExA, nullptr},
    {"GetUserNameExW", 0, (void*)(uptr)&GetUserNameExW, nullptr},
    {"GetComputerObjectNameA", 0, (void*)(uptr)&GetComputerObjectNameA, nullptr},
    {"GetComputerObjectNameW", 0, (void*)(uptr)&GetComputerObjectNameW, nullptr},
    {"InitSecurityInterfaceA", 0, (void*)(uptr)&InitSecurityInterfaceA, nullptr},
    {"InitSecurityInterfaceW", 0, (void*)(uptr)&InitSecurityInterfaceW, nullptr},
    {"EnumerateSecurityPackagesA", 0, (void*)(uptr)&EnumerateSecurityPackagesA, nullptr},
    {"EnumerateSecurityPackagesW", 0, (void*)(uptr)&EnumerateSecurityPackagesW, nullptr},
    {"QuerySecurityPackageInfoA", 0, (void*)(uptr)&QuerySecurityPackageInfoA, nullptr},
    {"QuerySecurityPackageInfoW", 0, (void*)(uptr)&QuerySecurityPackageInfoW, nullptr},
    {"FreeContextBuffer", 0, (void*)(uptr)&FreeContextBuffer, nullptr},
    {"AcquireCredentialsHandleA", 0, (void*)(uptr)&AcquireCredentialsHandleA, nullptr},
    {"AcquireCredentialsHandleW", 0, (void*)(uptr)&AcquireCredentialsHandleW, nullptr},
    {"FreeCredentialsHandle", 0, (void*)(uptr)&FreeCredentialsHandle, nullptr},
    {"InitializeSecurityContextA", 0, (void*)(uptr)&InitializeSecurityContextA, nullptr},
    {"InitializeSecurityContextW", 0, (void*)(uptr)&InitializeSecurityContextW, nullptr},
    {"AcceptSecurityContext", 0, (void*)(uptr)&AcceptSecurityContext, nullptr},
    {"CompleteAuthToken", 0, (void*)(uptr)&CompleteAuthToken, nullptr},
    {"DeleteSecurityContext", 0, (void*)(uptr)&DeleteSecurityContext, nullptr},
    {"ApplyControlToken", 0, (void*)(uptr)&ApplyControlToken, nullptr},
    {"QueryContextAttributesA", 0, (void*)(uptr)&QueryContextAttributesA, nullptr},
    {"QueryContextAttributesW", 0, (void*)(uptr)&QueryContextAttributesW, nullptr},
    {"QueryCredentialsAttributesA", 0, (void*)(uptr)&QueryCredentialsAttributesA, nullptr},
    {"QueryCredentialsAttributesW", 0, (void*)(uptr)&QueryCredentialsAttributesW, nullptr},
    {"ImpersonateSecurityContext", 0, (void*)(uptr)&ImpersonateSecurityContext, nullptr},
    {"RevertSecurityContext", 0, (void*)(uptr)&RevertSecurityContext, nullptr},
    {"MakeSignature", 0, (void*)(uptr)&MakeSignature, nullptr},
    {"VerifySignature", 0, (void*)(uptr)&VerifySignature, nullptr},
    {"EncryptMessage", 0, (void*)(uptr)&EncryptMessage, nullptr},
    {"DecryptMessage", 0, (void*)(uptr)&DecryptMessage, nullptr},
    {"SealMessage", 0, (void*)(uptr)&EncryptMessage, nullptr},
    {"UnsealMessage", 0, (void*)(uptr)&DecryptMessage, nullptr},
    {"LsaConnectUntrusted", 0, (void*)(uptr)&LsaConnectUntrusted, nullptr},
    {"LsaDeregisterLogonProcess", 0, (void*)(uptr)&LsaDeregisterLogonProcess, nullptr},
    {"LsaFreeReturnBuffer", 0, (void*)(uptr)&LsaFreeReturnBuffer, nullptr},
    {"LsaLookupAuthenticationPackage", 0, (void*)(uptr)&LsaLookupAuthenticationPackage, nullptr},
    {"LsaCallAuthenticationPackage", 0, (void*)(uptr)&LsaCallAuthenticationPackage, nullptr},
};

void secur32_init(void) {
    module_register_builtin("secur32.dll", g_secur32_exports,
                            (u32)ARRAY_SIZE(g_secur32_exports), 0, nullptr);
    module_register_builtin("sspicli.dll", g_secur32_exports,
                            (u32)ARRAY_SIZE(g_secur32_exports), 0, nullptr);
}
