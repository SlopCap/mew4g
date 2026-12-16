#include "win32/kernel32/time_extra.h"
#include "win32/win32.h"
#include "core/log.h"
#include "core/teb.h"
#include "core/time.h"
#include "module/module.h"

#include <time.h>

static void fill_system_time(const struct tm* tm, u32 milliseconds, SYSTEMTIME* st) {
    memset(st, 0, sizeof(*st));
    st->wYear = (u16)(tm->tm_year + 1900);
    st->wMonth = (u16)(tm->tm_mon + 1);
    st->wDayOfWeek = (u16)tm->tm_wday;
    st->wDay = (u16)tm->tm_mday;
    st->wHour = (u16)tm->tm_hour;
    st->wMinute = (u16)tm->tm_min;
    st->wSecond = (u16)(tm->tm_sec > 59 ? 59 : tm->tm_sec);
    st->wMilliseconds = (u16)milliseconds;
}

// Same clock as GetSystemTimeAsFileTime, so the two stay consistent.
static void current_time_parts(time_t* seconds, u32* milliseconds) {
    u64 ns = time_epoch_ns();
    *seconds = (time_t)(ns / 1000000000ull);
    *milliseconds = (u32)((ns % 1000000000ull) / 1000000ull);
}

static void filetime_from_ns(u64 ns, FILETIME* ft) {
    u64 ticks = ns / 100ull + 116444736000000000ull;
    ft->dwLowDateTime = (u32)ticks;
    ft->dwHighDateTime = (u32)(ticks >> 32);
}

static u64 filetime_to_u64(const FILETIME* ft) {
    return ((u64)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
}

extern "C" {

void MEW4GAPI GetSystemTime(SYSTEMTIME* st) {
    if (!st)
        return;
    time_t t;
    u32 ms;
    current_time_parts(&t, &ms);
    struct tm tm;
    gmtime_r(&t, &tm);
    fill_system_time(&tm, ms, st);
}

void MEW4GAPI GetLocalTime(SYSTEMTIME* st) {
    if (!st)
        return;
    time_t t;
    u32 ms;
    current_time_parts(&t, &ms);
    struct tm tm;
    localtime_r(&t, &tm);
    fill_system_time(&tm, ms, st);
}

void MEW4GAPI GetSystemTimeAsFileTime(FILETIME* ft) {
    if (ft)
        filetime_from_ns(time_epoch_ns(), ft);
}

void MEW4GAPI GetSystemTimePreciseAsFileTime(FILETIME* ft) {
    GetSystemTimeAsFileTime(ft);
}

static i64 local_offset_100ns(void) {
    time_t t = time(nullptr);
    struct tm lt;
    if (!localtime_r(&t, &lt))
        return 0;
    return (i64)lt.tm_gmtoff * 10000000ll;
}

BOOL MEW4GAPI FileTimeToLocalFileTime(const FILETIME* in, FILETIME* out) {
    if (!in || !out) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u64 v = filetime_to_u64(in) + (u64)local_offset_100ns();
    out->dwLowDateTime = (u32)v;
    out->dwHighDateTime = (u32)(v >> 32);
    return TRUE_;
}

BOOL MEW4GAPI LocalFileTimeToFileTime(const FILETIME* in, FILETIME* out) {
    if (!in || !out) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u64 v = filetime_to_u64(in) - (u64)local_offset_100ns();
    out->dwLowDateTime = (u32)v;
    out->dwHighDateTime = (u32)(v >> 32);
    return TRUE_;
}

i32 MEW4GAPI CompareFileTime(const FILETIME* a, const FILETIME* b) {
    if (!a || !b)
        return 0;
    u64 av = filetime_to_u64(a), bv = filetime_to_u64(b);
    return av < bv ? -1 : av > bv ? 1 : 0;
}

} // extern "C"

static const ModuleExport g_time_exports[] = {
    {"GetSystemTime", 0, (void*)(uptr)&GetSystemTime, nullptr},
    {"GetLocalTime", 0, (void*)(uptr)&GetLocalTime, nullptr},
    {"GetSystemTimeAsFileTime", 0, (void*)(uptr)&GetSystemTimeAsFileTime, nullptr},
    {"GetSystemTimePreciseAsFileTime", 0, (void*)(uptr)&GetSystemTimePreciseAsFileTime, nullptr},
    {"FileTimeToLocalFileTime", 0, (void*)(uptr)&FileTimeToLocalFileTime, nullptr},
    {"LocalFileTimeToFileTime", 0, (void*)(uptr)&LocalFileTimeToFileTime, nullptr},
    {"CompareFileTime", 0, (void*)(uptr)&CompareFileTime, nullptr},
};

void time_extra_init(void) {
    Module* m = module_find("kernel32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_time_exports); i++)
        installed += module_set_export_fn(m, g_time_exports[i].name, g_time_exports[i].fn);
    // api-ms-win-core-sysinfo-l1-2-1.dll falls back to l1-1-0, whose static
    // export table predates Windows 8's GetSystemTimePreciseAsFileTime.
    if (Module* sysinfo = module_find("api-ms-win-core-sysinfo-l1-1-0.dll"))
        module_add_export(sysinfo, "GetSystemTimePreciseAsFileTime",
                          (void*)(uptr)&GetSystemTimePreciseAsFileTime);
    if (Module* kbase = module_find("kernelbase.dll"))
        module_add_export(kbase, "GetSystemTimePreciseAsFileTime",
                          (void*)(uptr)&GetSystemTimePreciseAsFileTime);
    LOG_DEBUG("kernel32: installed %u time exports", installed);
}
