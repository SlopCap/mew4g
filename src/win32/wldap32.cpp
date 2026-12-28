// wldap32.dll: enough of the Win32 LDAP API for statically linked libcurl.
//
// The bundled libcurl in SonicMania.exe imports a handful of LDAP entry
// points by ordinal, but normal HTTP/HTTPS operation never calls them.  Keep
// an offline implementation here: handles can be created and queried, while
// operations that would need a directory server fail cleanly with
// LDAP_SERVER_DOWN instead of bringing up a real LDAP stack.

#include "win32/wldap32.h"

#include "core/common.h"
#include "module/module.h"

#include <stdlib.h>
#include <string.h>

namespace {

// LDAP result codes from winldap.h.
constexpr u32 kLdapSuccess = 0x00;
constexpr u32 kLdapServerDown = 0x51;

// WLDAP32 uses __cdecl, matching LDAPAPI in winldap.h.
u32 MEW4GCDECL ldap_simple_bind_s(void* ld, const char* dn, const char* passwd) {
    (void)ld;
    (void)dn;
    (void)passwd;
    return kLdapServerDown;
}

u32 MEW4GCDECL ldap_search_s(void* ld, const char* base, u32 scope,
                             const char* filter, char** attrs, u32 attrsonly,
                             void** res) {
    (void)ld;
    (void)base;
    (void)scope;
    (void)filter;
    (void)attrs;
    (void)attrsonly;
    if (res)
        *res = nullptr;
    return kLdapServerDown;
}

u32 MEW4GCDECL ldap_msgfree(void* res) {
    (void)res;
    return kLdapSuccess;
}

const char* MEW4GCDECL ldap_err2string(u32 err) {
    switch (err) {
    case kLdapSuccess: return "Success";
    case 0x01: return "Operations error";
    case 0x02: return "Protocol error";
    case 0x03: return "Time limit exceeded";
    case 0x04: return "Size limit exceeded";
    case 0x10: return "No such attribute";
    case 0x20: return "No such object";
    case 0x22: return "Invalid DN syntax";
    case 0x31: return "Invalid credentials";
    case 0x32: return "Insufficient access rights";
    case 0x33: return "Busy";
    case 0x34: return "Unavailable";
    case 0x50: return "Other (e.g., implementation specific) error";
    case kLdapServerDown: return "Can't contact LDAP server";
    case 0x52: return "Local error";
    case 0x53: return "Encoding error";
    case 0x54: return "Decoding error";
    case 0x55: return "Timed out";
    case 0x57: return "Filter error";
    case 0x59: return "Parameter error";
    case 0x5a: return "No memory";
    case 0x5b: return "Connect error";
    case 0x5c: return "Not Supported";
    case 0x5d: return "Control not found";
    case 0x5e: return "No results returned";
    default: return "Unknown error";
    }
}

void* MEW4GCDECL ldap_first_entry(void* ld, void* res) {
    (void)ld;
    (void)res;
    return nullptr;
}

u32 MEW4GCDECL ldap_unbind_s(void* ld) {
    free(ld);
    return kLdapSuccess;
}

char* MEW4GCDECL ldap_first_attribute(void* ld, void* entry, void** ber) {
    (void)ld;
    (void)entry;
    if (ber)
        *ber = nullptr;
    return nullptr;
}

char* MEW4GCDECL ldap_next_attribute(void* ld, void* entry, void* ber) {
    (void)ld;
    (void)entry;
    (void)ber;
    return nullptr;
}

void** MEW4GCDECL ldap_get_values_len(void* ld, void* msg, const char* attr) {
    (void)ld;
    (void)msg;
    (void)attr;
    return nullptr;
}

u32 MEW4GCDECL ldap_value_free_len(void* vals) {
    (void)vals;
    return kLdapSuccess;
}

char* MEW4GCDECL ldap_get_dn(void* ld, void* entry) {
    (void)ld;
    (void)entry;
    return nullptr;
}

void MEW4GCDECL ldap_memfree(void* block) {
    (void)block;
}

void* MEW4GCDECL ldap_next_entry(void* ld, void* entry) {
    (void)ld;
    (void)entry;
    return nullptr;
}

u32 MEW4GCDECL ldap_set_option(void* ld, i32 option, const void* invalue) {
    (void)ld;
    (void)option;
    (void)invalue;
    return kLdapSuccess;
}

void MEW4GCDECL ber_free(void* ber, i32 freebuf) {
    (void)ber;
    (void)freebuf;
}

void* MEW4GCDECL ldap_init(const char* host, u32 port) {
    (void)host;
    (void)port;
    // Real ldap_init only creates a session handle; it does not connect until
    // the first operation.  Keep enough zeroed space for the public LDAP
    // structure so callers that inspect it see an offline, unbound session.
    return calloc(1, 256);
}

} // namespace

static const ModuleExport g_wldap32_exports[] = {
    {"ldap_simple_bind_s", 60, (void*)&ldap_simple_bind_s, nullptr},
    {"ldap_search_s", 50, (void*)&ldap_search_s, nullptr},
    {"ldap_msgfree", 41, (void*)&ldap_msgfree, nullptr},
    {"ldap_err2string", 22, (void*)&ldap_err2string, nullptr},
    {"ldap_first_entry", 26, (void*)&ldap_first_entry, nullptr},
    {"ldap_unbind_s", 46, (void*)&ldap_unbind_s, nullptr},
    {"ldap_first_attribute", 32, (void*)&ldap_first_attribute, nullptr},
    {"ldap_next_attribute", 33, (void*)&ldap_next_attribute, nullptr},
    {"ldap_get_values_len", 35, (void*)&ldap_get_values_len, nullptr},
    {"ldap_value_free_len", 79, (void*)&ldap_value_free_len, nullptr},
    {"ldap_get_dn", 30, (void*)&ldap_get_dn, nullptr},
    {"ldap_memfree", 200, (void*)&ldap_memfree, nullptr},
    {"ldap_next_entry", 27, (void*)&ldap_next_entry, nullptr},
    {"ldap_set_option", 211, (void*)&ldap_set_option, nullptr},
    {"ber_free", 301, (void*)&ber_free, nullptr},
    {"ldap_init", 143, (void*)&ldap_init, nullptr},
};

void wldap32_init(void) {
    Module* m = module_register_builtin("wldap32.dll", g_wldap32_exports,
                                        (u32)ARRAY_SIZE(g_wldap32_exports), 10,
                                        nullptr);
    if (m)
        module_mark_ordinals(m);
}
