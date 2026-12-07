#include "win32/guest_env.h"
#include "core/strings.h"
#include "core/sync.h"

#include <strings.h>

namespace {

constexpr u32 kMaxEntries = 128;
constexpr u32 kMaxName = 256;
constexpr u32 kMaxValue = 1024;

struct Entry {
    char name[kMaxName];
    char value[kMaxValue];
};

Entry g_entries[kMaxEntries] = {
    {"OS", "Windows_NT"},
    {"NUMBER_OF_PROCESSORS", "1"},
    {"PROCESSOR_ARCHITECTURE", "x86"},
    {"TEMP", "C:\\users\\user\\Temp"},
    {"TMP", "C:\\users\\user\\Temp"},
    {"USERPROFILE", "C:\\users\\user"},
    {"APPDATA", "C:\\users\\user\\AppData\\Roaming"},
    {"LOCALAPPDATA", "C:\\users\\user\\AppData\\Local"},
    {"PROGRAMFILES", "C:\\Program Files"},
    {"PROGRAMFILES(X86)", "C:\\Program Files"},
    {"COMMONPROGRAMFILES", "C:\\Program Files\\Common Files"},
    {"SYSTEMROOT", "C:\\Windows"},
    {"WINDIR", "C:\\Windows"},
    {"PATH", "C:\\Windows\\System32;C:\\Windows"},
    {"USERNAME", "user"},
    {"COMPUTERNAME", "MEW4G"},
};
u32 g_count = 16;
mew4g_mutex_t g_lock = MEW4G_MUTEX_INITIALIZER;

u32 find_entry(const char* name) {
    for (u32 i = 0; i < g_count; i++)
        if (!strcasecmp(g_entries[i].name, name))
            return i;
    return kMaxEntries;
}

} // namespace

GuestEnvSetResult guest_env_set(const char* name, const char* value) {
    if (!name || !*name || strchr(name, '=') || strlen(name) >= kMaxName ||
        (value && strlen(value) >= kMaxValue))
        return GuestEnvSetResult::Invalid;
    mew4g_mutex_lock(&g_lock);
    u32 idx = find_entry(name);
    if (value) {
        if (idx == kMaxEntries) {
            if (g_count < kMaxEntries)
                idx = g_count++;
            else {
                mew4g_mutex_unlock(&g_lock);
                return GuestEnvSetResult::Invalid;
            }
        }
        snprintf(g_entries[idx].name, kMaxName, "%s", name);
        snprintf(g_entries[idx].value, kMaxValue, "%s", value);
    } else if (idx != kMaxEntries) {
        for (u32 i = idx + 1; i < g_count; i++)
            g_entries[i - 1] = g_entries[i];
        g_count--;
        g_entries[g_count] = Entry{};
    } else {
        mew4g_mutex_unlock(&g_lock);
        return GuestEnvSetResult::NotFound;
    }
    mew4g_mutex_unlock(&g_lock);
    return GuestEnvSetResult::Ok;
}

const char* guest_env_get(const char* name) {
    if (!name || !*name)
        return nullptr;
    static thread_local char tls_value[kMaxValue];
    mew4g_mutex_lock(&g_lock);
    u32 idx = find_entry(name);
    bool found = idx != kMaxEntries;
    if (found)
        memcpy(tls_value, g_entries[idx].value, sizeof(tls_value));
    mew4g_mutex_unlock(&g_lock);
    return found ? tls_value : nullptr;
}

char* guest_env_snapshot(void) {
    mew4g_mutex_lock(&g_lock);
    usize size = 2;
    for (u32 i = 0; i < g_count; ++i)
        size += strlen(g_entries[i].name) + strlen(g_entries[i].value) + 2;
    char* block = (char*)calloc(1, size);
    if (block) {
        char* p = block;
        for (u32 i = 0; i < g_count; ++i) {
            usize n = strlen(g_entries[i].name);
            memcpy(p, g_entries[i].name, n); p += n;
            *p++ = '=';
            n = strlen(g_entries[i].value);
            memcpy(p, g_entries[i].value, n); p += n;
            *p++ = 0;
        }
    }
    mew4g_mutex_unlock(&g_lock);
    return block;
}

const u16* guest_env_get_w(const u16* name) {
    if (!name)
        return nullptr;
    char narrow[kMaxName];
    if (utf16_to_utf8(name, -1, narrow, sizeof(narrow)) < 0)
        return nullptr;
    const char* value = guest_env_get(narrow);
    if (!value)
        return nullptr;
    static thread_local u16 wide[kMaxValue];
    if (utf8_to_utf16(value, -1, wide, (i32)(sizeof(wide) / sizeof(wide[0]))) < 0)
        return nullptr;
    return wide;
}
