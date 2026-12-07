// rpcrt4.dll: the UUID helpers used by the crash reporter and COM wrappers.

#include "win32/rpcrt4.h"
#include "win32/win32.h"
#include "core/log.h"
#include "core/strings.h"
#include "module/module.h"

#include <fcntl.h>
#include <time.h>
#include <unistd.h>

namespace {

void fill_random(u8* out, u32 size) {
    u32 done = 0;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        while (done < size) {
            i32 n = (i32)read(fd, out + done, size - done);
            if (n <= 0)
                break;
            done += (u32)n;
        }
        close(fd);
    }
    // Deterministic fallback if the host has no /dev/urandom.
    u32 state = (u32)time(nullptr) ^ ((u32)getpid() << 16) ^ (u32)(uptr)out;
    while (done < size) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        out[done++] = (u8)state;
    }
}

i32 create_uuid(GUID* guid, bool sequential) {
    if (!guid)
        return 87; // RPC_S_INVALID_ARG (an RPC status, not an HRESULT)
    u8 bytes[sizeof(GUID)];
    fill_random(bytes, sizeof(bytes));
    memcpy(guid, bytes, sizeof(GUID));
    // RFC 4122 version 4 (random) / version 1 (time-based) variant.
    guid->Data3 = (u16)((guid->Data3 & 0x0fffu) | (sequential ? 0x1000u : 0x4000u));
    guid->Data4[0] = (u8)((guid->Data4[0] & 0x3fu) | 0x80u);
    return 0; // RPC_S_OK
}

} // namespace

extern "C" {

i32 MEW4GAPI UuidCreate(GUID* guid) {
    return create_uuid(guid, false);
}

i32 MEW4GAPI UuidCreateSequential(GUID* guid) {
    return create_uuid(guid, true);
}

i32 MEW4GAPI UuidToStringW(const GUID* guid, u16** out) {
    if (!out)
        return 1705; // RPC_S_INVALID_STRING_UUID
    static const GUID kNilGuid = {};
    if (!guid)
        guid = &kNilGuid;
    char text[64];
    snprintf(text, sizeof(text),
             "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", guid->Data1,
             guid->Data2, guid->Data3, guid->Data4[0], guid->Data4[1], guid->Data4[2],
             guid->Data4[3], guid->Data4[4], guid->Data4[5], guid->Data4[6],
             guid->Data4[7]);
    u16* buf = (u16*)calloc(64, sizeof(u16));
    if (!buf)
        return 14; // RPC_S_OUT_OF_MEMORY
    for (i32 i = 0; text[i]; i++)
        buf[i] = (u16)(u8)text[i];
    *out = buf;
    return 0;
}

i32 MEW4GAPI UuidFromStringW(const u16* str, GUID* guid) {
    if (!guid)
        return 1705;
    if (!str) {
        memset(guid, 0, sizeof(*guid));
        return 0;
    }
    char text[37];
    for (i32 i = 0; i < 36; ++i) {
        if (!str[i] || str[i] > 0x7f) return 1705;
        text[i] = (char)str[i];
    }
    if (str[36] || text[8] != '-' || text[13] != '-' ||
        text[18] != '-' || text[23] != '-') return 1705;
    text[36] = 0;
    u8 bytes[16];
    i32 count = 0;
    for (i32 i = 0; text[i] && count < 16;) {
        if (text[i] == '-') {
            i++;
            continue;
        }
        int hi = 0, lo = 0;
        char a = text[i], b = text[i + 1];
        if (!b)
            return 1705;
        hi = (a >= '0' && a <= '9') ? a - '0'
             : (a >= 'a' && a <= 'f') ? a - 'a' + 10
             : (a >= 'A' && a <= 'F') ? a - 'A' + 10
                                      : -1;
        lo = (b >= '0' && b <= '9') ? b - '0'
             : (b >= 'a' && b <= 'f') ? b - 'a' + 10
             : (b >= 'A' && b <= 'F') ? b - 'A' + 10
                                      : -1;
        if (hi < 0 || lo < 0)
            return 1705;
        bytes[count++] = (u8)((hi << 4) | lo);
        i += 2;
    }
    if (count != 16)
        return 1705;
    guid->Data1 = ((u32)bytes[0] << 24) | ((u32)bytes[1] << 16) |
                  ((u32)bytes[2] << 8) | bytes[3];
    guid->Data2 = (u16)(((u16)bytes[4] << 8) | bytes[5]);
    guid->Data3 = (u16)(((u16)bytes[6] << 8) | bytes[7]);
    memcpy(guid->Data4, bytes + 8, 8);
    return 0;
}

i32 MEW4GAPI RpcStringFreeW(u16** str) {
    if (str && *str) {
        free(*str);
        *str = nullptr;
    }
    return 0;
}

i32 MEW4GAPI UuidToStringA(const GUID* guid, char** out) {
    if (!guid || !out)
        return 1705; // RPC_S_INVALID_STRING_UUID
    char text[64];
    snprintf(text, sizeof(text),
             "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", guid->Data1,
             guid->Data2, guid->Data3, guid->Data4[0], guid->Data4[1], guid->Data4[2],
             guid->Data4[3], guid->Data4[4], guid->Data4[5], guid->Data4[6],
             guid->Data4[7]);
    *out = strdup(text);
    return *out ? 0 : 14; // RPC_S_OUT_OF_MEMORY
}

i32 MEW4GAPI UuidFromStringA(const char* str, GUID* guid) {
    if (!guid)
        return 1705;
    if (!str) {
        memset(guid, 0, sizeof(*guid));
        return 0;
    }
    u16 wide[64];
    u32 n = 0;
    while (str[n] && n < 63) {
        wide[n] = (u16)(u8)str[n];
        n++;
    }
    wide[n] = 0;
    return UuidFromStringW(wide, guid);
}

i32 MEW4GAPI RpcStringFreeA(char** str) {
    if (str && *str) {
        free(*str);
        *str = nullptr;
    }
    return 0;
}

// There is no RPC runtime behind the built-in DLLs. The stub entry points keep
// their arguments well-defined and report an unavailable server so callers
// take their normal fallback path.
constexpr u32 RPC_S_INVALID_ARG_ = 87;
constexpr u32 RPC_S_OUT_OF_MEMORY_ = 14;
constexpr u32 RPC_S_SERVER_UNAVAILABLE_ = 1722;
constexpr u32 RPC_S_INVALID_STRING_BINDING_ = 1700;

struct RpcBindingObj {
    u32 magic;
    char string[256];
};

constexpr u32 kRpcBindingMagic = 0x5250424e; // 'RPBN'

i32 MEW4GAPI RpcBindingFromStringBindingW(const u16* string_binding, void** binding) {
    if (!binding)
        return RPC_S_INVALID_ARG_;
    *binding = nullptr;
    if (!string_binding)
        return RPC_S_INVALID_STRING_BINDING_;
    char text[512];
    if (utf16_to_utf8(string_binding, -1, text, sizeof(text)) < 0)
        return RPC_S_INVALID_STRING_BINDING_;
    RpcBindingObj* obj = (RpcBindingObj*)calloc(1, sizeof(*obj));
    if (!obj)
        return RPC_S_OUT_OF_MEMORY_;
    obj->magic = kRpcBindingMagic;
    strncpy(obj->string, text, sizeof(obj->string) - 1);
    *binding = obj;
    return 0;
}

i32 MEW4GAPI RpcBindingFree(void** binding) {
    if (binding && *binding) {
        RpcBindingObj* obj = (RpcBindingObj*)*binding;
        if (obj->magic == kRpcBindingMagic)
            free(obj);
        *binding = nullptr;
    }
    return 0;
}

i32 MEW4GAPI RpcBindingSetAuthInfoW(void* binding, const u16* server_princ_name,
                                    u32 authn_level, u32 authn_svc, void* auth_identity,
                                    u32 authz_svc) {
    (void)server_princ_name;
    (void)authn_level;
    (void)authn_svc;
    (void)auth_identity;
    (void)authz_svc;
    if (!binding)
        return RPC_S_INVALID_ARG_;
    return 0;
}

i32 MEW4GAPI RpcStringBindingComposeW(const u16* obj_uuid, const u16* protseq,
                                      const u16* network_addr, const u16* endpoint,
                                      const u16* options, u16** string_binding) {
    if (!string_binding)
        return RPC_S_INVALID_ARG_;
    *string_binding = nullptr;
    char uuid[64] = "", proto[64] = "", net[128] = "", end[128] = "", opt[64] = "";
    if (obj_uuid)
        utf16_to_utf8(obj_uuid, -1, uuid, sizeof(uuid));
    if (protseq)
        utf16_to_utf8(protseq, -1, proto, sizeof(proto));
    if (network_addr)
        utf16_to_utf8(network_addr, -1, net, sizeof(net));
    if (endpoint)
        utf16_to_utf8(endpoint, -1, end, sizeof(end));
    if (options)
        utf16_to_utf8(options, -1, opt, sizeof(opt));
    char text[640];
    usize pos = 0;
    auto append = [&](const char* s) {
        if (!s || !*s)
            return;
        usize n = strlen(s);
        if (pos + n >= sizeof(text))
            n = sizeof(text) - 1 - pos;
        memcpy(text + pos, s, n);
        pos += n;
        text[pos] = 0;
    };
    text[0] = 0;
    if (uuid[0]) {
        append(uuid);
        append("@");
    }
    if (proto[0]) {
        append(proto);
        append(":");
    }
    if (net[0])
        append(net);
    if (end[0] || opt[0]) {
        append("[");
        if (end[0])
            append(end);
        if (opt[0]) {
            if (end[0])
                append(",");
            append(opt);
        }
        append("]");
    }
    u16* wide = (u16*)calloc(pos + 1, sizeof(u16));
    if (!wide)
        return RPC_S_OUT_OF_MEMORY_;
    utf8_to_utf16(text, -1, wide, (i32)pos + 1);
    *string_binding = wide;
    return 0;
}

i32 MEW4GAPI I_RpcExceptionFilter(u32 exception_code) {
    // Fatal CPU/OS/C++ exceptions must not be swallowed by RPC's SEH handler;
    // RPC exceptions are handled.
    switch (exception_code) {
    case 0xc0000005u: // STATUS_ACCESS_VIOLATION
    case 0xc0000006u: // STATUS_IN_PAGE_ERROR
    case 0xc000001du: // STATUS_ILLEGAL_INSTRUCTION
    case 0xc0000096u: // STATUS_PRIVILEGED_INSTRUCTION
    case 0xc00000fdu: // STATUS_STACK_OVERFLOW
    case 0x80000003u: // STATUS_BREAKPOINT
    case 0xe06d7363u: // MSVC C++ EH
        return 0;     // EXCEPTION_CONTINUE_SEARCH
    default:
        return 1;     // EXCEPTION_EXECUTE_HANDLER
    }
}

i32 MEW4GCDECL NdrClientCall2(void* stub_desc, const void* format, ...) {
    (void)stub_desc;
    (void)format;
    return (i32)RPC_S_SERVER_UNAVAILABLE_;
}

} // extern "C"

static const ModuleExport g_rpcrt4_exports[] = {
    {"RpcStringFreeW", 0, (void*)(uptr)&RpcStringFreeW, nullptr},
    {"UuidFromStringW", 0, (void*)(uptr)&UuidFromStringW, nullptr},
    {"UuidToStringW", 0, (void*)(uptr)&UuidToStringW, nullptr},
    {"UuidCreate", 0, (void*)(uptr)&UuidCreate, nullptr},
    {"UuidCreateSequential", 0, (void*)(uptr)&UuidCreateSequential, nullptr},
    {"UuidToStringA", 0, (void*)(uptr)&UuidToStringA, nullptr},
    {"UuidFromStringA", 0, (void*)(uptr)&UuidFromStringA, nullptr},
    {"RpcStringFreeA", 0, (void*)(uptr)&RpcStringFreeA, nullptr},
    {"RpcBindingFromStringBindingW", 0,
     (void*)(uptr)&RpcBindingFromStringBindingW, nullptr},
    {"RpcBindingFree", 0, (void*)(uptr)&RpcBindingFree, nullptr},
    {"RpcBindingSetAuthInfoW", 0, (void*)(uptr)&RpcBindingSetAuthInfoW, nullptr},
    {"RpcStringBindingComposeW", 0, (void*)(uptr)&RpcStringBindingComposeW, nullptr},
    {"I_RpcExceptionFilter", 0, (void*)(uptr)&I_RpcExceptionFilter, nullptr},
    {"NdrClientCall2", 0, (void*)(uptr)&NdrClientCall2, nullptr},
};

void rpcrt4_init(void) {
    Module* m = module_find("rpcrt4.dll");
    if (!m) {
        module_register_builtin("rpcrt4.dll", g_rpcrt4_exports,
                                (u32)ARRAY_SIZE(g_rpcrt4_exports), 0, nullptr);
        return;
    }
    u32 installed = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_rpcrt4_exports); i++) {
        const ModuleExport* e = &g_rpcrt4_exports[i];
        if (module_set_export_fn(m, e->name, e->fn))
            installed++;
        else if (module_add_export(m, e->name, e->fn))
            installed++;
    }
    LOG_DEBUG("rpcrt4: installed %u UUID exports", installed);
}
