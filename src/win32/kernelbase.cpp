#include "win32/kernelbase.h"
#include "win32/win32.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/teb.h"
#include "core/unicode.h"
#include "module/module.h"

#include <time.h>
#include <errno.h>

extern "C" {

u32 MEW4GAPI FlsAlloc(void* callback);
BOOL MEW4GAPI FlsFree(u32 index);
u32 MEW4GAPI FlsGetValue(u32 index);
BOOL MEW4GAPI FlsSetValue(u32 index, u32 value);
i32 MEW4GAPI GetCurrentPackageId(u32* length, u8* buffer);

void* MEW4GAPI EncodePointer(void* ptr) {
    return ptr;
}

void* MEW4GAPI DecodePointer(void* ptr) {
    return ptr;
}

static int days_in_month(int year, int month);

static bool system_to_unix(const SYSTEMTIME* st, i64* seconds) {
    if (!st || st->wYear < 1601 || st->wMonth < 1 || st->wMonth > 12 || st->wDay < 1 ||
        st->wDay > days_in_month(st->wYear, st->wMonth) || st->wHour > 23 ||
        st->wMinute > 59 || st->wSecond > 59 || st->wMilliseconds > 999)
        return false;
    if (st->wYear > 30827) return false;
    // Civil-date arithmetic avoids the host's 32-bit time_t range.
    i64 year = st->wYear;
    u32 month = st->wMonth;
    year -= month <= 2;
    i64 era = (year >= 0 ? year : year - 399) / 400;
    u32 yoe = (u32)(year - era * 400);
    u32 doy = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + st->wDay - 1;
    u32 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    i64 days = era * 146097 + doe - 719468;
    *seconds = days * 86400 + st->wHour * 3600 + st->wMinute * 60 + st->wSecond;
    return true;
}

BOOL MEW4GAPI SystemTimeToFileTime(const SYSTEMTIME* st, FILETIME* ft) {
    i64 sec = 0;
    if (!ft || !system_to_unix(st, &sec)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u64 ticks = (u64)(sec + 11644473600ll) * 10000000ull +
                (u64)st->wMilliseconds * 10000ull;
    if (ticks & (1ull << 63)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    ft->dwLowDateTime = (u32)ticks;
    ft->dwHighDateTime = (u32)(ticks >> 32);
    return TRUE_;
}

static void unix_to_system(i64 unix_sec, u16 ms, SYSTEMTIME* st) {
    i64 days = unix_sec / 86400;
    i64 day_seconds = unix_sec % 86400;
    if (day_seconds < 0) { day_seconds += 86400; --days; }
    i64 z = days + 719468;
    i64 era = (z >= 0 ? z : z - 146096) / 146097;
    u32 doe = (u32)(z - era * 146097);
    u32 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    i64 year = yoe + era * 400;
    u32 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    u32 mp = (5 * doy + 2) / 153;
    u32 day = doy - (153 * mp + 2) / 5 + 1;
    u32 month = mp < 10 ? mp + 3 : mp - 9;
    year += month <= 2;
    memset(st, 0, sizeof(*st));
    st->wYear = (u16)year;
    st->wMonth = (u16)month;
    st->wDayOfWeek = (u16)(((days + 4) % 7 + 7) % 7);
    st->wDay = (u16)day;
    st->wHour = (u16)(day_seconds / 3600);
    st->wMinute = (u16)((day_seconds % 3600) / 60);
    st->wSecond = (u16)(day_seconds % 60);
    st->wMilliseconds = ms;
}

BOOL MEW4GAPI FileTimeToSystemTime(const FILETIME* ft, SYSTEMTIME* st) {
    if (!ft || !st) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u64 ticks = ((u64)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    if (ticks & (1ull << 63)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    i64 unix_sec = (i64)(ticks / 10000000ull) - 11644473600ll;
    unix_to_system(unix_sec, (u16)((ticks % 10000000ull) / 10000ull), st);
    return TRUE_;
}

BOOL MEW4GAPI FileTimeToDosDateTime(const FILETIME* ft, u16* date, u16* time) {
    SYSTEMTIME st;
    if (!ft || !date || !time || !FileTimeToSystemTime(ft, &st) ||
        st.wYear < 1980 || st.wYear > 2107) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    *date = (u16)(((st.wYear - 1980) << 9) | (st.wMonth << 5) | st.wDay);
    *time = (u16)((st.wHour << 11) | (st.wMinute << 5) | (st.wSecond / 2));
    return TRUE_;
}

BOOL MEW4GAPI DosDateTimeToFileTime(u16 date, u16 time, FILETIME* ft) {
    SYSTEMTIME st = {};
    st.wYear = (u16)(1980 + (date >> 9));
    st.wMonth = (u16)((date >> 5) & 15);
    st.wDay = (u16)(date & 31);
    st.wHour = (u16)(time >> 11);
    st.wMinute = (u16)((time >> 5) & 63);
    st.wSecond = (u16)((time & 31) * 2);
    return SystemTimeToFileTime(&st, ft);
}

static bool find_dst_transition(time_t lo, time_t hi, int lo_isdst, SYSTEMTIME* out) {
    while (hi - lo > 1) {
        time_t mid = lo + (hi - lo) / 2;
        struct tm mt;
        if (!localtime_r(&mid, &mt))
            return false;
        if ((mt.tm_isdst > 0) == (lo_isdst > 0))
            lo = mid;
        else
            hi = mid;
    }
    // Windows transition dates are expressed in the local time just before the change.
    struct tm pre;
    if (!localtime_r(&lo, &pre))
        return false;
    // Advance by 1 second in the pre-transition local time (lo is the last second before).
    i64 pre_local = (i64)lo + (i64)pre.tm_gmtoff + 1;
    SYSTEMTIME st;
    unix_to_system(pre_local, 0, &st);
    int dim = days_in_month(st.wYear, st.wMonth);
    u16 nth = (u16)((st.wDay - 1) / 7 + 1);
    if (st.wDay + 7 > dim)
        nth = 5; // last occurrence of this weekday in the month
    memset(out, 0, sizeof(*out));
    out->wYear = 0; // recurring rule
    out->wMonth = st.wMonth;
    out->wDayOfWeek = st.wDayOfWeek;
    out->wDay = nth;
    out->wHour = st.wHour;
    out->wMinute = st.wMinute;
    out->wSecond = st.wSecond;
    return true;
}

u32 MEW4GAPI GetTimeZoneInformation(TIME_ZONE_INFORMATION* tz) {
    if (!tz) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0xffffffffu;
    }
    memset(tz, 0, sizeof(*tz));
    tzset();
    time_t now = time(nullptr);
    struct tm lt;
    if (!localtime_r(&now, &lt)) {
        utf8_to_utf16("UTC", -1, tz->StandardName, 32);
        utf8_to_utf16("UTC", -1, tz->DaylightName, 32);
        return 0; // TIME_ZONE_ID_UNKNOWN
    }
    // Bias is defined so that UTC = local + Bias minutes. Report the host
    // zone, otherwise GetLocalTime/FileTimeToLocalFileTime disagree with it.
    i64 current_offset = (i64)lt.tm_gmtoff; // local - UTC, seconds
    i64 std_offset = current_offset;
    i64 daylight_offset = current_offset;
    bool have_standard = false, have_daylight = false;
    time_t probe_t[3] = {};
    int probe_dst[3] = {};
    bool probe_ok[3] = {};
    for (int i = 0; i < 3; ++i) {
        struct tm probe = lt;
        probe.tm_year = lt.tm_year + (i == 2 ? 1 : 0);
        probe.tm_mon = (i == 1) ? 6 : 0;
        probe.tm_mday = 15;
        probe.tm_hour = 12;
        probe.tm_min = probe.tm_sec = 0;
        probe.tm_isdst = -1;
        time_t t = mktime(&probe);
        struct tm pl;
        if (t == (time_t)-1 || !localtime_r(&t, &pl))
            continue;
        probe_t[i] = t;
        probe_dst[i] = pl.tm_isdst;
        probe_ok[i] = true;
        if (i < 2) {
            if (!pl.tm_isdst) {
                std_offset = (i64)pl.tm_gmtoff;
                have_standard = true;
            } else {
                daylight_offset = (i64)pl.tm_gmtoff;
                have_daylight = true;
            }
        }
    }
    bool dst = lt.tm_isdst > 0;
    if (dst)
        daylight_offset = current_offset;
    if (!have_standard && dst)
        std_offset = current_offset - 3600;

    bool have_transitions = false;
    if (have_standard && have_daylight && probe_ok[0] && probe_ok[1] && probe_ok[2] &&
        (probe_dst[0] > 0) != (probe_dst[1] > 0) &&
        (probe_dst[1] > 0) != (probe_dst[2] > 0)) {
        SYSTEMTIME t01 = {}, t12 = {};
        if (find_dst_transition(probe_t[0], probe_t[1], probe_dst[0], &t01) &&
            find_dst_transition(probe_t[1], probe_t[2], probe_dst[1], &t12)) {
            if (probe_dst[0] <= 0) {
                tz->DaylightDate = t01;
                tz->StandardDate = t12;
            } else {
                tz->StandardDate = t01;
                tz->DaylightDate = t12;
            }
            have_transitions = true;
        }
    }

    const char* std_name = tzname[0] ? tzname[0] : "UTC";
    const char* dst_name = tzname[1] ? tzname[1] : std_name;
    utf8_to_utf16(std_name, -1, tz->StandardName, 32);
    utf8_to_utf16(dst_name, -1, tz->DaylightName, 32);

    if (have_transitions) {
        tz->Bias = (i32)(-std_offset / 60);
        tz->DaylightBias = (i32)((std_offset - daylight_offset) / 60);
        return dst ? 2u : 1u; // TIME_ZONE_ID_DAYLIGHT / TIME_ZONE_ID_STANDARD
    }
    tz->Bias = (i32)(-current_offset / 60);
    return 0; // TIME_ZONE_ID_UNKNOWN
}

static int days_in_month(int year, int month) {
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month == 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0))
        return 29;
    return days[month - 1];
}

// Convert a transition rule from the local time in effect before the change.
static bool transition_to_utc(const SYSTEMTIME* rule, int year, i32 bias, i64* out) {
    if (!rule || rule->wMonth < 1 || rule->wMonth > 12)
        return false;
    if (rule->wYear) {
        if (rule->wYear != year || rule->wDay < 1 ||
            rule->wDay > days_in_month(year, rule->wMonth))
            return false;
        i64 local_sec;
        if (!system_to_unix(rule, &local_sec))
            return false;
        *out = local_sec + (i64)bias * 60;
        return true;
    }
    if (rule->wDayOfWeek > 6 || rule->wDay < 1 || rule->wDay > 5)
        return false;
    SYSTEMTIME first = {};
    first.wYear = (u16)year;
    first.wMonth = rule->wMonth;
    first.wDay = 1;
    i64 first_sec = 0;
    if (!system_to_unix(&first, &first_sec))
        return false;
    i64 first_days = first_sec / 86400;
    if (first_sec % 86400 < 0)
        --first_days;
    int first_wday = (int)(((first_days + 4) % 7 + 7) % 7);
    int day = 1 + ((int)rule->wDayOfWeek - first_wday + 7) % 7;
    int nth = rule->wDay;
    day += (nth - 1) * 7;
    while (day > days_in_month(year, rule->wMonth))
        day -= 7;
    SYSTEMTIME local = {};
    local.wYear = (u16)year;
    local.wMonth = rule->wMonth;
    local.wDay = (u16)day;
    local.wHour = rule->wHour;
    local.wMinute = rule->wMinute;
    local.wSecond = rule->wSecond;
    i64 local_sec = 0;
    if (!system_to_unix(&local, &local_sec))
        return false;
    *out = local_sec + (i64)bias * 60; // UTC = local + Bias
    return true;
}

static bool is_daylight_time(const TIME_ZONE_INFORMATION* tz, i64 utc) {
    if (!tz || !tz->DaylightDate.wMonth || !tz->StandardDate.wMonth)
        return false;
    SYSTEMTIME st;
    unix_to_system(utc, 0, &st);
    i64 start = 0, end = 0;
    // The start rule is local standard time; the end rule is local daylight
    // time, so each uses the bias in effect just before the transition.
    if (!transition_to_utc(&tz->DaylightDate, st.wYear,
                           tz->Bias + tz->StandardBias, &start) ||
        !transition_to_utc(&tz->StandardDate, st.wYear,
                           tz->Bias + tz->DaylightBias, &end))
        return false;
    if (start < end)
        return utc >= start && utc < end;
    return utc >= start || utc < end; // southern hemisphere
}

BOOL MEW4GAPI SystemTimeToTzSpecificLocalTime(const TIME_ZONE_INFORMATION* tz,
                                              const SYSTEMTIME* utc,
                                              SYSTEMTIME* local) {
    i64 sec = 0;
    if (!utc || !local) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!system_to_unix(utc, &sec)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }

    u16 milliseconds = utc->wMilliseconds;
    if (!tz) {
        if (sec >= (i64)INT32_MIN && sec <= (i64)INT32_MAX) {
            time_t t = (time_t)sec;
            struct tm tm;
            if (localtime_r(&t, &tm)) {
                *local = {};
                local->wYear = (u16)(tm.tm_year + 1900);
                local->wMonth = (u16)(tm.tm_mon + 1);
                local->wDayOfWeek = (u16)tm.tm_wday;
                local->wDay = (u16)tm.tm_mday;
                local->wHour = (u16)tm.tm_hour;
                local->wMinute = (u16)tm.tm_min;
                local->wSecond = (u16)tm.tm_sec;
                local->wMilliseconds = milliseconds;
                return TRUE_;
            }
        }
        TIME_ZONE_INFORMATION host_tz = {};
        if (GetTimeZoneInformation(&host_tz) == 0xffffffffu) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE_;
        }
        bool daylight = is_daylight_time(&host_tz, sec);
        i32 bias = host_tz.Bias + (daylight ? host_tz.DaylightBias : host_tz.StandardBias);
        unix_to_system(sec - (i64)bias * 60, milliseconds, local);
        return TRUE_;
    }

    bool daylight = is_daylight_time(tz, sec);
    i32 bias = tz->Bias + (daylight ? tz->DaylightBias : tz->StandardBias);
    unix_to_system(sec - (i64)bias * 60, milliseconds, local);
    return TRUE_;
}

static const char* locale_value(u32 type) {
    switch (type) {
    case 0x00000001: return "0409"; // LOCALE_ILANGUAGE
    case 0x00000002: return "English (United States)";
    case 0x00000003: return "ENU";
    case 0x00000004: case 0x00001001: return "English";
    case 0x00000005: return "1";
    case 0x00000006: case 0x00000008: case 0x00001002: return "United States";
    case 0x00000007: return "USA";
    case 0x00000009: return "0409";
    case 0x0000000a: return "1";
    case 0x0000000b: return "437";
    case 0x0000000c: return ",";
    case 0x0000000d: return "1";
    case 0x0000000e: return ".";
    case 0x0000000f: return ",";
    case 0x00000010: return "3;0";
    case 0x00000011: return "2";
    case 0x00000013: return "0123456789";
    case 0x0000001d: return "/";
    case 0x0000001e: return ":";
    case 0x00000028: return "AM";
    case 0x00000029: return "PM";
    case 0x00000059: return "en";
    case 0x0000005a: return "US";
    case 0x0000005c: return "en-US";
    case 0x00001004: return "1252";
    default: return nullptr;
    }
}

static bool locale_number(u32 type, u32* out) {
    switch (type & ~(0x80000000u | 0x40000000u | 0x20000000u)) {
    case 0x0001: case 0x0009: *out = 0x409; return true;
    case 0x0005: case 0x000a: case 0x000d: *out = 1; return true;
    case 0x000b: *out = 437; return true;
    case 0x0011: *out = 2; return true;
    case 0x1004: *out = 1252; return true;
    default: return false;
    }
}

i32 MEW4GAPI GetLocaleInfoA(u32 locale, u32 type, char* data, i32 cap) {
    (void)locale;
    if (cap < 0 || (!data && cap)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (type & 0x20000000u) {
        u32 number;
        if (!locale_number(type, &number)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        if (!cap) return sizeof(number);
        if (cap < (i32)sizeof(number)) {
            teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
            return 0;
        }
        memcpy(data, &number, sizeof(number));
        return sizeof(number);
    }
    const char* value = locale_value(type & ~(0x80000000u | 0x40000000u));
    if (!value) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    i32 need = (i32)strlen(value) + 1;
    if (cap == 0)
        return need;
    if (cap < need) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    memcpy(data, value, (usize)need);
    return need;
}

i32 MEW4GAPI GetLocaleInfoW(u32 locale, u32 type, u16* data, i32 cap) {
    if (cap < 0 || (!data && cap)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (type & 0x20000000u) {
        u32 number;
        if (!locale_number(type, &number)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        if (!cap) return 2;
        if (cap < 2) {
            teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
            return 0;
        }
        memcpy(data, &number, sizeof(number));
        return 2;
    }
    char tmp[128];
    i32 need = GetLocaleInfoA(locale, type, tmp, sizeof(tmp));
    if (need <= 0)
        return need;
    i32 wneed = utf8_to_utf16(tmp, -1, nullptr, 0) + 1;
    if (cap == 0)
        return wneed;
    if (cap < wneed) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    utf8_to_utf16(tmp, -1, data, cap);
    return wneed;
}

// Only ASCII labels are supported; never return unconverted internationalized
// input as a successful IDN conversion.
static i32 idn_ascii(u32 flags, const u16* input, i32 input_len, u16* output,
                     i32 output_cap, bool decode) {
    if (!input || input_len == 0 || input_len < -1 || output_cap < 0 ||
        (output_cap && !output) || (flags & ~3u)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (input_len == -1)
        input_len = string_len_w(input) + 1;
    i32 label_start = 0;
    for (i32 i = 0; i < input_len; ++i) {
        u16 c = input[i];
        if (c > 0x7e) {
            teb_set_last_error(50); // ERROR_NOT_SUPPORTED
            return 0;
        }
        if ((c == 0 && i != input_len - 1) || (c != 0 && c <= 0x20)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        if ((flags & 2) && c && c != '.' &&
            !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-')) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        if (c == '.' || c == 0 || i == input_len - 1) {
            i32 end = (c == '.' || c == 0) ? i : i + 1;
            if (end == label_start && !(c == 0 && i > 0 && input[i - 1] == '.')) {
                teb_set_last_error(ERROR_INVALID_PARAMETER);
                return 0;
            }
            if ((flags & 2) && end > label_start &&
                (input[label_start] == '-' || input[end - 1] == '-')) {
                teb_set_last_error(ERROR_INVALID_PARAMETER);
                return 0;
            }
            if (decode && end - label_start >= 4 &&
                (input[label_start] == 'x' || input[label_start] == 'X') &&
                (input[label_start + 1] == 'n' || input[label_start + 1] == 'N') &&
                input[label_start + 2] == '-' && input[label_start + 3] == '-') {
                teb_set_last_error(50); // Punycode decoding is not implemented.
                return 0;
            }
            label_start = i + 1;
        }
    }
    if (!output_cap) return input_len;
    if (output_cap < input_len) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    for (i32 i = 0; i < input_len; ++i) {
        u16 c = input[i];
        output[i] = c >= 'A' && c <= 'Z' ? (u16)(c + ('a' - 'A')) : c;
    }
    return input_len;
}

i32 MEW4GAPI IdnToAscii(u32 flags, const u16* input, i32 input_len, u16* output, i32 output_cap) {
    return idn_ascii(flags, input, input_len, output, output_cap, false);
}

i32 MEW4GAPI IdnToUnicode(u32 flags, const u16* input, i32 input_len, u16* output, i32 output_cap) {
    return idn_ascii(flags, input, input_len, output, output_cap, true);
}

i32 MEW4GAPI IdnToNameprepUnicode(u32 flags, const u16* input, i32 input_len,
                                u16* output, i32 output_cap) {
    return idn_ascii(flags, input, input_len, output, output_cap, false);
}

// Normalization forms accepted by NormalizeString: 1 NFC, 2 NFD, 5 NFKC,
// 6 NFKD. The other NORM_FORM values are script-specific and rejected.
static bool normalization_flags(i32 form, u32* flags) {
    switch (form) {
    case 1: *flags = unicode::kCompose; break;
    case 2: *flags = unicode::kDecompose; break;
    case 5: *flags = unicode::kCompat | unicode::kCompose; break;
    case 6: *flags = unicode::kCompat | unicode::kDecompose; break;
    default:
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return false;
    }
    return true;
}

// Resolves cchSrc, which counts the terminator when it is -1. The normalized
// length then includes that terminator as well.
static bool normalization_length(const u16* src, i32* len) {
    if (!src || *len == 0 || *len < -1) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return false;
    }
    if (*len == -1)
        *len = string_len_w(src);
    return true;
}

BOOL MEW4GAPI IsNormalizedString(i32 form, const u16* str, i32 len) {
    u32 flags = 0;
    if (!normalization_flags(form, &flags)) return FALSE_;
    if (!normalization_length(str, &len)) return FALSE_;
    i32 need = unicode::map(str, len, nullptr, 0, flags);
    if (need < 0) {
        teb_set_last_error(1113); // ERROR_NO_UNICODE_TRANSLATION
        return FALSE_;
    }
    if (need != len) {
        teb_set_last_error(0);
        return FALSE_;
    }
    u16* normalized = (u16*)malloc(((usize)need + 1) * sizeof(u16));
    if (!normalized) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    unicode::map(str, len, normalized, need, flags);
    bool same = memcmp(normalized, str, (usize)need * sizeof(u16)) == 0;
    free(normalized);
    teb_set_last_error(0);
    return same ? TRUE_ : FALSE_;
}

i32 MEW4GAPI NormalizeString(i32 form, const u16* src, i32 src_len, u16* dst, i32 dst_cap) {
    u32 flags = 0;
    if (dst_cap < 0 || (dst_cap && !dst)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (!normalization_flags(form, &flags)) return 0;
    bool nul_terminated = src_len < 0;
    if (!normalization_length(src, &src_len)) return 0;
    i32 need = unicode::map(src, src_len, nullptr, 0, flags);
    if (need < 0) {
        teb_set_last_error(1113); // ERROR_NO_UNICODE_TRANSLATION
        return 0;
    }
    i32 total = need + (nul_terminated ? 1 : 0);
    if (!dst_cap) return total;
    if (dst_cap < total) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return -total;
    }
    unicode::map(src, src_len, dst, dst_cap, flags);
    if (nul_terminated) dst[need] = 0;
    return total;
}

} // extern "C"

extern "C" BOOL MEW4GAPI SystemFunction036(void* buffer, u32 len);
extern "C" u32 MEW4GAPI FlsGetValue2(u32 index);
extern "C" u32 MEW4GAPI GetTempPath2A(u32 size, char* buf);
extern "C" u32 MEW4GAPI GetTempPath2W(u32 size, u16* buf);

extern "C" i32 MEW4GAPI AppPolicyGetThreadInitializationType(u32 process_token, u32* policy) {
    (void)process_token;
    if (!policy)
        return (i32)ERROR_INVALID_PARAMETER;
    *policy = 0; // AppPolicyThreadInitializationType_None
    return 0;    // ERROR_SUCCESS
}

extern "C" i32 MEW4GAPI AppPolicyGetProcessTerminationMethod(u32 process_token, u32* policy) {
    (void)process_token;
    if (!policy)
        return (i32)ERROR_INVALID_PARAMETER;
    *policy = 0; // AppPolicyProcessTerminationMethod_ExitProcess
    return 0;    // ERROR_SUCCESS
}

static const ModuleExport g_kernelbase_exports[] = {
    // api-ms-win-security-systemfunctions-l1-1-0 forwards SystemFunction036
    // (RtlGenRandom) here on some routes; DFEngine's std::random_device
    // resolves it through that API set, and without it throws
    // "invalid random_device value" -> terminate -> abort at 0x100E4D3B.
    {"SystemFunction036", 0, (void*)(uptr)&SystemFunction036, nullptr},
    {"FlsAlloc", 0, (void*)(uptr)&FlsAlloc, nullptr},
    {"FlsFree", 0, (void*)(uptr)&FlsFree, nullptr},
    {"FlsGetValue", 0, (void*)(uptr)&FlsGetValue, nullptr},
    {"FlsGetValue2", 0, (void*)(uptr)&FlsGetValue2, nullptr},
    {"FlsSetValue", 0, (void*)(uptr)&FlsSetValue, nullptr},
    {"GetTempPath2A", 0, (void*)(uptr)&GetTempPath2A, nullptr},
    {"GetTempPath2W", 0, (void*)(uptr)&GetTempPath2W, nullptr},
    {"AppPolicyGetThreadInitializationType", 0,
     (void*)(uptr)&AppPolicyGetThreadInitializationType, nullptr},
    {"AppPolicyGetProcessTerminationMethod", 0,
     (void*)(uptr)&AppPolicyGetProcessTerminationMethod, nullptr},
    {"GetCurrentPackageId", 0, (void*)(uptr)&GetCurrentPackageId, nullptr},
    {"EncodePointer", 0, (void*)(uptr)&EncodePointer, nullptr},
    {"DecodePointer", 0, (void*)(uptr)&DecodePointer, nullptr},
    {"SystemTimeToFileTime", 0, (void*)(uptr)&SystemTimeToFileTime, nullptr},
    {"FileTimeToSystemTime", 0, (void*)(uptr)&FileTimeToSystemTime, nullptr},
    {"FileTimeToDosDateTime", 0, (void*)(uptr)&FileTimeToDosDateTime, nullptr},
    {"DosDateTimeToFileTime", 0, (void*)(uptr)&DosDateTimeToFileTime, nullptr},
    {"GetTimeZoneInformation", 0, (void*)(uptr)&GetTimeZoneInformation, nullptr},
    {"SystemTimeToTzSpecificLocalTime", 0,
     (void*)(uptr)&SystemTimeToTzSpecificLocalTime, nullptr},
    {"GetLocaleInfoA", 0, (void*)(uptr)&GetLocaleInfoA, nullptr},
    {"GetLocaleInfoW", 0, (void*)(uptr)&GetLocaleInfoW, nullptr},
    {"IdnToAscii", 0, (void*)(uptr)&IdnToAscii, nullptr},
    {"IdnToUnicode", 0, (void*)(uptr)&IdnToUnicode, nullptr},
    {"IdnToNameprepUnicode", 0, (void*)(uptr)&IdnToNameprepUnicode, nullptr},
    {"IsNormalizedString", 0, (void*)(uptr)&IsNormalizedString, nullptr},
    {"NormalizeString", 0, (void*)(uptr)&NormalizeString, nullptr},
};

void kernelbase_init(void) {
    const char* modules[] = {"kernelbase.dll", "kernel32.dll"};
    for (u32 mi = 0; mi < ARRAY_SIZE(modules); mi++) {
        Module* m = module_find(modules[mi]);
        if (!m)
            continue;
        // Use module_add_export (not set): the generated kernelbase manifest
        // lacks SystemFunction036/GetLocaleInfoW, and set silently skips
        // missing names. Without SystemFunction036, DFEngine's manual
        // api-ms-win-security-systemfunctions -> kernelbase resolution fails
        // and std::random_device aborts at 0x100E4D3B (int 0x29).
        u32 installed = 0;
        for (u32 i = 0; i < (u32)ARRAY_SIZE(g_kernelbase_exports); i++)
            installed += module_add_export(m, g_kernelbase_exports[i].name,
                                           g_kernelbase_exports[i].fn);
        LOG_DEBUG("%s: installed %u kernelbase exports", modules[mi], installed);
    }
}
