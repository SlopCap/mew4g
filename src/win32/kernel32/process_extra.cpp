#include "win32/kernel32/process_extra.h"
#include "win32/win32.h"
#include "win32/kernel32.h"
#include "win32/guest_env.h"
#include "win32/thread.h"
#include "core/guest_thread.h"
#include "core/handles.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/teb.h"
#include "core/time.h"
#include "module/module.h"
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <sys/resource.h>

extern "C" u32 MEW4GAPI GetEnvironmentVariableA(const char* name, char* buf, u32 size);

constexpr u32 NORMAL_PRIORITY_CLASS = 0x00000020;

static char* build_env_a(void) {
    return guest_env_snapshot();
}

static u16* build_env_w(void) {
    char* a = build_env_a();
    if (!a)
        return nullptr;
    usize total = 1;
    const char* p = a;
    while (*p) {
        total += (usize)utf8_to_utf16(p, -1, nullptr, 0) + 1;
        p += strlen(p) + 1;
    }
    if (total < 2)
        total = 2;
    u16* w = (u16*)calloc(total, 2);
    if (!w) {
        free(a);
        return nullptr;
    }
    usize pos = 0;
    p = a;
    while (*p) {
        i32 n = utf8_to_utf16(p, -1, w + pos, (i32)(total - pos));
        pos += (usize)n + 1;
        p += strlen(p) + 1;
    }
    w[pos] = 0;
    free(a);
    return w;
}

extern "C" {

u32 MEW4GAPI GetProcessId(u32 process) {
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    return 1;
}

u32 MEW4GAPI GetThreadId(u32 thread) {
    if ((i32)thread == -2)
        return guest_thread_current_id() ? guest_thread_current_id() : 1;
    u32 id = 0;
    if (thread_get_id(thread, &id))
        return id;
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return 0;
}

// FILETIME is 100 ns intervals since 1601-01-01. Zero times make games report
// nonsense CPU usage; report the host's real accounting instead.
static constexpr u64 kUnixEpochInFiletime = 116444736000000000ull;

// Field 22 of /proc/<pid>/stat is the start time in clock ticks since boot.
// The comm field can contain spaces, so resume after the last ')'.
static bool read_proc_start_ticks(const char* path, u64* out) {
    FILE* f = fopen(path, "r");
    if (!f)
        return false;
    char buf[1024];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    char* p = strrchr(buf, ')');
    if (!p)
        return false;
    p++;
    while (*p == ' ') p++;
    if (!*p || !p[1] || p[1] != ' ')
        return false;
    p++; // field 3 is the process state letter, not a number
    u64 value = 0;
    for (int field = 4; field <= 22; field++) {
        while (*p == ' ')
            p++;
        if (!*p)
            return false;
        char* end = nullptr;
        value = strtoull(p, &end, 10);
        if (end == p)
            return false;
        p = end;
    }
    *out = value;
    return true;
}

static u64 boot_ticks_to_filetime(u64 ticks) {
    long hz = sysconf(_SC_CLK_TCK);
    if (hz <= 0)
        hz = 100;
    u64 start_ns = (ticks / (u64)hz) * 1000000000ull +
                   (ticks % (u64)hz) * 1000000000ull / (u64)hz;
    u64 boot_ns = time_monotonic_ns();
    u64 now_ns = time_epoch_ns();
    u64 epoch_ns = boot_ns > start_ns ? now_ns - (boot_ns - start_ns) : now_ns;
    return epoch_ns / 100ull + kUnixEpochInFiletime;
}

// Real process creation time from /proc; falls back to the first observation
// only if the host does not expose it.
static u64 process_creation_filetime(void) {
    static u64 ticks = 0;
    u64 val = __atomic_load_n(&ticks, __ATOMIC_ACQUIRE);
    if (!val) {
        u64 start = 0;
        if (read_proc_start_ticks("/proc/self/stat", &start))
            val = boot_ticks_to_filetime(start);
        if (!val)
            val = time_epoch_ns() / 100ull + kUnixEpochInFiletime;
        u64 expected = 0;
        if (!__atomic_compare_exchange_n(&ticks, &expected, val, false,
                                         __ATOMIC_RELEASE, __ATOMIC_ACQUIRE))
            val = expected;
    }
    return val;
}

static void set_filetime(FILETIME* ft, u64 ticks) {
    ft->dwLowDateTime = (u32)ticks;
    ft->dwHighDateTime = (u32)(ticks >> 32);
}

BOOL MEW4GAPI GetProcessTimes(u32 process, FILETIME* creation, FILETIME* exit_time,
                            FILETIME* kernel, FILETIME* user) {
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!creation || !exit_time || !kernel || !user) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    set_filetime(creation, process_creation_filetime());
    set_filetime(exit_time, 0); // still running
    set_filetime(kernel, 0);
    set_filetime(user, 0);
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        set_filetime(kernel, (u64)ru.ru_stime.tv_sec * 10000000ull +
                             (u64)ru.ru_stime.tv_usec * 10ull);
        set_filetime(user, (u64)ru.ru_utime.tv_sec * 10000000ull +
                           (u64)ru.ru_utime.tv_usec * 10ull);
    }
    return TRUE_;
}

BOOL MEW4GAPI GetSystemTimes(FILETIME* idle, FILETIME* kernel, FILETIME* user) {
    u64 idle_ticks = 0, kernel_ticks = 0, user_ticks = 0;
    FILE* f = fopen("/proc/stat", "r");
    if (f) {
        char line[256];
        if (fgets(line, sizeof(line), f)) {
            unsigned long long u = 0, n = 0, s = 0, id = 0, iow = 0, irq = 0, sirq = 0;
            if (sscanf(line, "cpu %llu %llu %llu %llu %llu %llu %llu",
                       &u, &n, &s, &id, &iow, &irq, &sirq) >= 4) {
                long hz = sysconf(_SC_CLK_TCK);
                if (hz <= 0)
                    hz = 100;
                u64 scale = 10000000ull / (u64)hz;
                idle_ticks = (id + iow) * scale;
                // On Windows, kernel time includes idle time.
                kernel_ticks = (s + irq + sirq + id + iow) * scale;
                user_ticks = (u + n) * scale;
            }
        }
        fclose(f);
    }
    if (idle)
        set_filetime(idle, idle_ticks);
    if (kernel)
        set_filetime(kernel, kernel_ticks);
    if (user)
        set_filetime(user, user_ticks);
    return TRUE_;
}

BOOL MEW4GAPI GetThreadTimes(u32 thread, FILETIME* creation, FILETIME* exit_time,
                           FILETIME* kernel, FILETIME* user) {
    u32 id = guest_thread_current_id();
    if (thread != 0xfffffffeu && !thread_get_id(thread, &id)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!creation || !exit_time || !kernel || !user) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    // Each thread carries its own start time; only fall back to the process
    // creation time when the thread object predates that bookkeeping.
    u64 thread_start = 0;
    if (!thread_get_start_filetime(thread, &thread_start))
        thread_start = process_creation_filetime();
    set_filetime(creation, thread_start);
    set_filetime(exit_time, 0);
    set_filetime(kernel, 0);
    set_filetime(user, 0);
    // Linux exposes per-thread CPU only for the calling thread; other threads
    // still get a creation time, with zeroed CPU counters. These are elapsed
    // times, not timestamps: do not add or subtract the 1601 epoch.
    if (id && id == guest_thread_current_id()) {
        struct rusage ru;
        if (getrusage(RUSAGE_THREAD, &ru) == 0) {
            set_filetime(kernel, (u64)ru.ru_stime.tv_sec * 10000000ull +
                                 (u64)ru.ru_stime.tv_usec * 10ull);
            set_filetime(user, (u64)ru.ru_utime.tv_sec * 10000000ull +
                               (u64)ru.ru_utime.tv_usec * 10ull);
        }
    }
    return TRUE_;
}

BOOL MEW4GAPI GetProcessHandleCount(u32 process, u32* count) {
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!count) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 n = handle_count();
    *count = n < 4 ? 4 : n;
    return TRUE_;
}

u32 MEW4GAPI GetPriorityClass(u32 process) {
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    return NORMAL_PRIORITY_CLASS;
}

BOOL MEW4GAPI SetPriorityClass(u32 process, u32 priority) {
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (priority == NORMAL_PRIORITY_CLASS) return TRUE_;
    if (priority != 0x40 && priority != 0x80 && priority != 0x100 &&
        priority != 0x4000 && priority != 0x8000) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE_;
}

u32 MEW4GAPI GetCurrentProcessorNumber(void) {
    return mew4g_host_current_cpu_index();
}

// Affinity must agree with GetSystemInfo/GetMaximumProcessorCount, which
// report the host's usable CPUs.
static u32 g_process_affinity_mask = 0;

u32 mew4g_process_affinity_mask(void) {
    u32 count = 1;
    u32 system = 1;
    mew4g_host_cpu_info(&count, &system);
    u32 configured = __atomic_load_n(&g_process_affinity_mask, __ATOMIC_ACQUIRE);
    u32 mask = configured ? (configured & system) : system;
    return mask ? mask : system;
}

BOOL MEW4GAPI GetProcessAffinityMask(u32 process, u32* process_mask, u32* system_mask) {
    if (!handle_is_current_process(process)) { teb_set_last_error(ERROR_INVALID_HANDLE); return FALSE_; }
    if (!process_mask || !system_mask) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    u32 count = 1;
    u32 system = 1;
    mew4g_host_cpu_info(&count, &system);
    *system_mask = system;
    *process_mask = mew4g_process_affinity_mask() & system;
    if (!*process_mask)
        *process_mask = system;
    return TRUE_;
}

BOOL MEW4GAPI SetProcessAffinityMask(u32 process, u32 mask) {
    if (!handle_is_current_process(process)) { teb_set_last_error(ERROR_INVALID_HANDLE); return FALSE_; }
    u32 count = 1;
    u32 system = 1;
    mew4g_host_cpu_info(&count, &system);
    if (!mask || (mask & ~system)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 previous = mew4g_process_affinity_mask();
    __atomic_store_n(&g_process_affinity_mask, mask, __ATOMIC_RELEASE);
    if (!thread_set_process_affinity(mask)) {
        __atomic_store_n(&g_process_affinity_mask, previous, __ATOMIC_RELEASE);
        thread_set_process_affinity(previous);
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    return TRUE_;
}

u32 MEW4GAPI SetThreadAffinityMask(u32 thread, u32 mask) {
    u32 id = 0;
    if (thread != 0xfffffffeu && !thread_get_id(thread, &id)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    u32 count = 1;
    u32 system = 1;
    mew4g_host_cpu_info(&count, &system);
    // A thread's affinity must be a subset of the process affinity mask, not
    // just of the CPUs the host exposes.
    u32 process_mask = mew4g_process_affinity_mask();
    if (!mask || (mask & ~system) || (mask & ~process_mask)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    u32 previous = 0;
    if (!thread_set_affinity(thread, mask, &previous)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    // Windows returns the thread's previous affinity mask, which starts out
    // as the process mask inherited at creation.
    return previous;
}

BOOL MEW4GAPI GetThreadGroupAffinity(u32 thread, GROUP_AFFINITY* affinity) {
    if (!affinity) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 mask = 0;
    if (!thread_get_affinity(thread, &mask)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    memset(affinity, 0, sizeof(*affinity));
    affinity->Mask = mask;
    affinity->Group = 0;
    return TRUE_;
}

BOOL MEW4GAPI SetThreadGroupAffinity(u32 thread, const GROUP_AFFINITY* affinity,
                                     GROUP_AFFINITY* previous) {
    u32 id = 0;
    if (thread != 0xfffffffeu && !thread_get_id(thread, &id)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!affinity) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    // This runtime presents a single processor group containing the host CPUs.
    if (affinity->Group != 0) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 count = 1;
    u32 system = 1;
    mew4g_host_cpu_info(&count, &system);
    u32 mask = affinity->Mask;
    u32 process_mask = mew4g_process_affinity_mask();
    if (!mask || (mask & ~system) || (mask & ~process_mask)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 previous_mask = 0;
    if (!thread_set_affinity(thread, mask, &previous_mask)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (previous) {
        memset(previous, 0, sizeof(*previous));
        previous->Mask = previous_mask;
        previous->Group = 0;
    }
    return TRUE_;
}

char* MEW4GAPI GetEnvironmentStringsA(void) {
    return build_env_a();
}

u16* MEW4GAPI GetEnvironmentStringsW(void) {
    return build_env_w();
}

BOOL MEW4GAPI FreeEnvironmentStringsA(char* block) {
    free(block);
    return TRUE_;
}

BOOL MEW4GAPI FreeEnvironmentStringsW(u16* block) {
    free(block);
    return TRUE_;
}

} // extern "C"

static const ModuleExport g_process_exports[] = {
    {"GetProcessId", 0, (void*)(uptr)&GetProcessId, nullptr},
    {"GetThreadId", 0, (void*)(uptr)&GetThreadId, nullptr},
    {"GetProcessTimes", 0, (void*)(uptr)&GetProcessTimes, nullptr},
    {"GetSystemTimes", 0, (void*)(uptr)&GetSystemTimes, nullptr},
    {"GetThreadTimes", 0, (void*)(uptr)&GetThreadTimes, nullptr},
    {"GetProcessHandleCount", 0, (void*)(uptr)&GetProcessHandleCount, nullptr},
    {"GetPriorityClass", 0, (void*)(uptr)&GetPriorityClass, nullptr},
    {"SetPriorityClass", 0, (void*)(uptr)&SetPriorityClass, nullptr},
    {"GetCurrentProcessorNumber", 0, (void*)(uptr)&GetCurrentProcessorNumber, nullptr},
    {"GetProcessAffinityMask", 0, (void*)(uptr)&GetProcessAffinityMask, nullptr},
    {"SetProcessAffinityMask", 0, (void*)(uptr)&SetProcessAffinityMask, nullptr},
    {"SetThreadAffinityMask", 0, (void*)(uptr)&SetThreadAffinityMask, nullptr},
    {"GetThreadGroupAffinity", 0, (void*)(uptr)&GetThreadGroupAffinity, nullptr},
    {"SetThreadGroupAffinity", 0, (void*)(uptr)&SetThreadGroupAffinity, nullptr},
    {"GetEnvironmentStringsA", 0, (void*)(uptr)&GetEnvironmentStringsA, nullptr},
    {"GetEnvironmentStringsW", 0, (void*)(uptr)&GetEnvironmentStringsW, nullptr},
    {"FreeEnvironmentStringsA", 0, (void*)(uptr)&FreeEnvironmentStringsA, nullptr},
    {"FreeEnvironmentStringsW", 0, (void*)(uptr)&FreeEnvironmentStringsW, nullptr},
};

void process_init(void) {
    Module* m = module_find("kernel32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < ARRAY_SIZE(g_process_exports); i++) {
        if (module_set_export_fn(m, g_process_exports[i].name, g_process_exports[i].fn))
            installed++;
        else if (module_add_export(m, g_process_exports[i].name, g_process_exports[i].fn))
            installed++;
    }
    installed += module_set_export_fn(m, "GetEnvironmentStrings",
                                      (void*)(uptr)&GetEnvironmentStringsA);
    LOG_DEBUG("kernel32: installed %u process/environment exports", installed);
}
