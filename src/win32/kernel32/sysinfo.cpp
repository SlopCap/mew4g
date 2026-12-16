#include "win32/kernel32/sysinfo.h"
#include "win32/guest_env.h"
#include "win32/win32.h"
#include "core/handles.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/teb.h"
#include "module/module.h"
#include "vfs/vfs.h"

#include <ctype.h>
#include <cpuid.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>

extern "C" u32 MEW4GAPI GetWindowsDirectoryA(char* buf, u32 size);
extern "C" u32 MEW4GAPI GetSystemDirectoryA(char* buf, u32 size);
extern "C" u32 MEW4GAPI GetWindowsDirectoryW(u16* buf, u32 size);
extern "C" u32 MEW4GAPI GetSystemDirectoryW(u16* buf, u32 size);
extern "C" u32 MEW4GAPI GetTempPathA(u32 size, char* buf);
extern "C" u32 MEW4GAPI GetEnvironmentVariableA(const char* name, char* buf, u32 size);
extern "C" void MEW4GAPI RaiseException(u32 code, u32 flags, u32 nargs, const u32* args);
extern "C" void MEW4GAPI GetSystemInfo(SYSTEM_INFO* si);
extern "C" BOOL MEW4GAPI IsValidCodePage(u32 codepage);

extern "C" {

static u32 resolve_codepage(u32 cp) {
    if (cp == 0 || cp == 3)
        return 1252;
    if (cp == 1)
        return 437;
    return cp;
}

static void fill_cp_charset(u32 cp, u32* max_char_size, u8 lead_byte[12]) {
    u32 rcp = resolve_codepage(cp);
    memset(lead_byte, 0, 12);
    switch (rcp) {
    case 65001:
        *max_char_size = 4;
        break;
    case 932: // Shift-JIS
        *max_char_size = 2;
        lead_byte[0] = 0x81;
        lead_byte[1] = 0x9f;
        lead_byte[2] = 0xe0;
        lead_byte[3] = 0xfc;
        break;
    case 936: // GBK
    case 949: // Korean
    case 950: // Big5
        *max_char_size = 2;
        lead_byte[0] = 0x81;
        lead_byte[1] = 0xfe;
        break;
    default:
        *max_char_size = 1;
        break;
    }
}

BOOL MEW4GAPI GetCPInfo(u32 codepage, CPINFO* info) {
    if (!info) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    memset(info, 0, sizeof(*info));
    fill_cp_charset(codepage, &info->MaxCharSize, info->LeadByte);
    info->DefaultChar[0] = '?';
    info->DefaultChar[1] = 0;
    return TRUE_;
}

BOOL MEW4GAPI GetCPInfoExA(u32 codepage, u32 flags, CPINFOEXA* info) {
    if (!info || flags) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    memset(info, 0, sizeof(*info));
    fill_cp_charset(codepage, &info->MaxCharSize, info->LeadByte);
    info->DefaultChar[0] = '?';
    info->DefaultChar[1] = 0;
    info->UnicodeDefaultChar = '?';
    info->CodePage = resolve_codepage(codepage);
    const char* name =
        info->CodePage == 65001 ? "Unicode (UTF-8)" :
        info->CodePage == 437 ? "OEM United States" :
        info->CodePage == 1250 ? "Central European (Windows)" :
        info->CodePage == 1251 ? "Cyrillic (Windows)" :
        info->CodePage == 1256 ? "Arabic (Windows)" : "Windows-1252";
    strncpy(info->CodePageName, name, sizeof(info->CodePageName) - 1);
    return TRUE_;
}

BOOL MEW4GAPI GetCPInfoExW(u32 codepage, u32 flags, CPINFOEXW* info) {
    if (!info) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    CPINFOEXA a;
    if (!GetCPInfoExA(codepage, flags, &a))
        return FALSE_;
    info->MaxCharSize = a.MaxCharSize;
    memcpy(info->DefaultChar, a.DefaultChar, 2);
    memcpy(info->LeadByte, a.LeadByte, 12);
    info->UnicodeDefaultChar = a.UnicodeDefaultChar;
    info->CodePage = a.CodePage;
    utf8_to_utf16(a.CodePageName, -1, info->CodePageName, 260);
    return TRUE_;
}

u32 MEW4GAPI GetACP(void) {
    return 1252;
}

u32 MEW4GAPI GetOEMCP(void) {
    return 437;
}

static u32 g_console_input_cp = 437;
static u32 g_console_output_cp = 437;

u32 MEW4GAPI GetConsoleCP(void) {
    return __atomic_load_n(&g_console_input_cp, __ATOMIC_RELAXED);
}

u32 MEW4GAPI GetConsoleOutputCP(void) {
    return __atomic_load_n(&g_console_output_cp, __ATOMIC_RELAXED);
}

static BOOL set_console_cp(u32* setting, u32 cp) {
    if (!cp || !IsValidCodePage(cp)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    __atomic_store_n(setting, cp, __ATOMIC_RELAXED);
    return TRUE_;
}

BOOL MEW4GAPI SetConsoleCP(u32 cp) {
    return set_console_cp(&g_console_input_cp, cp);
}

BOOL MEW4GAPI SetConsoleOutputCP(u32 cp) {
    return set_console_cp(&g_console_output_cp, cp);
}

void MEW4GAPI GetStartupInfoA(STARTUPINFOA* si) {
    if (!si)
        return;
    memset(si, 0, sizeof(*si));
    si->cb = sizeof(*si);
    si->wShowWindow = 1; // SW_SHOWNORMAL
}

void MEW4GAPI GetStartupInfoW(STARTUPINFOW* si) {
    if (!si)
        return;
    memset(si, 0, sizeof(*si));
    si->cb = sizeof(*si);
    si->wShowWindow = 1;
}

BOOL MEW4GAPI GetVersionExA(OSVERSIONINFOA* vi) {
    if (!vi) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (vi->dwOSVersionInfoSize != sizeof(OSVERSIONINFOA) &&
        vi->dwOSVersionInfoSize != sizeof(OSVERSIONINFOEXA)) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    u32 size = vi->dwOSVersionInfoSize;
    memset(vi, 0, size);
    if (size == sizeof(OSVERSIONINFOEXA))
        ((OSVERSIONINFOEXA*)vi)->wProductType = 1; // VER_NT_WORKSTATION
    vi->dwOSVersionInfoSize = size;
    vi->dwMajorVersion = 10;
    vi->dwMinorVersion = 0;
    vi->dwBuildNumber = 19045;
    vi->dwPlatformId = VER_PLATFORM_WIN32_NT;
    vi->szCSDVersion[0] = 0;
    return TRUE_;
}

BOOL MEW4GAPI GetVersionExW(OSVERSIONINFOW* vi) {
    if (!vi) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (vi->dwOSVersionInfoSize != sizeof(OSVERSIONINFOW) &&
        vi->dwOSVersionInfoSize != sizeof(OSVERSIONINFOEXW)) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    u32 size = vi->dwOSVersionInfoSize;
    memset(vi, 0, size);
    if (size == sizeof(OSVERSIONINFOEXW))
        ((OSVERSIONINFOEXW*)vi)->wProductType = 1; // VER_NT_WORKSTATION
    vi->dwOSVersionInfoSize = size;
    vi->dwMajorVersion = 10;
    vi->dwMinorVersion = 0;
    vi->dwBuildNumber = 19045;
    vi->dwPlatformId = VER_PLATFORM_WIN32_NT;
    vi->szCSDVersion[0] = 0;
    return TRUE_;
}

u32 MEW4GAPI GetVersion(void) {
    return (19045u << 16) | 10u; // Windows 10.0, build 19045
}

BOOL MEW4GAPI GetComputerNameA(char* buf, u32* size) {
    const char* name = "MEW4G";
    u32 need = (u32)strlen(name) + 1;
    if (!size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!buf || *size < need) {
        *size = need;
        teb_set_last_error(111); // ERROR_BUFFER_OVERFLOW
        return FALSE_;
    }
    memcpy(buf, name, need);
    *size = need - 1;
    return TRUE_;
}

BOOL MEW4GAPI GetComputerNameW(u16* buf, u32* size) {
    i32 need = utf8_to_utf16("MEW4G", -1, nullptr, 0) + 1;
    if (!size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!buf || *size < (u32)need) {
        *size = (u32)need;
        teb_set_last_error(111); // ERROR_BUFFER_OVERFLOW
        return FALSE_;
    }
    utf8_to_utf16("MEW4G", -1, buf, (i32)*size);
    *size = (u32)need - 1;
    return TRUE_;
}

BOOL MEW4GAPI GetVolumeInformationA(const char* root, char* volume, u32 volume_size,
                                  u32* serial, u32* max_component, u32* flags,
                                  char* fs, u32 fs_size) {
    // Only mounted volumes have information. Reporting a fixed C: volume for
    // Z:\ (or a path that does not exist) made drive-availability probes lie.
    char host[1024];
    struct stat st;
    if (!root)
        root = "."; // NULL selects the volume containing the current directory
    if (!*root) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!vfs_resolve(root, host, sizeof(host), false) || stat(host, &st) != 0 ||
        !S_ISDIR(st.st_mode)) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return FALSE_;
    }
    if (volume && volume_size) {
        const char* v = "mew4g";
        u32 n = (u32)strlen(v);
        if (n >= volume_size)
            n = volume_size - 1;
        memcpy(volume, v, n);
        volume[n] = 0;
    }
    if (serial) *serial = VOLUME_SERIAL_NUMBER;
    if (max_component) *max_component = 255;
    if (flags) *flags = 0;
    if (fs && fs_size) {
        const char* f = "NTFS";
        u32 n = (u32)strlen(f);
        if (n >= fs_size)
            n = fs_size - 1;
        memcpy(fs, f, n);
        fs[n] = 0;
    }
    return TRUE_;
}

BOOL MEW4GAPI GetVolumeInformationW(const u16* root, u16* volume, u32 volume_size,
                                  u32* serial, u32* max_component, u32* flags,
                                  u16* fs, u32 fs_size) {
    char host[1024];
    if (root && utf16_to_utf8(root, -1, host, sizeof(host)) >= (i32)sizeof(host)) {
        teb_set_last_error(206); // ERROR_FILENAME_EXCED_RANGE
        return FALSE_;
    }
    char v[64], f[64];
    BOOL r = GetVolumeInformationA(root ? host : nullptr, v, sizeof(v), serial, max_component, flags, f,
                                   sizeof(f));
    if (!r)
        return FALSE_;
    if (volume && volume_size)
        utf8_to_utf16(v, -1, volume, (i32)volume_size);
    if (fs && fs_size)
        utf8_to_utf16(f, -1, fs, (i32)fs_size);
    return TRUE_;
}

u32 MEW4GAPI GetDriveTypeA(const char* root) {
    if (!root) {
        const char* cwd = vfs_cwd();
        return cwd && toupper((u8)cwd[0]) == 'C' && cwd[1] == ':'
                   ? DRIVE_FIXED : DRIVE_NO_ROOT_DIR;
    }
    return (root[0] == 'C' || root[0] == 'c') && root[1] == ':' &&
           (root[2] == '\\' || root[2] == '/') && root[3] == 0 ? DRIVE_FIXED : DRIVE_NO_ROOT_DIR;
}

u32 MEW4GAPI GetDriveTypeW(const u16* root) {
    if (!root) return GetDriveTypeA(nullptr);
    return (root[0] == 'C' || root[0] == 'c') && root[1] == ':' &&
           (root[2] == '\\' || root[2] == '/') && root[3] == 0 ? DRIVE_FIXED : DRIVE_NO_ROOT_DIR;
}

u32 MEW4GAPI GetLogicalDrives(void) {
    return 0x4; // C:
}

u32 MEW4GAPI GetLogicalDriveStringsA(u32 size, char* buffer) {
    const char* drives = "C:\\\0";
    u32 need = 5;
    if (buffer && size >= need)
        memcpy(buffer, drives, need);
    return size >= need && buffer ? need - 1 : need;
}

u32 MEW4GAPI GetLogicalDriveStringsW(u32 size, u16* buffer) {
    if (buffer && size >= 5) {
        buffer[0] = 'C';
        buffer[1] = ':';
        buffer[2] = '\\';
        buffer[3] = 0;
        buffer[4] = 0;
    }
    return size >= 5 && buffer ? 4 : 5;
}

u32 MEW4GAPI GetTempPathW(u32 size, u16* buf) {
    if (size && !buf) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    char tmp[1024];
    u32 n = GetTempPathA(sizeof(tmp), tmp);
    i32 need = utf8_to_utf16(tmp, (i32)n, nullptr, 0);
    if (size <= (u32)need || !buf) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return (u32)need + 1;
    }
    utf8_to_utf16(tmp, -1, buf, (i32)size);
    return (u32)need;
}

u32 MEW4GAPI GetTempPath2A(u32 size, char* buf) {
    return GetTempPathA(size, buf);
}

u32 MEW4GAPI GetTempPath2W(u32 size, u16* buf) {
    return GetTempPathW(size, buf);
}

u32 MEW4GAPI GetEnvironmentVariableW(const u16* name, u16* buf, u32 size) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    char n[256], value[1024];
    if (utf16_to_utf8(name, -1, n, sizeof(n)) >= (i32)sizeof(n)) {
        teb_set_last_error(203 /* ERROR_ENVVAR_NOT_FOUND */);
        return 0;
    }
    value[0] = 0;
    u32 previous_error = teb_get_last_error();
    teb_set_last_error(0);
    u32 need_a = GetEnvironmentVariableA(n, value, sizeof(value));
    if (need_a == 0 && teb_get_last_error() != 0)
        return 0;
    if (need_a) teb_set_last_error(previous_error);
    i32 need = utf8_to_utf16(value, -1, nullptr, 0);
    if (size <= (u32)need || !buf) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return (u32)need + 1;
    }
    utf8_to_utf16(value, -1, buf, (i32)size);
    if (need)
        teb_set_last_error(previous_error);
    return (u32)need;
}

BOOL MEW4GAPI SetEnvironmentVariableA(const char* name, const char* value) {
    // Keep the value in the guest's dummy environment, never the host's.
    GuestEnvSetResult result = guest_env_set(name, value);
    if (result == GuestEnvSetResult::NotFound) {
        teb_set_last_error(203); // ERROR_ENVVAR_NOT_FOUND
        return FALSE_;
    }
    if (result != GuestEnvSetResult::Ok) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI SetEnvironmentVariableW(const u16* name, const u16* value) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    char n[256], v[1024];
    i32 name_len = utf16_to_utf8(name, -1, n, sizeof(n));
    i32 value_len = value ? utf16_to_utf8(value, -1, v, sizeof(v)) : 0;
    if (name_len < 0 || name_len >= (i32)sizeof(n) || value_len < 0 || value_len >= (i32)sizeof(v)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    return SetEnvironmentVariableA(n, value ? v : nullptr);
}

u32 MEW4GAPI ExpandEnvironmentStringsA(const char* src, char* dst, u32 size) {
    if (!src) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    u64 used = 0;
    for (usize i = 0; src[i];) {
        const char* piece = src + i;
        usize length = 1, consumed = 1;
        char value[1024];
        if (src[i] == '%') {
            const char* end = strchr(src + i + 1, '%');
            if (end && end > src + i + 1) {
                usize n = (usize)(end - (src + i + 1));
                // The guest environment accepts names of at most 255 bytes.
                bool resolved = false;
                if (n < 256) {
                    char name[256];
                    memcpy(name, src + i + 1, n);
                    name[n] = 0;
                    teb_set_last_error(0);
                    u32 vn = GetEnvironmentVariableA(name, value, sizeof(value));
                    if ((vn > 0 && vn < sizeof(value)) || (vn == 0 && !teb_get_last_error())) {
                        piece = value;
                        length = vn;
                        resolved = true;
                    }
                }
                if (!resolved) {
                    // An undefined variable stays verbatim, and scanning resumes
                    // after the closing '%' so the text inside cannot pair with a
                    // later '%' and expand a variable the input never named.
                    length = (usize)(end - (src + i)) + 1;
                }
                consumed = (usize)(end - (src + i)) + 1;
            }
        }
        if (used + length >= 0xffffffffu) {
            teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
            return 0;
        }
        if (dst && size && used < size - 1) {
            usize available = (usize)(size - 1 - used);
            memcpy(dst + (usize)used, piece, length < available ? length : available);
        }
        used += length;
        i += consumed;
    }
    if (dst && size)
        dst[used < size ? (usize)used : size - 1] = 0;
    return (u32)used + 1;
}

u32 MEW4GAPI ExpandEnvironmentStringsW(const u16* src, u16* dst, u32 size) {
    if (!src) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    i32 input_length = utf16_to_utf8(src, -1, nullptr, 0);
    if (input_length < 0 || input_length == 0x7fffffff) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    char* input = (char*)malloc((usize)input_length + 1);
    if (!input) { teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return 0; }
    utf16_to_utf8(src, -1, input, input_length + 1);
    u32 capacity = ExpandEnvironmentStringsA(input, nullptr, 0);
    char* expanded = nullptr;
    while (capacity && capacity <= 0x7fffffffu) {
        char* next = (char*)realloc(expanded, capacity);
        if (!next) break;
        expanded = next;
        u32 required = ExpandEnvironmentStringsA(input, expanded, capacity);
        if (!required) { capacity = 0; break; }
        if (required <= capacity) {
            i32 length = utf8_to_utf16(expanded, -1, nullptr, 0);
            if (dst && size)
                utf8_to_utf16(expanded, -1, dst, size > 0x7fffffffu ? 0x7fffffff : (i32)size);
            free(expanded);
            free(input);
            return (u32)length + 1;
        }
        capacity = required;
    }
    free(expanded);
    free(input);
    teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return 0;
}

void MEW4GAPI OutputDebugStringA(const char* s) {
    if (s)
        LOG_INFO("OutputDebugString: %s", s);
}

void MEW4GAPI OutputDebugStringW(const u16* s) {
    char tmp[1024];
    utf16_to_utf8(s, -1, tmp, sizeof(tmp));
    OutputDebugStringA(tmp);
}

BOOL MEW4GAPI IsDebuggerPresent(void) {
    return FALSE_;
}

BOOL MEW4GAPI CheckRemoteDebuggerPresent(u32 process, BOOL* present) {
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!present) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    *present = FALSE_;
    return TRUE_;
}

void MEW4GAPI DebugBreak(void) {
    RaiseException(0x80000003u, 0, 0, nullptr);
}

BOOL MEW4GAPI IsProcessorFeaturePresent(u32 feature) {
    // Only advertise instructions the x86 host and runtime can actually use.
    u32 a = 0, b = 0, c = 0, d = 0;
    if (!__get_cpuid(1, &a, &b, &c, &d)) return FALSE_;
    switch (feature) {
    case 2: return (d & (1u << 8)) != 0;  // CMPXCHG8B
    case 3: return (d & (1u << 23)) != 0; // MMX
    case 6: return (d & (1u << 25)) != 0; // SSE
    case 8: return (d & (1u << 4)) != 0;  // RDTSC
    case 10: return (d & (1u << 26)) != 0; // SSE2
    case 13: return (c & (1u << 0)) != 0;  // SSE3
    case 36: return (c & (1u << 9)) != 0;  // SSSE3
    case 37: return (c & (1u << 19)) != 0; // SSE4.1
    case 38: return (c & (1u << 20)) != 0; // SSE4.2
    // AVX and XSAVE are deliberately not advertised: guest context switching
    // currently does not preserve their extended register state.
    default: return FALSE_;
    }
}

BOOL MEW4GAPI FlushInstructionCache(u32 process, const void* base, u32 size) {
    (void)process;
    (void)base;
    (void)size;
    return TRUE_;
}

void MEW4GAPI GetNativeSystemInfo(SYSTEM_INFO* si) {
    GetSystemInfo(si);
}

BOOL MEW4GAPI GetSystemTimes(FILETIME* idle, FILETIME* kernel, FILETIME* user) {
    // Windows reports cumulative idle/kernel/user time. Games compute CPU
    // usage from deltas of these, so all-zero values read as 0% forever.
    u64 i_ticks = 0, k_ticks = 0, u_ticks = 0;
#if defined(__linux__)
    FILE* f = fopen("/proc/stat", "r");
    if (f) {
        char line[512];
        if (fgets(line, sizeof(line), f)) {
            unsigned long long v[8] = {0};
            // cpu user nice system idle iowait irq softirq steal
            if (sscanf(line, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
                       &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) >= 4) {
                u_ticks = v[0] + v[1];
                // Kernel time includes idle (and iowait) time on Windows.
                k_ticks = v[2] + v[3] + v[4] + v[5] + v[6];
                i_ticks = v[3] + v[4];
            }
        }
        fclose(f);
    }
#endif
    u64 hz = (u64)sysconf(_SC_CLK_TCK);
    if (!hz)
        hz = 100;
    u64 idle_100ns = i_ticks * 10000000ull / hz;
    u64 kernel_100ns = k_ticks * 10000000ull / hz;
    u64 user_100ns = u_ticks * 10000000ull / hz;
    if (idle) {
        idle->dwLowDateTime = (u32)idle_100ns;
        idle->dwHighDateTime = (u32)(idle_100ns >> 32);
    }
    if (kernel) {
        kernel->dwLowDateTime = (u32)kernel_100ns;
        kernel->dwHighDateTime = (u32)(kernel_100ns >> 32);
    }
    if (user) {
        user->dwLowDateTime = (u32)user_100ns;
        user->dwHighDateTime = (u32)(user_100ns >> 32);
    }
    return TRUE_;
}

} // extern "C"

static const ModuleExport g_sysinfo_exports[] = {
    {"GetCPInfo", 0, (void*)(uptr)&GetCPInfo, nullptr},
    {"GetCPInfoExA", 0, (void*)(uptr)&GetCPInfoExA, nullptr},
    {"GetCPInfoExW", 0, (void*)(uptr)&GetCPInfoExW, nullptr},
    {"GetACP", 0, (void*)(uptr)&GetACP, nullptr},
    {"GetOEMCP", 0, (void*)(uptr)&GetOEMCP, nullptr},
    {"GetConsoleCP", 0, (void*)(uptr)&GetConsoleCP, nullptr},
    {"GetConsoleOutputCP", 0, (void*)(uptr)&GetConsoleOutputCP, nullptr},
    {"SetConsoleCP", 0, (void*)(uptr)&SetConsoleCP, nullptr},
    {"SetConsoleOutputCP", 0, (void*)(uptr)&SetConsoleOutputCP, nullptr},
    {"GetStartupInfoA", 0, (void*)(uptr)&GetStartupInfoA, nullptr},
    {"GetStartupInfoW", 0, (void*)(uptr)&GetStartupInfoW, nullptr},
    {"GetVersionExA", 0, (void*)(uptr)&GetVersionExA, nullptr},
    {"GetVersionExW", 0, (void*)(uptr)&GetVersionExW, nullptr},
    {"GetVersion", 0, (void*)(uptr)&GetVersion, nullptr},
    {"GetComputerNameA", 0, (void*)(uptr)&GetComputerNameA, nullptr},
    {"GetComputerNameW", 0, (void*)(uptr)&GetComputerNameW, nullptr},
    {"GetVolumeInformationA", 0, (void*)(uptr)&GetVolumeInformationA, nullptr},
    {"GetVolumeInformationW", 0, (void*)(uptr)&GetVolumeInformationW, nullptr},
    {"GetDriveTypeA", 0, (void*)(uptr)&GetDriveTypeA, nullptr},
    {"GetDriveTypeW", 0, (void*)(uptr)&GetDriveTypeW, nullptr},
    {"GetLogicalDrives", 0, (void*)(uptr)&GetLogicalDrives, nullptr},
    {"GetLogicalDriveStringsA", 0, (void*)(uptr)&GetLogicalDriveStringsA, nullptr},
    {"GetLogicalDriveStringsW", 0, (void*)(uptr)&GetLogicalDriveStringsW, nullptr},
    {"GetWindowsDirectoryW", 0, (void*)(uptr)&GetWindowsDirectoryW, nullptr},
    {"GetSystemDirectoryW", 0, (void*)(uptr)&GetSystemDirectoryW, nullptr},
    {"GetTempPathW", 0, (void*)(uptr)&GetTempPathW, nullptr},
    {"GetEnvironmentVariableW", 0, (void*)(uptr)&GetEnvironmentVariableW, nullptr},
    {"SetEnvironmentVariableA", 0, (void*)(uptr)&SetEnvironmentVariableA, nullptr},
    {"SetEnvironmentVariableW", 0, (void*)(uptr)&SetEnvironmentVariableW, nullptr},
    {"ExpandEnvironmentStringsA", 0, (void*)(uptr)&ExpandEnvironmentStringsA, nullptr},
    {"ExpandEnvironmentStringsW", 0, (void*)(uptr)&ExpandEnvironmentStringsW, nullptr},
    {"OutputDebugStringA", 0, (void*)(uptr)&OutputDebugStringA, nullptr},
    {"OutputDebugStringW", 0, (void*)(uptr)&OutputDebugStringW, nullptr},
    {"IsDebuggerPresent", 0, (void*)(uptr)&IsDebuggerPresent, nullptr},
    {"CheckRemoteDebuggerPresent", 0, (void*)(uptr)&CheckRemoteDebuggerPresent, nullptr},
    {"DebugBreak", 0, (void*)(uptr)&DebugBreak, nullptr},
    {"IsProcessorFeaturePresent", 0, (void*)(uptr)&IsProcessorFeaturePresent, nullptr},
    {"FlushInstructionCache", 0, (void*)(uptr)&FlushInstructionCache, nullptr},
    {"GetNativeSystemInfo", 0, (void*)(uptr)&GetNativeSystemInfo, nullptr},
    {"GetSystemTimes", 0, (void*)(uptr)&GetSystemTimes, nullptr},
};

void sysinfo_init(void) {
    Module* m = module_find("kernel32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < ARRAY_SIZE(g_sysinfo_exports); i++) {
        const ModuleExport& entry = g_sysinfo_exports[i];
        if (module_set_export_fn(m, entry.name, entry.fn) ||
            (!strcmp(entry.name, "SetConsoleCP") && module_add_export(m, entry.name, entry.fn)))
            ++installed;
    }
    LOG_DEBUG("kernel32: installed %u system info exports", installed);
}
