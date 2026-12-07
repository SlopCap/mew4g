#include "win32/advapi32.h"
#include "win32/registry.h"
#include "win32/static_registry.h"
#include "win32/win32.h"
#include "core/handles.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/sync.h"
#include "core/teb.h"
#include "core/time.h"
#include "module/module.h"
#include "vfs/vfs.h"

#include <strings.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include <limits.h>

constexpr u32 HKEY_CLASSES_ROOT = 0x80000000u;
constexpr u32 HKEY_CURRENT_USER = 0x80000001u;
constexpr u32 HKEY_LOCAL_MACHINE = 0x80000002u;
constexpr u32 HKEY_USERS = 0x80000003u;
constexpr u32 HKEY_CURRENT_CONFIG = 0x80000005u;
constexpr u32 HKEY_CURRENT_USER_LOCAL_SETTINGS = 0x80000007u;

constexpr u32 KEY_QUERY_VALUE = 0x0001;
constexpr u32 KEY_SET_VALUE = 0x0002;
constexpr u32 KEY_CREATE_SUB_KEY = 0x0004;
constexpr u32 KEY_ENUMERATE_SUB_KEYS = 0x0008;
constexpr u32 KEY_NOTIFY = 0x0010;
constexpr u32 KEY_CREATE_LINK = 0x0020;
constexpr u32 KEY_READ = 0x20019;
constexpr u32 KEY_WRITE = 0x20006;
constexpr u32 KEY_ALL_ACCESS = 0x2003f;
constexpr u32 REG_OPTION_NON_VOLATILE = 0;
constexpr u32 REG_CREATED_NEW_KEY = 1;
constexpr u32 REG_OPENED_EXISTING_KEY = 2;

constexpr u32 REG_NONE = 0;
constexpr u32 REG_SZ = 1;
constexpr u32 REG_EXPAND_SZ = 2;
constexpr u32 REG_BINARY = 3;
constexpr u32 REG_DWORD = 4;
constexpr u32 REG_DWORD_BIG_ENDIAN = 5;
constexpr u32 REG_LINK = 6;
constexpr u32 REG_MULTI_SZ = 7;
constexpr u32 REG_QWORD = 11;

constexpr u32 ERROR_MORE_DATA = 234;
constexpr u32 ERROR_NO_MORE_ITEMS = 259;
constexpr u32 ERROR_FILE_NOT_FOUND_LOCAL = 2;

RegKey* g_registry_roots[8] = {};
static bool g_loading = false;
static mew4g_mutex_t g_registry_lock = MEW4G_MUTEX_INITIALIZER;
extern "C" { static void reg_free_subtree(RegKey* k); }

struct RegistryGuard {
    RegistryGuard() { mew4g_mutex_lock(&g_registry_lock); }
    ~RegistryGuard() { mew4g_mutex_unlock(&g_registry_lock); }
};

extern "C" i32 MEW4GAPI MultiByteToWideChar(u32, u32, const char*, i32, u16*, i32);
extern "C" i32 MEW4GAPI WideCharToMultiByte(u32, u32, const u16*, i32, char*, i32, const char*, BOOL*);

static bool is_string_type(u32 type) {
    return type == REG_SZ || type == REG_EXPAND_SZ || type == REG_MULTI_SZ;
}

RegKey* reg_new_key(RegKey* parent, const char* name) {
    RegKey* k = (RegKey*)calloc(1, sizeof(RegKey));
    if (!k)
        return nullptr;
    k->name = strdup(name ? name : "");
    if (!k->name) {
        free(k);
        return nullptr;
    }
    k->parent = parent;
    if (parent) {
        if (!parent->first_child) {
            parent->first_child = k;
        } else {
            RegKey* p = parent->first_child;
            while (p->next_sibling)
                p = p->next_sibling;
            p->next_sibling = k;
        }
    }
    return k;
}

static RegKey* reg_find_child(RegKey* parent, const char* name) {
    if (!parent)
        return nullptr;
    for (RegKey* k = parent->first_child; k; k = k->next_sibling) {
        if (!strcasecmp(k->name, name))
            return k;
    }
    return nullptr;
}

static RegKey* reg_resolve_key(u32 hkey) {
    if (hkey >= 0x80000000u) {
        switch (hkey) {
        case HKEY_CLASSES_ROOT: return g_registry_roots[0];
        case HKEY_CURRENT_USER:
        case HKEY_CURRENT_USER_LOCAL_SETTINGS: return g_registry_roots[1];
        case HKEY_LOCAL_MACHINE: return g_registry_roots[2];
        case HKEY_USERS: return g_registry_roots[3];
        case HKEY_CURRENT_CONFIG: return g_registry_roots[4];
        default: return nullptr;
        }
    }
    RegKey* k = (RegKey*)handle_get(hkey, HANDLE_REGKEY);
    return k && !k->deleted ? k : nullptr;
}

RegKey* reg_walk(RegKey* base, const char* path, bool create) {
    if (!base || base->deleted)
        return nullptr;
    if (!path || !*path)
        return base;
    char buf[1024];
    usize n = strlen(path);
    if (n >= sizeof(buf))
        return nullptr;
    memcpy(buf, path, n + 1);
    RegKey* cur = base;
    char* p = buf;
    while (*p) {
        while (*p == '\\' || *p == '/')
            p++;
        if (!*p)
            break;
        char* sep = p;
        while (*sep && *sep != '\\' && *sep != '/')
            sep++;
        char saved = *sep;
        *sep = 0;
        RegKey* next = reg_find_child(cur, p);
        if (!next) {
            if (!create)
                return nullptr;
            next = reg_new_key(cur, p);
            if (!next)
                return nullptr;
        }
        cur = next;
        *sep = saved;
        p = sep;
    }
    return cur;
}

static RegValue* reg_find_value(RegKey* k, const char* name) {
    if (!k)
        return nullptr;
    const char* target = name ? name : "";
    for (RegValue* v = k->values; v; v = v->next) {
        if (!strcasecmp(v->name, target))
            return v;
    }
    return nullptr;
}

RegValue* reg_set_value(RegKey* k, const char* name, u32 type, const void* data,
                        u32 size) {
    if (!k)
        return nullptr;
    const char* target = name ? name : "";
    if (size && !data)
        return nullptr;
    u8* copy = nullptr;
    if (size) {
        copy = (u8*)malloc(size);
        if (!copy)
            return nullptr;
        memcpy(copy, data, size);
    }
    RegValue* v = reg_find_value(k, target);
    if (!v) {
        v = (RegValue*)calloc(1, sizeof(RegValue));
        if (!v) {
            free(copy);
            return nullptr;
        }
        v->name = strdup(target);
        if (!v->name) {
            free(copy);
            free(v);
            return nullptr;
        }
        if (!k->values) {
            k->values = v;
        } else {
            RegValue* p = k->values;
            while (p->next)
                p = p->next;
            p->next = v;
        }
    }
    free(v->data);
    v->data = copy;
    v->size = size;
    v->type = type;
    return v;
}

static bool reg_save(void);

static u32 reg_data_required(const RegValue* v, bool wide) {
    if (!v)
        return 0;
    if (!wide && is_string_type(v->type)) {
        i32 units = (i32)(v->size / 2);
        return units ? (u32)WideCharToMultiByte(0, 0, (const u16*)v->data, units,
                                                nullptr, 0, nullptr, nullptr) : 0;
    }
    return v->size;
}

static bool reg_copy_value_data(const RegValue* v, void* dst, u32 cap, u32* written,
                                bool wide) {
    if (!v) {
        *written = 0;
        return false;
    }
    if (!wide && is_string_type(v->type)) {
        i32 wl = (i32)(v->size / 2);
        i32 need = wl ? WideCharToMultiByte(0, 0, (const u16*)v->data, wl,
                                             nullptr, 0, nullptr, nullptr) : 0;
        *written = (u32)need;
        if (!dst)
            return true;
        if (cap < (u32)need)
            return false;
        if (need)
            WideCharToMultiByte(0, 0, (const u16*)v->data, wl, (char*)dst, need, nullptr, nullptr);
        return true;
    }
    if (!dst) {
        *written = v->size;
        return true;
    }
    u32 copy = v->size < cap ? v->size : cap;
    if (dst && copy)
        memcpy(dst, v->data, copy);
    *written = v->size;
    return v->size <= cap;
}

static bool reg_set_string_a(RegKey* k, const char* name, u32 type, const char* data,
                             u32 size) {
    if (size && !data)
        return false;
    if (size > (u32)(INT_MAX / 2 - 2))
        return false;
    i32 src_len = (i32)size;
    i32 cap = src_len + 1;
    u16* wide = (u16*)calloc((usize)cap, 2);
    if (!wide)
        return false;
    i32 n = src_len ? MultiByteToWideChar(0, 0, data, src_len, wide, cap) : 0;
    bool ok = reg_set_value(k, name, type, wide, (u32)n * 2) != nullptr;
    free(wide);
    return ok;
}

static void reg_seed_value(RegKey* root, const char* path, const char* name, u32 type,
                           const char* str) {
    RegKey* k = reg_walk(root, path, true);
    if (!k)
        return;
    if (type == REG_DWORD) {
        u32 v = (u32)strtoul(str, nullptr, 0);
        reg_set_value(k, name, REG_DWORD, &v, 4);
    } else {
        i32 n = (i32)strlen(str);
        u16* wide = (u16*)calloc((usize)n + 1, 2);
        if (!wide)
            return;
        utf8_to_utf16(str, n, wide, n + 1);
        reg_set_value(k, name, type, wide, (u32)(n + 1) * 2);
        free(wide);
    }
}

static void reg_seed(void) {
    RegKey* hklm = g_registry_roots[2];
    RegKey* hkcu = g_registry_roots[1];
    reg_seed_value(hklm, "Software\\Microsoft\\Windows NT\\CurrentVersion", "ProductName",
                   REG_SZ, "Windows 10 Pro");
    reg_seed_value(hklm, "Software\\Microsoft\\Windows NT\\CurrentVersion", "CurrentVersion",
                   REG_SZ, "10.0");
    reg_seed_value(hklm, "Software\\Microsoft\\Windows NT\\CurrentVersion", "CurrentBuild",
                   REG_SZ, "19045");
    reg_seed_value(hklm, "Software\\Microsoft\\Windows NT\\CurrentVersion", "CurrentBuildNumber",
                   REG_SZ, "19045");
    reg_seed_value(hklm, "Software\\Microsoft\\Windows NT\\CurrentVersion", "ProductId",
                   REG_SZ, "00330-80000-00000-AA000");
    reg_seed_value(hklm, "Software\\Microsoft\\Windows NT\\CurrentVersion", "RegisteredOwner",
                   REG_SZ, "mew4g");
    reg_seed_value(hklm, "Software\\Microsoft\\Windows\\CurrentVersion", "ProgramFilesDir",
                   REG_SZ, "C:\\Program Files");
    reg_seed_value(hklm, "Software\\Microsoft\\Windows\\CurrentVersion", "CommonFilesDir",
                   REG_SZ, "C:\\Program Files\\Common Files");
    reg_seed_value(hklm, "System\\CurrentControlSet\\Control\\Nls\\CodePage", "ACP", REG_SZ,
                   "1252");
    reg_seed_value(hklm, "System\\CurrentControlSet\\Control\\Nls\\CodePage", "OEMCP", REG_SZ,
                   "437");
    reg_seed_value(hklm, "System\\CurrentControlSet\\Control\\Nls\\CodePage", "MACCP", REG_SZ,
                   "10000");
    reg_seed_value(hkcu, "Software\\Wine", "Version", REG_SZ, "mew4g");
}

// Values from src/static_registry.txt, compiled in and re-applied after every
// registry load: a game's own writes are undone at the next start.
static void reg_apply_static(void) {
    if (!g_mew4g_static_registry_count)
        return;
    static const char* const roots[] = {"HKEY_CLASSES_ROOT", "HKEY_CURRENT_USER",
                                        "HKEY_LOCAL_MACHINE", "HKEY_USERS",
                                        "HKEY_CURRENT_CONFIG"};
    u32 applied = 0;
    for (u32 i = 0; i < g_mew4g_static_registry_count; i++) {
        const Mew4gStaticRegValue* e = &g_mew4g_static_registry[i];
        const char* sub = strchr(e->key, '\\');
        usize root_len = sub ? (usize)(sub - e->key) : strlen(e->key);
        RegKey* base = nullptr;
        for (u32 r = 0; r < ARRAY_SIZE(roots) && !base; r++) {
            if (strlen(roots[r]) == root_len && !strncasecmp(roots[r], e->key, root_len))
                base = g_registry_roots[r];
        }
        RegKey* k = base ? reg_walk(base, sub ? sub + 1 : "", true) : nullptr;
        u32 type = 0;
        bool ok = k != nullptr;
        if (ok) {
            if (!strcmp(e->type, "REG_SZ"))
                type = REG_SZ;
            else if (!strcmp(e->type, "REG_EXPAND_SZ"))
                type = REG_EXPAND_SZ;
            else if (!strcmp(e->type, "REG_DWORD"))
                type = REG_DWORD;
            else if (!strcmp(e->type, "REG_QWORD"))
                type = REG_QWORD;
            else if (!strcmp(e->type, "REG_BINARY"))
                type = REG_BINARY;
            else
                ok = false;
        }
        if (ok && (type == REG_SZ || type == REG_EXPAND_SZ)) {
            ok = reg_set_string_a(k, e->name, type, e->value, (u32)strlen(e->value) + 1);
        } else if (ok && type == REG_DWORD) {
            u32 v = (u32)strtoul(e->value, nullptr, 0);
            ok = reg_set_value(k, e->name, type, &v, 4) != nullptr;
        } else if (ok && type == REG_QWORD) {
            u64 v = (u64)strtoull(e->value, nullptr, 0);
            ok = reg_set_value(k, e->name, type, &v, 8) != nullptr;
        } else if (ok) {
            // REG_BINARY: the generator emits an even number of hex digits.
            usize len = strlen(e->value) / 2;
            u8* bytes = (u8*)calloc(len ? len : 1, 1);
            ok = bytes != nullptr;
            for (usize b = 0; ok && b < len; b++) {
                char hex[3] = {e->value[b * 2], e->value[b * 2 + 1], 0};
                bytes[b] = (u8)strtoul(hex, nullptr, 16);
            }
            ok = ok && reg_set_value(k, e->name, type, bytes, (u32)len) != nullptr;
            free(bytes);
        }
        if (ok)
            applied++;
        else
            LOG_WARN("advapi32: bad static registry entry %s\\%s", e->key, e->name);
    }
    LOG_DEBUG("advapi32: enforced %u/%u static registry values", applied,
             (u32)g_mew4g_static_registry_count);
}

// YAML persistence (registry_yaml.cpp): rewritten on every guest mutation.
static bool reg_save(void) {
    if (g_loading)
        return true;
    const char* prefix = vfs_prefix();
    if (!prefix || !*prefix)
        return false;
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/registry.yaml", prefix);
    if (n < 0 || (usize)n >= sizeof(path))
        return false;
    bool ok = registry_yaml_save(path);
    if (!ok)
        LOG_WARN("advapi32: failed to write %s", path);
    return ok;
}

// Reads the prefix registry into the tree. Returns false when an existing
// file could not be read: its contents may still be recoverable, so the
// caller must not overwrite it. A prefix with no registry at all returns true
// so the caller can create the file.
static bool reg_load(void) {
    const char* prefix = vfs_prefix();
    if (!prefix || !*prefix)
        return true;
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/registry.yaml", prefix);
    if (n < 0 || (usize)n >= sizeof(path))
        return false;
    struct stat st;
    if (stat(path, &st) != 0)
        return true;
    g_loading = true;
    bool ok = registry_yaml_load(path);
    g_loading = false;
    if (!ok)
        LOG_WARN("advapi32: %s is corrupt, keeping the registry in memory", path);
    return ok;
}

static u32 reg_handle_for(RegKey* k) {
    if (!k)
        return 0;
    u32 h = handle_alloc(HANDLE_REGKEY, k);
    if (h)
        k->open_handles++;
    return h;
}

static u32 reg_query_value(RegKey* k, const char* name, u32* type, void* data, u32* size,
                            bool wide) {
    if (!k) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return ERROR_INVALID_HANDLE;
    }
    if (data && !size)
        return ERROR_INVALID_PARAMETER;
    RegValue* v = reg_find_value(k, name);
    if (!v) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND_LOCAL);
        return ERROR_FILE_NOT_FOUND_LOCAL;
    }
    if (type)
        *type = v->type;
    if (!size)
        return 0;
    u32 required = reg_data_required(v, wide);
    if (!data) {
        *size = required;
        return 0;
    }
    u32 written = 0;
    if (!reg_copy_value_data(v, data, *size, &written, wide)) {
        *size = written;
        teb_set_last_error(ERROR_MORE_DATA);
        return ERROR_MORE_DATA;
    }
    *size = written;
    return 0;
}

extern "C" {

i32 MEW4GAPI RegOpenKeyExA(u32 hkey, const char* subkey, u32 options, u32 sam, u32* result) {
    (void)options;
    (void)sam;
    RegistryGuard guard;
    if (!result) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return ERROR_INVALID_PARAMETER;
    }
    RegKey* base = reg_resolve_key(hkey);
    if (!base) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return ERROR_INVALID_HANDLE;
    }
    RegKey* k = reg_walk(base, subkey, false);
    if (!k) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND_LOCAL);
        return ERROR_FILE_NOT_FOUND_LOCAL;
    }
    u32 h = reg_handle_for(k);
    if (!h)
        return ERROR_NOT_ENOUGH_MEMORY;
    *result = h;
    return 0;
}

i32 MEW4GAPI RegOpenKeyExW(u32 hkey, const u16* subkey, u32 options, u32 sam, u32* result) {
    char tmp[1024] = {};
    utf16_to_utf8(subkey, -1, tmp, sizeof(tmp));
    return RegOpenKeyExA(hkey, tmp, options, sam, result);
}

i32 MEW4GAPI RegOpenKeyA(u32 hkey, const char* subkey, u32* result) {
    return RegOpenKeyExA(hkey, subkey, 0, KEY_READ, result);
}

i32 MEW4GAPI RegOpenKeyW(u32 hkey, const u16* subkey, u32* result) {
    char tmp[1024] = {};
    utf16_to_utf8(subkey, -1, tmp, sizeof(tmp));
    return RegOpenKeyA(hkey, tmp, result);
}

i32 MEW4GAPI RegCreateKeyExA(u32 hkey, const char* subkey, u32 reserved, const char* cls,
                           u32 options, u32 sam, void* sa, u32* result, u32* disposition) {
    (void)reserved;
    (void)cls;
    (void)options;
    (void)sam;
    (void)sa;
    RegistryGuard guard;
    if (!result) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return ERROR_INVALID_PARAMETER;
    }
    RegKey* base = reg_resolve_key(hkey);
    if (!base) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return ERROR_INVALID_HANDLE;
    }
    bool existed = true;
    RegKey* k = reg_walk(base, subkey, false);
    if (!k) {
        existed = false;
        k = reg_walk(base, subkey, true);
    }
    if (!k)
        return ERROR_NOT_ENOUGH_MEMORY;
    // Persist before handing out a handle: on failure the call must not leak a
    // handle (or its open_handles reference) to the caller.
    if (!reg_save())
        return ERROR_ACCESS_DENIED;
    u32 h = reg_handle_for(k);
    if (!h)
        return ERROR_NOT_ENOUGH_MEMORY;
    *result = h;
    if (disposition)
        *disposition = existed ? REG_OPENED_EXISTING_KEY : REG_CREATED_NEW_KEY;
    return 0;
}

i32 MEW4GAPI RegCreateKeyExW(u32 hkey, const u16* subkey, u32 reserved, const u16* cls,
                           u32 options, u32 sam, void* sa, u32* result, u32* disposition) {
    char tmp[1024] = {};
    char c[256] = {};
    utf16_to_utf8(subkey, -1, tmp, sizeof(tmp));
    utf16_to_utf8(cls, -1, c, sizeof(c));
    return RegCreateKeyExA(hkey, tmp, reserved, c, options, sam, sa, result, disposition);
}

i32 MEW4GAPI RegCreateKeyA(u32 hkey, const char* subkey, u32* result) {
    return RegCreateKeyExA(hkey, subkey, 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, result,
                           nullptr);
}

i32 MEW4GAPI RegCreateKeyW(u32 hkey, const u16* subkey, u32* result) {
    char tmp[1024] = {};
    utf16_to_utf8(subkey, -1, tmp, sizeof(tmp));
    return RegCreateKeyA(hkey, tmp, result);
}

i32 MEW4GAPI RegCloseKey(u32 hkey) {
    RegistryGuard guard;
    if (hkey >= 0x80000000u)
        return reg_resolve_key(hkey) ? 0 : ERROR_INVALID_HANDLE;
    RegKey* k = (RegKey*)handle_get(hkey, HANDLE_REGKEY);
    if (!k || !handle_close(hkey, nullptr, nullptr))
        return ERROR_INVALID_HANDLE;
    if (k->open_handles)
        k->open_handles--;
    if (k->deleted && !k->open_handles)
        reg_free_subtree(k);
    return 0;
}

i32 MEW4GAPI RegSetValueExA(u32 hkey, const char* name, u32 reserved, u32 type,
                          const u8* data, u32 size) {
    (void)reserved;
    RegistryGuard guard;
    RegKey* k = reg_resolve_key(hkey);
    if (!k)
        return ERROR_INVALID_HANDLE;
    if (size && !data)
        return ERROR_INVALID_PARAMETER;
    if (is_string_type(type)) {
        if (!reg_set_string_a(k, name, type, (const char*)data, size))
            return ERROR_NOT_ENOUGH_MEMORY;
    } else {
        if (!reg_set_value(k, name, type, data, size))
            return ERROR_NOT_ENOUGH_MEMORY;
    }
    return reg_save() ? 0 : ERROR_ACCESS_DENIED;
}

i32 MEW4GAPI RegSetValueExW(u32 hkey, const u16* name, u32 reserved, u32 type,
                          const u8* data, u32 size) {
    (void)reserved;
    char tmp[1024] = {};
    utf16_to_utf8(name, -1, tmp, sizeof(tmp));
    RegistryGuard guard;
    RegKey* k = reg_resolve_key(hkey);
    if (!k)
        return ERROR_INVALID_HANDLE;
    if (size && !data)
        return ERROR_INVALID_PARAMETER;
    if (!reg_set_value(k, tmp, type, data, size))
        return ERROR_NOT_ENOUGH_MEMORY;
    return reg_save() ? 0 : ERROR_ACCESS_DENIED;
}

i32 MEW4GAPI RegQueryValueExA(u32 hkey, const char* name, u32* reserved, u32* type, u8* data,
                            u32* size) {
    (void)reserved;
    RegistryGuard guard;
    return (i32)reg_query_value(reg_resolve_key(hkey), name, type, data, size, false);
}

i32 MEW4GAPI RegQueryValueExW(u32 hkey, const u16* name, u32* reserved, u32* type, u8* data,
                            u32* size) {
    (void)reserved;
    char tmp[1024] = {};
    utf16_to_utf8(name, -1, tmp, sizeof(tmp));
    RegistryGuard guard;
    return (i32)reg_query_value(reg_resolve_key(hkey), tmp, type, data, size, true);
}

i32 MEW4GAPI RegDeleteValueA(u32 hkey, const char* name) {
    RegistryGuard guard;
    RegKey* k = reg_resolve_key(hkey);
    if (!k)
        return ERROR_INVALID_HANDLE;
    const char* target = name ? name : "";
    RegValue** pp = &k->values;
    while (*pp) {
        if (!strcasecmp((*pp)->name, target)) {
            RegValue* v = *pp;
            *pp = v->next;
            free(v->name);
            free(v->data);
            free(v);
            return reg_save() ? 0 : ERROR_ACCESS_DENIED;
        }
        pp = &(*pp)->next;
    }
    return ERROR_FILE_NOT_FOUND_LOCAL;
}

i32 MEW4GAPI RegDeleteValueW(u32 hkey, const u16* name) {
    char tmp[1024] = {};
    utf16_to_utf8(name, -1, tmp, sizeof(tmp));
    return RegDeleteValueA(hkey, tmp);
}

static void reg_free_subtree(RegKey* k) {
    if (!k)
        return;
    RegKey* c = k->first_child;
    while (c) {
        RegKey* next = c->next_sibling;
        reg_free_subtree(c);
        c = next;
    }
    RegValue* v = k->values;
    while (v) {
        RegValue* next = v->next;
        free(v->name);
        free(v->data);
        free(v);
        v = next;
    }
    free(k->name);
    free(k);
}

i32 MEW4GAPI RegDeleteKeyExA(u32 hkey, const char* subkey, u32 sam, u32 reserved) {
    (void)sam;
    (void)reserved;
    RegistryGuard guard;
    RegKey* base = reg_resolve_key(hkey);
    if (!base)
        return ERROR_INVALID_HANDLE;
    RegKey* k = reg_walk(base, subkey, false);
    if (!k || k == base)
        return ERROR_FILE_NOT_FOUND_LOCAL;
    // RegDeleteKey removes only a leaf; recursive deletion is a different API.
    if (k->first_child)
        return ERROR_ACCESS_DENIED;
    RegKey** pp = &k->parent->first_child;
    while (*pp && *pp != k)
        pp = &(*pp)->next_sibling;
    if (*pp)
        *pp = k->next_sibling;
    k->parent = nullptr;
    k->next_sibling = nullptr;
    k->deleted = true;
    if (!k->open_handles)
        reg_free_subtree(k);
    return reg_save() ? 0 : ERROR_ACCESS_DENIED;
}

i32 MEW4GAPI RegDeleteKeyExW(u32 hkey, const u16* subkey, u32 sam, u32 reserved) {
    char tmp[1024] = {};
    utf16_to_utf8(subkey, -1, tmp, sizeof(tmp));
    return RegDeleteKeyExA(hkey, tmp, sam, reserved);
}

i32 MEW4GAPI RegDeleteKeyA(u32 hkey, const char* subkey) {
    return RegDeleteKeyExA(hkey, subkey, 0, 0);
}

i32 MEW4GAPI RegDeleteKeyW(u32 hkey, const u16* subkey) {
    char tmp[1024] = {};
    utf16_to_utf8(subkey, -1, tmp, sizeof(tmp));
    return RegDeleteKeyA(hkey, tmp);
}

i32 MEW4GAPI RegEnumKeyExA(u32 hkey, u32 index, char* name, u32* name_len, u32* reserved,
                         char* cls, u32* cls_len, void* last_write) {
    (void)reserved;
    if (!name || !name_len || (cls && !cls_len))
        return ERROR_INVALID_PARAMETER;
    if (last_write)
        memset(last_write, 0, sizeof(u64));
    RegistryGuard guard;
    RegKey* k = reg_resolve_key(hkey);
    if (!k)
        return ERROR_INVALID_HANDLE;
    u32 i = 0;
    for (RegKey* c = k->first_child; c; c = c->next_sibling, i++) {
        if (i == index) {
            u32 len = (u32)strlen(c->name);
            if (*name_len <= len) {
                *name_len = len + 1;
                return ERROR_MORE_DATA;
            }
            memcpy(name, c->name, len + 1);
            *name_len = len;
            if (cls && *cls_len > 0)
                cls[0] = 0;
            if (cls_len)
                *cls_len = 0;
            return 0;
        }
    }
    return ERROR_NO_MORE_ITEMS;
}

i32 MEW4GAPI RegEnumKeyExW(u32 hkey, u32 index, u16* name, u32* name_len, u32* reserved,
                         u16* cls, u32* cls_len, void* last_write) {
    char tmp[1024] = {};
    u32 cap = sizeof(tmp);
    if (!name || !name_len || (cls && !cls_len))
        return ERROR_INVALID_PARAMETER;
    i32 rc = RegEnumKeyExA(hkey, index, tmp, &cap, reserved, nullptr, cls_len, last_write);
    if (rc != 0)
        return rc;
    {
        i32 need = utf8_to_utf16(tmp, -1, nullptr, 0);
        if (*name_len < (u32)need + 1) {
            *name_len = (u32)need + 1;
            return ERROR_MORE_DATA;
        }
        utf8_to_utf16(tmp, -1, name, (i32)*name_len);
        *name_len = (u32)need;
    }
    if (cls && *cls_len > 0)
        cls[0] = 0;
    if (cls_len)
        *cls_len = 0;
    return rc;
}

i32 MEW4GAPI RegEnumKeyA(u32 hkey, u32 index, char* name, u32 size) {
    u32 cap = size;
    return RegEnumKeyExA(hkey, index, name, &cap, nullptr, nullptr, nullptr, nullptr);
}

i32 MEW4GAPI RegEnumKeyW(u32 hkey, u32 index, u16* name, u32 size) {
    u32 cap = size;
    return RegEnumKeyExW(hkey, index, name, &cap, nullptr, nullptr, nullptr, nullptr);
}

i32 MEW4GAPI RegEnumValueA(u32 hkey, u32 index, char* name, u32* name_len, u32* reserved,
                         u32* type, u8* data, u32* data_len) {
    (void)reserved;
    if (!name || !name_len || (data && !data_len))
        return ERROR_INVALID_PARAMETER;
    RegistryGuard guard;
    RegKey* k = reg_resolve_key(hkey);
    if (!k)
        return ERROR_INVALID_HANDLE;
    u32 i = 0;
    for (RegValue* v = k->values; v; v = v->next, i++) {
        if (i != index)
            continue;
        u32 req = (u32)strlen(v->name) + 1;
        if (name && name_len) {
            if (*name_len < req) {
                *name_len = req;
                return ERROR_MORE_DATA;
            }
        }
        if (data_len) {
            u32 written = 0;
            if (!reg_copy_value_data(v, data, *data_len, &written, false)) {
                *data_len = written;
                return ERROR_MORE_DATA;
            }
            *data_len = written;
        }
        if (name && name_len) {
            memcpy(name, v->name, req);
            *name_len = req - 1;
        }
        if (type)
            *type = v->type;
        return 0;
    }
    return ERROR_NO_MORE_ITEMS;
}

i32 MEW4GAPI RegEnumValueW(u32 hkey, u32 index, u16* name, u32* name_len, u32* reserved,
                         u32* type, u8* data, u32* data_len) {
    (void)reserved;
    if (!name || !name_len || (data && !data_len))
        return ERROR_INVALID_PARAMETER;
    RegistryGuard guard;
    RegKey* k = reg_resolve_key(hkey);
    if (!k)
        return ERROR_INVALID_HANDLE;
    u32 i = 0;
    for (RegValue* v = k->values; v; v = v->next, i++) {
        if (i != index)
            continue;
        i32 need = 0;
        if (name && name_len) {
            need = utf8_to_utf16(v->name, -1, nullptr, 0);
            if (*name_len < (u32)need + 1) {
                *name_len = (u32)need + 1;
                return ERROR_MORE_DATA;
            }
        }
        if (data_len) {
            u32 written = 0;
            if (!reg_copy_value_data(v, data, *data_len, &written, true)) {
                *data_len = written;
                return ERROR_MORE_DATA;
            }
            *data_len = written;
        }
        if (name && name_len) {
            utf8_to_utf16(v->name, -1, name, (i32)*name_len);
            *name_len = (u32)need;
        }
        if (type)
            *type = v->type;
        return 0;
    }
    return ERROR_NO_MORE_ITEMS;
}

static i32 reg_query_info_key(u32 hkey, void* cls, u32* cls_len, u32* subkeys,
                              u32* max_subkey, u32* max_class, u32* values,
                              u32* max_value_name, u32* max_value, bool wide) {
    RegistryGuard guard;
    RegKey* k = reg_resolve_key(hkey);
    if (!k) return ERROR_INVALID_HANDLE;
    if (cls && !cls_len) return ERROR_INVALID_PARAMETER;
    if (cls && !*cls_len) {
        *cls_len = 0;
        return ERROR_MORE_DATA;
    }
    u32 sc = 0, vc = 0, ms = 0, mvn = 0, mv = 0;
    for (RegKey* c = k->first_child; c; c = c->next_sibling) {
        sc++;
        u32 n = wide ? (u32)utf8_to_utf16(c->name, -1, nullptr, 0) : (u32)strlen(c->name);
        if (n > ms) ms = n;
    }
    for (RegValue* v = k->values; v; v = v->next) {
        vc++;
        u32 n = wide ? (u32)utf8_to_utf16(v->name, -1, nullptr, 0) : (u32)strlen(v->name);
        if (n > mvn) mvn = n;
        u32 bytes = reg_data_required(v, wide);
        if (bytes > mv) mv = bytes;
    }
    if (subkeys) *subkeys = sc;
    if (max_subkey) *max_subkey = ms;
    if (max_class) *max_class = 0;
    if (values) *values = vc;
    if (max_value_name) *max_value_name = mvn;
    if (max_value) *max_value = mv;
    if (cls) {
        if (wide) *(u16*)cls = 0;
        else *(char*)cls = 0;
    }
    if (cls_len) *cls_len = 0;
    return 0;
}

i32 MEW4GAPI RegQueryInfoKeyA(u32 hkey, char* cls, u32* cls_len, u32* reserved,
                            u32* subkeys, u32* max_subkey, u32* max_class, u32* values,
                            u32* max_value_name, u32* max_value, u32* sec_desc,
                            void* last_write) {
    (void)reserved; (void)sec_desc;
    if (last_write)
        memset(last_write, 0, sizeof(u64));
    return reg_query_info_key(hkey, cls, cls_len, subkeys, max_subkey, max_class,
                              values, max_value_name, max_value, false);
}

i32 MEW4GAPI RegQueryInfoKeyW(u32 hkey, u16* cls, u32* cls_len, u32* reserved,
                            u32* subkeys, u32* max_subkey, u32* max_class, u32* values,
                            u32* max_value_name, u32* max_value, u32* sec_desc,
                            void* last_write) {
    (void)reserved; (void)sec_desc;
    if (last_write)
        memset(last_write, 0, sizeof(u64));
    return reg_query_info_key(hkey, cls, cls_len, subkeys, max_subkey, max_class,
                              values, max_value_name, max_value, true);
}

i32 MEW4GAPI RegQueryValueA(u32 hkey, const char* subkey, char* data, i32* size) {
    if (!size || (data && *size < 0))
        return ERROR_INVALID_PARAMETER;
    RegistryGuard guard;
    RegKey* base = reg_resolve_key(hkey);
    if (!base)
        return ERROR_INVALID_HANDLE;
    RegKey* k = reg_walk(base, subkey, false);
    if (!k)
        return ERROR_FILE_NOT_FOUND_LOCAL;
    u32 sz = data ? (u32)*size : 0u;
    i32 rc = (i32)reg_query_value(k, "", nullptr, data, &sz, false);
    if (rc == ERROR_FILE_NOT_FOUND_LOCAL) {
        if (data && sz < 1) {
            if (size) *size = 1;
            return ERROR_MORE_DATA;
        }
        if (data)
            data[0] = 0;
        if (size)
            *size = 1;
        return 0;
    }
    if (size)
        *size = (i32)sz;
    return rc;
}

i32 MEW4GAPI RegQueryValueW(u32 hkey, const u16* subkey, u16* data, i32* size) {
    if (!size || (data && *size < 0))
        return ERROR_INVALID_PARAMETER;
    char tmp[1024] = {};
    utf16_to_utf8(subkey, -1, tmp, sizeof(tmp));
    RegistryGuard guard;
    RegKey* base = reg_resolve_key(hkey);
    if (!base)
        return ERROR_INVALID_HANDLE;
    RegKey* k = reg_walk(base, tmp, false);
    if (!k)
        return ERROR_FILE_NOT_FOUND_LOCAL;
    u32 sz = size ? (u32)*size : 0;
    i32 rc = (i32)reg_query_value(k, "", nullptr, data, &sz, true);
    if (rc == ERROR_FILE_NOT_FOUND_LOCAL) {
        if (data && sz < 2) {
            if (size) *size = 2;
            return ERROR_MORE_DATA;
        }
        if (data)
            data[0] = 0;
        if (size)
            *size = 2;
        return 0;
    }
    if (size)
        *size = (i32)sz;
    return rc;
}

i32 MEW4GAPI RegSetValueA(u32 hkey, const char* subkey, u32 type, const char* data,
                        u32 size) {
    RegistryGuard guard;
    RegKey* base = reg_resolve_key(hkey);
    if (!base)
        return ERROR_INVALID_HANDLE;
    RegKey* k = reg_walk(base, subkey, true);
    if (!k)
        return ERROR_NOT_ENOUGH_MEMORY;
    if (type == REG_SZ && data)
        size = (u32)strlen(data) + 1;
    if (is_string_type(type)) {
        if (!reg_set_string_a(k, "", type, data, size))
            return ERROR_NOT_ENOUGH_MEMORY;
    } else {
        if (!reg_set_value(k, "", type, data, size))
            return ERROR_NOT_ENOUGH_MEMORY;
    }
    return reg_save() ? 0 : ERROR_ACCESS_DENIED;
}

i32 MEW4GAPI RegSetValueW(u32 hkey, const u16* subkey, u32 type, const u8* data, u32 size) {
    char tmp[1024] = {};
    utf16_to_utf8(subkey, -1, tmp, sizeof(tmp));
    RegistryGuard guard;
    RegKey* base = reg_resolve_key(hkey);
    if (!base)
        return ERROR_INVALID_HANDLE;
    RegKey* k = reg_walk(base, tmp, true);
    if (!k)
        return ERROR_NOT_ENOUGH_MEMORY;
    if (type == REG_SZ && data) {
        const u16* w = (const u16*)data;
        u32 chars = 0;
        while (w[chars])
            chars++;
        size = (chars + 1) * 2;
    }
    if (!reg_set_value(k, "", type, data, size))
        return ERROR_NOT_ENOUGH_MEMORY;
    return reg_save() ? 0 : ERROR_ACCESS_DENIED;
}

extern u32 MEW4GAPI GetEnvironmentVariableW(const u16*, u16*, u32);

static u16* reg_expand_string(const RegValue* v, u32* result_size) {
    if ((v->size & 1) || v->size > 0x7ffffffcu) return nullptr;
    u32 units = v->size / 2;
    u16* input = (u16*)calloc((usize)units + 1, 2);
    if (!input) return nullptr;
    if (v->size) memcpy(input, v->data, v->size);
    u32 capacity = units + 1, used = 0;
    u16* output = (u16*)malloc((usize)capacity * 2);
    if (!output) { free(input); return nullptr; }
    for (u32 i = 0; i < units && input[i];) {
        u32 end = i + 1;
        if (input[i] == '%') while (end < units && input[end] && input[end] != '%') ++end;
        u16* replacement = nullptr;
        u32 length = 1, consumed = 1;
        if (input[i] == '%' && end < units && input[end] == '%' && end > i + 1) {
            input[end] = 0;
            teb_set_last_error(0);
            u32 need = GetEnvironmentVariableW(input + i + 1, nullptr, 0);
            if (need) {
                replacement = (u16*)malloc((usize)need * 2);
                if (!replacement) { free(output); free(input); return nullptr; }
                u32 got = GetEnvironmentVariableW(input + i + 1, replacement, need);
                if (got >= need || (!got && teb_get_last_error())) {
                    free(replacement); free(output); free(input); return nullptr;
                }
                length = got; consumed = end - i + 1;
            } else {
                length = end - i + 1;
                consumed = end - i + 1;
            }
            input[end] = '%';
        }
        if (length > 0x7ffffffeu - used) { free(replacement); free(output); free(input); return nullptr; }
        u32 need = used + length + 1;
        if (need > capacity) {
            u16* next = (u16*)realloc(output, (usize)need * 2);
            if (!next) { free(replacement); free(output); free(input); return nullptr; }
            output = next; capacity = need;
        }
        if (replacement) { memcpy(output + used, replacement, (usize)length * 2); free(replacement); }
        else memcpy(output + used, input + i, (usize)length * 2);
        used += length; i += consumed;
    }
    output[used] = 0;
    free(input);
    *result_size = (used + 1) * 2;
    return output;
}

static i32 reg_get_value(u32 hkey, const char* subkey, const char* value, u32 flags,
                         u32* type, void* data, u32* size, bool wide) {
    const u32 noexpand = 0x10000000u, zero = 0x20000000u;
    u32 cap = size ? *size : 0;
    i32 result = 0;
    u8* converted = nullptr;
    u16* expanded = nullptr;
    do {
        if ((data && !size) || (flags & 0x30000u) == 0x30000u) {
            result = ERROR_INVALID_PARAMETER; break;
        }
        RegKey* base = reg_resolve_key(hkey);
        if (!base) { result = ERROR_INVALID_HANDLE; break; }
        RegKey* key = subkey && *subkey ? reg_walk(base, subkey, false) : base;
        RegValue* v = key ? reg_find_value(key, value) : nullptr;
        if (!v) { result = ERROR_FILE_NOT_FOUND_LOCAL; break; }
        u32 actual_type = v->type;
        RegValue temp = *v;
        if (actual_type == REG_EXPAND_SZ && !(flags & noexpand)) {
            if (v->size & 1) { result = ERROR_INVALID_PARAMETER; break; }
            u32 expanded_size = 0;
            expanded = reg_expand_string(v, &expanded_size);
            if (!expanded) { result = ERROR_NOT_ENOUGH_MEMORY; break; }
            actual_type = REG_SZ;
            temp.type = REG_SZ; temp.data = (u8*)expanded; temp.size = expanded_size;
        }
        if (type) *type = actual_type;
        u32 mask = flags & 0xffffu;
        u32 bit = actual_type == REG_NONE ? 1 : actual_type == REG_SZ ? 2 :
                  actual_type == REG_EXPAND_SZ ? 4 : actual_type == REG_BINARY ? 8 :
                  actual_type == REG_DWORD ? 16 : actual_type == REG_MULTI_SZ ? 32 :
                  actual_type == REG_QWORD ? 64 : 0;
        if (mask && mask != 0xffffu && !(mask & bit)) { result = 1630; break; }
        u32 required = reg_data_required(&temp, wide);
        if (actual_type == REG_BINARY && (mask == 0x18 || mask == 0x48) &&
            required != (mask == 0x18 ? 4u : 8u)) { result = 13; break; }
        if (is_string_type(actual_type)) {
            if (wide && (temp.size & 1)) { result = ERROR_INVALID_PARAMETER; break; }
            u32 unit = wide ? 2 : 1;
            if (required > 0xffffffffu - 2 * unit) { result = ERROR_NOT_ENOUGH_MEMORY; break; }
            converted = (u8*)calloc((usize)required + 2 * unit, 1);
            if (!converted) { result = ERROR_NOT_ENOUGH_MEMORY; break; }
            u32 written = 0;
            if (!reg_copy_value_data(&temp, converted, required, &written, wide)) {
                result = ERROR_INVALID_PARAMETER; break;
            }
            u32 trailing = 0;
            for (u32 p = required; p >= unit && trailing < (actual_type == REG_MULTI_SZ ? 2u : 1u); p -= unit) {
                bool null_unit = converted[p - 1] == 0 && (unit == 1 || converted[p - 2] == 0);
                if (!null_unit) break;
                ++trailing;
            }
            required += ((actual_type == REG_MULTI_SZ ? 2u : 1u) - trailing) * unit;
        }
        if (size) *size = required;
        if (data && cap < required) { result = ERROR_MORE_DATA; break; }
        if (data && required) {
            if (converted) memcpy(data, converted, required);
            else memcpy(data, temp.data, required);
        }
    } while (false);
    free(converted);
    free(expanded);
    if (result && (flags & zero) && data && size) memset(data, 0, cap);
    return result;
}

i32 MEW4GAPI RegGetValueA(u32 hkey, const char* subkey, const char* value, u32 flags,
                        u32* type, void* data, u32* size) {
    RegistryGuard guard;
    return reg_get_value(hkey, subkey, value, flags, type, data, size, false);
}

i32 MEW4GAPI RegGetValueW(u32 hkey, const u16* subkey, const u16* value, u32 flags,
                        u32* type, void* data, u32* size) {
    char sk[1024] = {}, vn[1024] = {};
    if (utf16_to_utf8(subkey, -1, sk, sizeof(sk)) >= (i32)sizeof(sk) ||
        utf16_to_utf8(value, -1, vn, sizeof(vn)) >= (i32)sizeof(vn)) return ERROR_INVALID_PARAMETER;
    RegistryGuard guard;
    return reg_get_value(hkey, sk, vn, flags, type, data, size, true);
}

i32 MEW4GAPI RegFlushKey(u32 hkey) {
    RegistryGuard guard;
    if (!reg_resolve_key(hkey))
        return ERROR_INVALID_HANDLE;
    return reg_save() ? 0 : ERROR_ACCESS_DENIED;
}

i32 MEW4GAPI RegSaveKeyA(u32 hkey, const char* file, void* sa) {
    (void)hkey;
    (void)file;
    (void)sa;
    return ERROR_CALL_NOT_IMPLEMENTED;
}

i32 MEW4GAPI RegSaveKeyW(u32 hkey, const u16* file, void* sa) {
    (void)file;
    return RegSaveKeyA(hkey, nullptr, sa);
}

i32 MEW4GAPI RegLoadKeyA(u32 hkey, const char* subkey, const char* file) {
    (void)hkey;
    (void)subkey;
    (void)file;
    return ERROR_CALL_NOT_IMPLEMENTED;
}

i32 MEW4GAPI RegLoadKeyW(u32 hkey, const u16* subkey, const u16* file) {
    char sub[512], path[1024];
    sub[0] = 0;
    path[0] = 0;
    if (subkey)
        utf16_to_utf8(subkey, -1, sub, sizeof(sub));
    if (file)
        utf16_to_utf8(file, -1, path, sizeof(path));
    return RegLoadKeyA(hkey, subkey ? sub : nullptr, file ? path : nullptr);
}

i32 MEW4GAPI RegConnectRegistryA(const char* machine, u32 hkey, u32* result) {
    if (!result) return ERROR_INVALID_PARAMETER;
    *result = 0;
    if (machine && *machine && strcasecmp(machine, "\\\\MEW4G") &&
        strcasecmp(machine, "MEW4G")) return 53; // ERROR_BAD_NETPATH
    RegistryGuard guard;
    RegKey* key = reg_resolve_key(hkey);
    if (!key) return ERROR_INVALID_HANDLE;
    *result = reg_handle_for(key);
    return *result ? 0 : ERROR_NOT_ENOUGH_MEMORY;
}

i32 MEW4GAPI RegConnectRegistryW(const u16* machine, u32 hkey, u32* result) {
    char name[256];
    name[0] = 0;
    if (machine)
        utf16_to_utf8(machine, -1, name, sizeof(name));
    return RegConnectRegistryA(machine ? name : nullptr, hkey, result);
}

i32 MEW4GAPI RegNotifyChangeKeyValue(u32 hkey, BOOL watch_subtree, u32 filter, u32 event,
                                   BOOL async) {
    (void)hkey;
    (void)watch_subtree;
    (void)filter;
    (void)event;
    (void)async;
    return ERROR_CALL_NOT_IMPLEMENTED;
}

BOOL MEW4GAPI GetUserNameA(char* buf, u32* size) {
    const char* name = "user";
    u32 need = (u32)strlen(name) + 1;
    if (!size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!buf || *size < need) {
        *size = need;
        teb_set_last_error(122); // ERROR_INSUFFICIENT_BUFFER
        return FALSE_;
    }
    memcpy(buf, name, need);
    *size = need;
    return TRUE_;
}

BOOL MEW4GAPI GetUserNameW(u16* buf, u32* size) {
    const char* name = "user";
    i32 need = utf8_to_utf16(name, -1, nullptr, 0) + 1;
    if (!size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!buf || *size < (u32)need) {
        *size = (u32)need;
        teb_set_last_error(122); // ERROR_INSUFFICIENT_BUFFER
        return FALSE_;
    }
    utf8_to_utf16(name, -1, buf, (i32)*size);
    *size = (u32)need;
    return TRUE_;
}

struct LocalUniqueId {
    u32 low;
    i32 high;
};

BOOL MEW4GAPI AllocateLocallyUniqueId(LocalUniqueId* id) {
    if (!id) {
        teb_set_last_error(87 /* ERROR_INVALID_PARAMETER */);
        return FALSE_;
    }
    static volatile u32 counter;
    u32 c = __sync_add_and_fetch(&counter, 1);
    u64 v = ((u64)getpid() << 32) ^
            ((u64)time_get_tick_count64() << 16) ^ (u64)c;
    id->low = (u32)v;
    id->high = (i32)(v >> 32);
    return TRUE_;
}

// Event log sources. There is no Windows event log to write to, but reporting
// software only needs a valid handle and successful calls; failing them made
// crash reporters and online services disable themselves.
struct EventSourceObj {
    u32 magic;
    char name[128];
};

constexpr u32 kEventSourceMagic = 0x45565254; // 'EVRT'

// Serializes ReportEvent against DeregisterEventSource: handle_get returns a
// raw pointer, so without this a report can dereference the source after
// another thread freed it.
static mew4g_mutex_t g_event_source_lock = MEW4G_MUTEX_INITIALIZER;

void* MEW4GAPI RegisterEventSourceA(const char* machine, const char* source) {
    (void)machine;
    if (!source) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    EventSourceObj* es = (EventSourceObj*)calloc(1, sizeof(*es));
    if (!es) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    es->magic = kEventSourceMagic;
    strncpy(es->name, source, sizeof(es->name) - 1);
    u32 handle = handle_alloc(HANDLE_OTHER, es);
    if (!handle) {
        free(es);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    return (void*)(uptr)handle;
}

void* MEW4GAPI RegisterEventSourceW(const u16* machine, const u16* source) {
    char machine_a[256], source_a[512];
    machine_a[0] = source_a[0] = 0;
    if (machine)
        utf16_to_utf8(machine, -1, machine_a, sizeof(machine_a));
    if (source)
        utf16_to_utf8(source, -1, source_a, sizeof(source_a));
    return RegisterEventSourceA(machine ? machine_a : nullptr, source ? source_a : nullptr);
}

BOOL MEW4GAPI DeregisterEventSource(void* handle) {
    mew4g_mutex_lock(&g_event_source_lock);
    EventSourceObj* es = (EventSourceObj*)handle_get((u32)(uptr)handle, HANDLE_OTHER);
    if (!es || es->magic != kEventSourceMagic) {
        mew4g_mutex_unlock(&g_event_source_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    void* ptr = nullptr;
    bool closed = handle_close((u32)(uptr)handle, &ptr, nullptr) != 0;
    free(ptr);
    mew4g_mutex_unlock(&g_event_source_lock);
    if (!closed) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI ReportEventA(void* handle, u16 type, u16 category, u32 event_id,
                           void* user_sid, u16 num_strings, u32 data_size,
                           const char** strings, void* raw_data) {
    (void)type;
    (void)category;
    (void)user_sid;
    (void)num_strings;
    (void)data_size;
    (void)strings;
    (void)raw_data;
    char name[sizeof(EventSourceObj::name)];
    mew4g_mutex_lock(&g_event_source_lock);
    EventSourceObj* es = (EventSourceObj*)handle_get((u32)(uptr)handle, HANDLE_OTHER);
    if (!es || es->magic != kEventSourceMagic) {
        mew4g_mutex_unlock(&g_event_source_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    memcpy(name, es->name, sizeof(name));
    mew4g_mutex_unlock(&g_event_source_lock);
    LOG_DEBUG("advapi32: ReportEvent source=%s type=%u id=%u", name, type, event_id);
    return TRUE_;
}

BOOL MEW4GAPI ReportEventW(void* handle, u16 type, u16 category, u32 event_id,
                           void* user_sid, u16 num_strings, u32 data_size,
                           const u16** strings, void* raw_data) {
    (void)num_strings;
    (void)strings;
    return ReportEventA(handle, type, category, event_id, user_sid, 0, data_size,
                        nullptr, raw_data);
}

// User profile and credentials are host state that mew4g does not model; the
// call still runs the normal CreateProcess path so games that use it either
// start or see the same failure their regular spawn call would report.
BOOL MEW4GAPI CreateProcessWithLogonW(const u16* user, const u16* domain,
                                      const u16* password, u32 logon_flags,
                                      const u16* app, u16* cmdline, u32 create_flags,
                                      void* env, const u16* cwd,
                                      const STARTUPINFOW* si, void* pi) {
    (void)user;
    (void)domain;
    (void)password;
    (void)logon_flags;
    (void)app;
    (void)cmdline;
    (void)create_flags;
    (void)env;
    (void)cwd;
    (void)si;
    if (pi)
        memset(pi, 0, 16);
    // Logon sessions and alternate credentials require a Windows token model
    // the runtime does not provide; no child process can be started here.
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE_;
}

// IsTextUnicode heuristic from the documented Windows behaviour: inspect up to
// the requested length for NUL bytes and non-ASCII characters, let the caller's
// flags select which tests to run, and report the tests that passed.
BOOL MEW4GAPI IsTextUnicode(const void* buffer, i32 length, i32* flags) {
    constexpr i32 IS_TEXT_UNICODE_ASCII16_ = 0x0001;
    constexpr i32 IS_TEXT_UNICODE_STATISTICS_ = 0x0002;
    constexpr i32 IS_TEXT_UNICODE_CONTROLS_ = 0x0004;
    constexpr i32 IS_TEXT_UNICODE_SIGNATURE_ = 0x0008;
    constexpr i32 IS_TEXT_UNICODE_UNICODE_MASK_ = 0x000F;
    constexpr i32 IS_TEXT_UNICODE_REVERSE_ASCII16_ = 0x0010;
    constexpr i32 IS_TEXT_UNICODE_REVERSE_STATISTICS_ = 0x0020;
    constexpr i32 IS_TEXT_UNICODE_REVERSE_CONTROLS_ = 0x0040;
    constexpr i32 IS_TEXT_UNICODE_REVERSE_SIGNATURE_ = 0x0080;
    constexpr i32 IS_TEXT_UNICODE_REVERSE_MASK_ = 0x00F0;
    constexpr i32 IS_TEXT_UNICODE_ILLEGAL_CHARS_ = 0x0100;
    constexpr i32 IS_TEXT_UNICODE_ODD_LENGTH_ = 0x0200;
    constexpr i32 IS_TEXT_UNICODE_NULL_BYTES_ = 0x1000;
    if (!buffer || length <= 0) {
        if (flags)
            *flags = 0;
        return FALSE_;
    }
    i32 mask = (flags && *flags) ? *flags : 0xFFFF;
    i32 result = 0;
    const u8* p = (const u8*)buffer;
    if (length & 1)
        result |= IS_TEXT_UNICODE_ODD_LENGTH_;
    if (length >= 2) {
        if (p[0] == 0xff && p[1] == 0xfe)
            result |= IS_TEXT_UNICODE_SIGNATURE_;
        if (p[0] == 0xfe && p[1] == 0xff)
            result |= IS_TEXT_UNICODE_REVERSE_SIGNATURE_;
    }
    i32 units = length / 2;
    i32 le_ascii = 0, be_ascii = 0;
    i32 high_zero = 0, low_zero = 0;
    i32 le_ctrl = 0, be_ctrl = 0;
    bool has_null = false, has_illegal = false;
    for (i32 i = 0; i + 1 < length; i += 2) {
        u8 lo = p[i], hi = p[i + 1];
        if (lo == 0 || hi == 0)
            has_null = true;
        if (hi == 0)
            high_zero++;
        if (lo == 0)
            low_zero++;
        if (lo != 0 && lo < 0x80 && hi == 0)
            le_ascii++;
        if (lo == 0 && hi != 0 && hi < 0x80)
            be_ascii++;
        u16 ch = (u16)lo | ((u16)hi << 8);
        u16 rch = (u16)hi | ((u16)lo << 8);
        if (ch == 0x0008 || ch == 0x0009 || ch == 0x000A || ch == 0x000D ||
            ch == 0x0020 || ch == 0x3000)
            le_ctrl++;
        if (rch == 0x0008 || rch == 0x0009 || rch == 0x000A || rch == 0x000D ||
            rch == 0x0020 || rch == 0x3000)
            be_ctrl++;
        if (ch == 0xFFFF || ch == 0xFFFE || ch == 0x2028 || ch == 0x2029)
            has_illegal = true;
    }
    if (units > 0 && le_ascii == units)
        result |= IS_TEXT_UNICODE_ASCII16_;
    if (units > 0 && be_ascii == units)
        result |= IS_TEXT_UNICODE_REVERSE_ASCII16_;
    if (units >= 2) {
        if (high_zero * 3 >= units * 2 && low_zero * 3 < units)
            result |= IS_TEXT_UNICODE_STATISTICS_;
        if (low_zero * 3 >= units * 2 && high_zero * 3 < units)
            result |= IS_TEXT_UNICODE_REVERSE_STATISTICS_;
    }
    if (le_ctrl > 0 && high_zero > low_zero)
        result |= IS_TEXT_UNICODE_CONTROLS_;
    if (be_ctrl > 0 && low_zero > high_zero)
        result |= IS_TEXT_UNICODE_REVERSE_CONTROLS_;
    if (has_null)
        result |= IS_TEXT_UNICODE_NULL_BYTES_;
    if (has_illegal)
        result |= IS_TEXT_UNICODE_ILLEGAL_CHARS_;
    result &= mask;
    if (flags)
        *flags = result;
    if (result & (IS_TEXT_UNICODE_ODD_LENGTH_ | IS_TEXT_UNICODE_ILLEGAL_CHARS_))
        return FALSE_;
    return (result & (IS_TEXT_UNICODE_UNICODE_MASK_ | IS_TEXT_UNICODE_REVERSE_MASK_)) != 0
               ? TRUE_
               : FALSE_;
}

} // extern "C"

static const ModuleExport g_advapi_exports[] = {
    {"AllocateLocallyUniqueId", 0, (void*)(uptr)&AllocateLocallyUniqueId, nullptr},
    {"RegOpenKeyExA", 0, (void*)(uptr)&RegOpenKeyExA, nullptr},
    {"RegOpenKeyExW", 0, (void*)(uptr)&RegOpenKeyExW, nullptr},
    {"RegOpenKeyA", 0, (void*)(uptr)&RegOpenKeyA, nullptr},
    {"RegOpenKeyW", 0, (void*)(uptr)&RegOpenKeyW, nullptr},
    {"RegCreateKeyExA", 0, (void*)(uptr)&RegCreateKeyExA, nullptr},
    {"RegCreateKeyExW", 0, (void*)(uptr)&RegCreateKeyExW, nullptr},
    {"RegCreateKeyA", 0, (void*)(uptr)&RegCreateKeyA, nullptr},
    {"RegCreateKeyW", 0, (void*)(uptr)&RegCreateKeyW, nullptr},
    {"RegCloseKey", 0, (void*)(uptr)&RegCloseKey, nullptr},
    {"RegSetValueExA", 0, (void*)(uptr)&RegSetValueExA, nullptr},
    {"RegSetValueExW", 0, (void*)(uptr)&RegSetValueExW, nullptr},
    {"RegQueryValueExA", 0, (void*)(uptr)&RegQueryValueExA, nullptr},
    {"RegQueryValueExW", 0, (void*)(uptr)&RegQueryValueExW, nullptr},
    {"RegDeleteValueA", 0, (void*)(uptr)&RegDeleteValueA, nullptr},
    {"RegDeleteValueW", 0, (void*)(uptr)&RegDeleteValueW, nullptr},
    {"RegDeleteKeyA", 0, (void*)(uptr)&RegDeleteKeyA, nullptr},
    {"RegDeleteKeyW", 0, (void*)(uptr)&RegDeleteKeyW, nullptr},
    {"RegDeleteKeyExA", 0, (void*)(uptr)&RegDeleteKeyExA, nullptr},
    {"RegDeleteKeyExW", 0, (void*)(uptr)&RegDeleteKeyExW, nullptr},
    {"RegEnumKeyExA", 0, (void*)(uptr)&RegEnumKeyExA, nullptr},
    {"RegEnumKeyExW", 0, (void*)(uptr)&RegEnumKeyExW, nullptr},
    {"RegEnumKeyA", 0, (void*)(uptr)&RegEnumKeyA, nullptr},
    {"RegEnumKeyW", 0, (void*)(uptr)&RegEnumKeyW, nullptr},
    {"RegEnumValueA", 0, (void*)(uptr)&RegEnumValueA, nullptr},
    {"RegEnumValueW", 0, (void*)(uptr)&RegEnumValueW, nullptr},
    {"RegQueryInfoKeyA", 0, (void*)(uptr)&RegQueryInfoKeyA, nullptr},
    {"RegQueryInfoKeyW", 0, (void*)(uptr)&RegQueryInfoKeyW, nullptr},
    {"RegQueryValueA", 0, (void*)(uptr)&RegQueryValueA, nullptr},
    {"RegQueryValueW", 0, (void*)(uptr)&RegQueryValueW, nullptr},
    {"RegSetValueA", 0, (void*)(uptr)&RegSetValueA, nullptr},
    {"RegSetValueW", 0, (void*)(uptr)&RegSetValueW, nullptr},
    {"RegGetValueA", 0, (void*)(uptr)&RegGetValueA, nullptr},
    {"RegGetValueW", 0, (void*)(uptr)&RegGetValueW, nullptr},
    {"RegFlushKey", 0, (void*)(uptr)&RegFlushKey, nullptr},
    {"RegSaveKeyA", 0, (void*)(uptr)&RegSaveKeyA, nullptr},
    {"RegSaveKeyW", 0, (void*)(uptr)&RegSaveKeyW, nullptr},
    {"RegLoadKeyA", 0, (void*)(uptr)&RegLoadKeyA, nullptr},
    {"RegLoadKeyW", 0, (void*)(uptr)&RegLoadKeyW, nullptr},
    {"RegConnectRegistryA", 0, (void*)(uptr)&RegConnectRegistryA, nullptr},
    {"RegConnectRegistryW", 0, (void*)(uptr)&RegConnectRegistryW, nullptr},
    {"RegNotifyChangeKeyValue", 0, (void*)(uptr)&RegNotifyChangeKeyValue, nullptr},
    {"GetUserNameA", 0, (void*)(uptr)&GetUserNameA, nullptr},
    {"GetUserNameW", 0, (void*)(uptr)&GetUserNameW, nullptr},
    {"RegisterEventSourceA", 0, (void*)(uptr)&RegisterEventSourceA, nullptr},
    {"RegisterEventSourceW", 0, (void*)(uptr)&RegisterEventSourceW, nullptr},
    {"DeregisterEventSource", 0, (void*)(uptr)&DeregisterEventSource, nullptr},
    {"ReportEventA", 0, (void*)(uptr)&ReportEventA, nullptr},
    {"ReportEventW", 0, (void*)(uptr)&ReportEventW, nullptr},
    {"CreateProcessWithLogonW", 0, (void*)(uptr)&CreateProcessWithLogonW, nullptr},
    {"IsTextUnicode", 0, (void*)(uptr)&IsTextUnicode, nullptr},
};

bool advapi32_duplicate_registry_handle(u32 hkey, u32* result) {
    RegistryGuard guard;
    RegKey* k = reg_resolve_key(hkey);
    if (!k || !result)
        return false;
    *result = reg_handle_for(k);
    return *result != 0;
}

void advapi32_reload_registry(void) {
    // The guard covers the load, the static writes, and the save, so the file
    // always reflects the tree and is never rewritten by two threads at once.
    RegistryGuard guard;
    bool readable = reg_load();
    reg_apply_static();
    if (!readable) {
        LOG_WARN("advapi32: leaving the unreadable registry in place");
        return;
    }
    // advapi32_init() runs before the VFS knows the prefix, so its save had no
    // destination. This is the first point where the tree (seeded defaults,
    // loaded file, static values) can be persisted: create registry.yaml if it
    // does not exist yet, otherwise write back the applied static values.
    if (!reg_save())
        LOG_WARN("advapi32: failed to write the prefix registry");
}

void advapi32_init(void) {
    RegistryGuard guard;
    for (u32 i = 0; i < 8; i++)
        g_registry_roots[i] = nullptr;
    g_registry_roots[0] = reg_new_key(nullptr, "HKEY_CLASSES_ROOT");
    g_registry_roots[1] = reg_new_key(nullptr, "HKEY_CURRENT_USER");
    g_registry_roots[2] = reg_new_key(nullptr, "HKEY_LOCAL_MACHINE");
    g_registry_roots[3] = reg_new_key(nullptr, "HKEY_USERS");
    g_registry_roots[4] = reg_new_key(nullptr, "HKEY_CURRENT_CONFIG");

    for (u32 i = 0; i < 5; i++) {
        if (!g_registry_roots[i]) {
            LOG_ERROR("advapi32: unable to allocate registry roots");
            return;
        }
    }
    reg_load();
    if (!g_registry_roots[2]->first_child) {
        reg_seed();
        reg_save();
    }
    reg_apply_static();

    Module* m = module_find("advapi32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_advapi_exports); i++) {
        if (module_set_export_fn(m, g_advapi_exports[i].name, g_advapi_exports[i].fn) ||
            module_add_export(m, g_advapi_exports[i].name, g_advapi_exports[i].fn))
            installed++;
    }
    LOG_DEBUG("advapi32: installed %u registry exports", installed);
}

void advapi32_shutdown(void) {
    RegistryGuard guard;
    reg_save();
}
