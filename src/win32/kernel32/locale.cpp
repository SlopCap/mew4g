#include "win32/kernel32/internal.h"

extern "C" {

// ---------------------------------------------------------------------------
// Locale, date/time formatting, atoms, heap and temp files
// ---------------------------------------------------------------------------

static __thread u32 g_thread_locale = 0x0409;

const char* k_months[12] = {"January", "February", "March", "April", "May",
                                   "June", "July", "August", "September", "October",
                                   "November", "December"};
const char* k_days[7] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday",
                                "Friday", "Saturday"};

u32 MEW4GAPI GetThreadLocale(void) {
    return g_thread_locale;
}

BOOL MEW4GAPI SetThreadLocale(u32 locale) {
    if (!locale || locale == 0xffffffffu) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    g_thread_locale = locale;
    return TRUE_;
}

u32 MEW4GAPI ConvertDefaultLocale(u32 locale) {
    if (locale == 0 || locale == 0x0400)
        return 0x0409;
    return locale;
}

BOOL MEW4GAPI IsValidLocale(u32 locale, u32 flags) {
    (void)flags;
    return locale != 0xffffffffu ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI EnumSystemLocalesA(u32 proc, u32 flags) {
    (void)flags;
    if (!proc)
        return FALSE_;
    static const char* locales[] = {"00000409", "00000809", "00000c09", "00001009",
                                    "00000407", "0000040c", "00000410", "00000411"};
    typedef BOOL(MEW4GAPI* LocaleFn)(const char*);
    GuestCallFp fp;
    for (u32 i = 0; i < ARRAY_SIZE(locales); i++) {
        if (!((LocaleFn)(uptr)proc)(locales[i]))
            return TRUE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI EnumSystemLocalesEx(u32 proc, u32 flags, u32 lparam, u32 reserved) {
    (void)flags;
    (void)reserved;
    if (!proc)
        return FALSE_;
    // The callback receives the name in the modern BCP-47 form and the locale
    // category (LOCALE_WINDOWS) for each entry.
    static const u16* const locales[] = {
        (const u16*)u"en-US", (const u16*)u"en-GB", (const u16*)u"en-AU",
        (const u16*)u"en-CA", (const u16*)u"de-DE", (const u16*)u"fr-FR",
        (const u16*)u"it-IT", (const u16*)u"ja-JP",
    };
    typedef BOOL(MEW4GAPI* LocaleExFn)(const u16*, u32, u32);
    GuestCallFp fp;
    for (u32 i = 0; i < ARRAY_SIZE(locales); i++) {
        if (!((LocaleExFn)(uptr)proc)(locales[i], 0x1 /* LOCALE_WINDOWS */, lparam))
            return TRUE_;
    }
    return TRUE_;
}

static void append_str(char* out, usize cap, usize* at, const char* s) {
    usize n = strlen(s);
    if (*at + n >= cap)
        n = cap > *at ? cap - *at - 1 : 0;
    memcpy(out + *at, s, n);
    *at += n;
}

static void append_num2(char* out, usize cap, usize* at, u32 v) {
    char tmp[3] = {(char)('0' + (v / 10) % 10), (char)('0' + v % 10), 0};
    append_str(out, cap, at, tmp);
}

static u32 date_format_a(u32 flags, const SYSTEMTIME* st, const char* fmt, char* out,
                         u32 cap) {
    char tmp[256];
    usize at = 0;
    const char* pattern = fmt;
    if (!pattern)
        pattern = (flags & 0x2) ? "dddd, MMMM d, yyyy" : "MM/dd/yyyy";
    for (const char* p = pattern; *p && at + 8 < sizeof(tmp);) {
        if (*p == 'd' && p[1] == 'd' && p[2] == 'd' && p[3] == 'd') {
            append_str(tmp, sizeof(tmp), &at, k_days[st->wDayOfWeek % 7]);
            p += 4;
        } else if (*p == 'd' && p[1] == 'd' && p[2] == 'd') {
            char d[4];
            memcpy(d, k_days[st->wDayOfWeek % 7], 3);
            d[3] = 0;
            append_str(tmp, sizeof(tmp), &at, d);
            p += 3;
        } else if (*p == 'd' && p[1] == 'd') {
            append_num2(tmp, sizeof(tmp), &at, st->wDay);
            p += 2;
        } else if (*p == 'd') {
            char b[8];
            snprintf(b, sizeof(b), "%u", st->wDay);
            append_str(tmp, sizeof(tmp), &at, b);
            p++;
        } else if (*p == 'M' && p[1] == 'M' && p[2] == 'M' && p[3] == 'M') {
            u32 mi = (st->wMonth >= 1 && st->wMonth <= 12) ? (u32)(st->wMonth - 1) : 0u;
            append_str(tmp, sizeof(tmp), &at, k_months[mi]);
            p += 4;
        } else if (*p == 'M' && p[1] == 'M' && p[2] == 'M') {
            u32 mi = (st->wMonth >= 1 && st->wMonth <= 12) ? (u32)(st->wMonth - 1) : 0u;
            char m[4];
            memcpy(m, k_months[mi], 3);
            m[3] = 0;
            append_str(tmp, sizeof(tmp), &at, m);
            p += 3;
        } else if (*p == 'M' && p[1] == 'M') {
            append_num2(tmp, sizeof(tmp), &at, st->wMonth);
            p += 2;
        } else if (*p == 'M') {
            char b[8];
            snprintf(b, sizeof(b), "%u", st->wMonth);
            append_str(tmp, sizeof(tmp), &at, b);
            p++;
        } else if (*p == 'y' && p[1] == 'y' && p[2] == 'y' && p[3] == 'y') {
            char b[16];
            snprintf(b, sizeof(b), "%04u", st->wYear);
            append_str(tmp, sizeof(tmp), &at, b);
            p += 4;
        } else if (*p == 'y' && p[1] == 'y') {
            append_num2(tmp, sizeof(tmp), &at, st->wYear % 100);
            p += 2;
        } else if (*p == '\'') {
            append_str(tmp, sizeof(tmp), &at, "'");
            p++;
        } else {
            char b[2] = {*p, 0};
            append_str(tmp, sizeof(tmp), &at, b);
            p++;
        }
    }
    tmp[at] = 0;
    u32 need = (u32)at + 1;
    if (cap == 0)
        return need;
    if (!out || cap < need) {
        teb_set_last_error(out ? ERROR_INSUFFICIENT_BUFFER : ERROR_INVALID_PARAMETER);
        return 0;
    }
    memcpy(out, tmp, need);
    return need;
}

extern "C" void MEW4GAPI GetLocalTime(SYSTEMTIME* out);

u32 MEW4GAPI GetDateFormatA(u32 locale, u32 flags, const SYSTEMTIME* st,
                            const char* fmt, char* out, u32 cap) {
    (void)locale;
    SYSTEMTIME now = {};
    if (!st) {
        GetLocalTime(&now);
        st = &now;
    }
    return date_format_a(flags, st, fmt, out, cap);
}

u32 MEW4GAPI GetDateFormatW(u32 locale, u32 flags, const SYSTEMTIME* st,
                            const u16* fmt, u16* out, u32 cap) {
    SYSTEMTIME now = {};
    if (!st) {
        GetLocalTime(&now);
        st = &now;
    }
    char f[128];
    if (fmt)
        utf16_to_utf8(fmt, -1, f, sizeof(f));
    char tmp[256];
    u32 n = GetDateFormatA(locale, flags, st, fmt ? f : nullptr, tmp, sizeof(tmp));
    if (!n)
        return 0;
    i32 need = utf8_to_utf16(tmp, -1, nullptr, 0) + 1;
    if (cap == 0)
        return (u32)need;
    if (!out || cap < (u32)need) {
        teb_set_last_error(out ? ERROR_INSUFFICIENT_BUFFER : ERROR_INVALID_PARAMETER);
        return 0;
    }
    utf8_to_utf16(tmp, -1, out, (i32)cap);
    return (u32)need;
}

u32 MEW4GAPI GetDateFormatEx(const u16* locale, u32 flags, const SYSTEMTIME* st,
                             const u16* fmt, u16* out, i32 cap, const u16* calendar) {
    (void)locale; (void)calendar;
    if (cap < 0) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    SYSTEMTIME now = {};
    if (!st) {
        GetLocalTime(&now);
        st = &now;
    }
    char f[128];
    const char* pattern = nullptr;
    if (fmt) {
        utf16_to_utf8(fmt, -1, f, sizeof(f));
        pattern = f;
    }
    char tmp[256];
    u32 n = date_format_a(flags, st, pattern, tmp, sizeof(tmp));
    if (!n)
        return 0;
    i32 need = utf8_to_utf16(tmp, -1, nullptr, 0) + 1;
    if (cap == 0)
        return (u32)need;
    if (!out || cap < need) {
        teb_set_last_error(out ? ERROR_INSUFFICIENT_BUFFER : ERROR_INVALID_PARAMETER);
        return 0;
    }
    utf8_to_utf16(tmp, -1, out, cap);
    return (u32)need;
}

static u32 time_format_a(u32 flags, const SYSTEMTIME* st, const char* fmt, char* out,
                         u32 cap) {
    (void)flags;
    char tmp[64];
    if (!fmt)
        snprintf(tmp, sizeof(tmp), "%02u:%02u:%02u", st->wHour, st->wMinute, st->wSecond);
    else {
        usize at = 0;
        u32 h12 = st->wHour % 12;
        if (h12 == 0) h12 = 12;
        for (const char* p = fmt; *p && at + 4 < sizeof(tmp);) {
            if (p[0] == 'H' && p[1] == 'H') {
                append_num2(tmp, sizeof(tmp), &at, st->wHour);
                p += 2;
            } else if (p[0] == 'H') {
                char b[8];
                snprintf(b, sizeof(b), "%u", st->wHour);
                append_str(tmp, sizeof(tmp), &at, b);
                p++;
            } else if (p[0] == 'h' && p[1] == 'h') {
                append_num2(tmp, sizeof(tmp), &at, h12);
                p += 2;
            } else if (p[0] == 'h') {
                char b[8];
                snprintf(b, sizeof(b), "%u", h12);
                append_str(tmp, sizeof(tmp), &at, b);
                p++;
            } else if (p[0] == 'm' && p[1] == 'm') {
                append_num2(tmp, sizeof(tmp), &at, st->wMinute);
                p += 2;
            } else if (p[0] == 'm') {
                char b[8];
                snprintf(b, sizeof(b), "%u", st->wMinute);
                append_str(tmp, sizeof(tmp), &at, b);
                p++;
            } else if (p[0] == 's' && p[1] == 's') {
                append_num2(tmp, sizeof(tmp), &at, st->wSecond);
                p += 2;
            } else if (p[0] == 's') {
                char b[8];
                snprintf(b, sizeof(b), "%u", st->wSecond);
                append_str(tmp, sizeof(tmp), &at, b);
                p++;
            } else if (p[0] == 't' && p[1] == 't') {
                append_str(tmp, sizeof(tmp), &at, st->wHour < 12 ? "AM" : "PM");
                p += 2;
            } else if (p[0] == 't') {
                append_str(tmp, sizeof(tmp), &at, st->wHour < 12 ? "A" : "P");
                p++;
            } else {
                char b[2] = {*p, 0};
                append_str(tmp, sizeof(tmp), &at, b);
                p++;
            }
        }
        tmp[at] = 0;
    }
    u32 n = (u32)strlen(tmp) + 1;
    if (cap == 0)
        return n;
    if (!out || cap < n) {
        teb_set_last_error(out ? ERROR_INSUFFICIENT_BUFFER : ERROR_INVALID_PARAMETER);
        return 0;
    }
    memcpy(out, tmp, n);
    return n;
}

u32 MEW4GAPI GetTimeFormatA(u32 locale, u32 flags, const SYSTEMTIME* st,
                            const char* fmt, char* out, u32 cap) {
    (void)locale;
    SYSTEMTIME now = {};
    if (!st) {
        GetLocalTime(&now);
        st = &now;
    }
    return time_format_a(flags, st, fmt, out, cap);
}

u32 MEW4GAPI GetTimeFormatEx(const u16* locale, u32 flags, const SYSTEMTIME* st,
                             const u16* fmt, u16* out, i32 cap) {
    (void)locale;
    if (cap < 0) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    SYSTEMTIME now = {};
    if (!st) {
        GetLocalTime(&now);
        st = &now;
    }
    char f[128];
    const char* pattern = nullptr;
    if (fmt) {
        utf16_to_utf8(fmt, -1, f, sizeof(f));
        pattern = f;
    }
    char tmp[128];
    u32 n = time_format_a(flags, st, pattern, tmp, sizeof(tmp));
    if (!n)
        return 0;
    i32 need = utf8_to_utf16(tmp, -1, nullptr, 0) + 1;
    if (cap == 0)
        return (u32)need;
    if (!out || cap < need) {
        teb_set_last_error(out ? ERROR_INSUFFICIENT_BUFFER : ERROR_INVALID_PARAMETER);
        return 0;
    }
    utf8_to_utf16(tmp, -1, out, cap);
    return (u32)need;
}

u32 MEW4GAPI GetTimeFormatW(u32 locale, u32 flags, const SYSTEMTIME* st,
                            const u16* fmt, u16* out, u32 cap) {
    SYSTEMTIME now = {};
    if (!st) {
        GetLocalTime(&now);
        st = &now;
    }
    char f[128];
    if (fmt)
        utf16_to_utf8(fmt, -1, f, sizeof(f));
    char tmp[128];
    u32 n = GetTimeFormatA(locale, flags, st, fmt ? f : nullptr, tmp, sizeof(tmp));
    if (!n)
        return 0;
    i32 need = utf8_to_utf16(tmp, -1, nullptr, 0) + 1;
    if (cap == 0)
        return (u32)need;
    if (!out || cap < (u32)need) {
        teb_set_last_error(out ? ERROR_INSUFFICIENT_BUFFER : ERROR_INVALID_PARAMETER);
        return 0;
    }
    utf8_to_utf16(tmp, -1, out, (i32)cap);
    return (u32)need;
}

Atom_ g_atoms[128];
u16 g_next_atom = 0xC000;
mew4g_mutex_t g_atoms_lock = MEW4G_MUTEX_INITIALIZER;

bool atom_name_eq(const u16* a, const u16* b) {
    while (*a && *b) {
        u16 ca = *a++;
        u16 cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (u16)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (u16)(cb + ('a' - 'A'));
        if (ca != cb)
            return false;
    }
    return *a == *b;
}

u16 MEW4GAPI GlobalAddAtomW(const u16* name) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if ((uptr)name <= 0xffffu) {
        u16 atom = (u16)(uptr)name;
        if (atom == 0 || atom >= 0xC000u) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        return atom;
    }
    if (!*name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    mew4g_mutex_lock(&g_atoms_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_atoms); i++) {
        if (g_atoms[i].used && atom_name_eq(g_atoms[i].name, name)) {
            g_atoms[i].refs++;
            u16 res = g_atoms[i].atom;
            mew4g_mutex_unlock(&g_atoms_lock);
            return res;
        }
    }
    for (u32 i = 0; i < ARRAY_SIZE(g_atoms); i++) {
        if (!g_atoms[i].used) {
            g_atoms[i].used = true;
            if (g_next_atom < 0xC000u)
                g_next_atom = 0xC000u;
            g_atoms[i].atom = g_next_atom++;
            g_atoms[i].refs = 1;
            usize n = 0;
            while (name[n] && n + 1 < ARRAY_SIZE(g_atoms[i].name)) {
                g_atoms[i].name[n] = name[n];
                n++;
            }
            g_atoms[i].name[n] = 0;
            u16 res = g_atoms[i].atom;
            mew4g_mutex_unlock(&g_atoms_lock);
            return res;
        }
    }
    mew4g_mutex_unlock(&g_atoms_lock);
    teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return 0;
}

u16 MEW4GAPI GlobalFindAtomW(const u16* name) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if ((uptr)name <= 0xffffu) {
        u16 atom = (u16)(uptr)name;
        if (atom == 0 || atom >= 0xC000u) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        return atom;
    }
    mew4g_mutex_lock(&g_atoms_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_atoms); i++) {
        if (g_atoms[i].used && atom_name_eq(g_atoms[i].name, name)) {
            u16 res = g_atoms[i].atom;
            mew4g_mutex_unlock(&g_atoms_lock);
            return res;
        }
    }
    mew4g_mutex_unlock(&g_atoms_lock);
    teb_set_last_error(ERROR_FILE_NOT_FOUND);
    return 0;
}

u16 MEW4GAPI GlobalDeleteAtom(u16 atom) {
    if (atom < 0xC000u)
        return 0;
    mew4g_mutex_lock(&g_atoms_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_atoms); i++) {
        if (g_atoms[i].used && g_atoms[i].atom == atom) {
            if (--g_atoms[i].refs == 0)
                g_atoms[i].used = false;
            mew4g_mutex_unlock(&g_atoms_lock);
            return 0;
        }
    }
    mew4g_mutex_unlock(&g_atoms_lock);
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return atom;
}

SIZE_T MEW4GAPI GlobalSize(void* mem) {
    if (!mem) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    usize size = 0;
    if (global_size_find(mem, &size))
        return (SIZE_T)size;
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return 0;
}

void* MEW4GAPI GlobalHandle(const void* mem) {
    return (void*)mem;
}

u32 MEW4GAPI GlobalFlags(const void* mem) {
    if (!mem)
        return 0;
    u32 flags = 0, locks = 0;
    mew4g_mutex_lock(&g_global_sizes_lock);
    for (GlobalSizeNode* n = g_global_sizes; n; n = n->next) {
        if (n->ptr == mem) {
            flags = n->flags;
            locks = n->locks;
            break;
        }
    }
    mew4g_mutex_unlock(&g_global_sizes_lock);
    // Low byte is the lock count; allocation-only bits such as GMEM_ZEROINIT
    // are not reported.
    return (flags & 0xffffff00u) | (locks & 0xffu);
}

void* MEW4GAPI GlobalReAlloc(void* mem, SIZE_T bytes, u32 flags) {
    if (!mem) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return nullptr;
    }
    usize old = 0;
    if (!global_size_find(mem, &old)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return nullptr;
    }
    if (!bytes) {
        // GMEM_MOVEABLE discards the block but keeps the handle valid for
        // GlobalFree/LocalFree; LocalDiscard is exactly this call. Only a
        // fixed block is released by a zero-size reallocation.
        if (flags & 0x0002u) {
            global_size_replace(mem, mem, 0);
            return mem;
        }
        global_size_forget(mem);
        free(mem);
        return nullptr;
    }
    void* n = realloc(mem, bytes);
    if (!n) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    global_size_replace(mem, n, (usize)bytes);
    if ((flags & 0x40) && bytes > old)
        memset((u8*)n + old, 0, (usize)bytes - old);
    return n;
}

void* MEW4GAPI LocalReAlloc(void* mem, SIZE_T bytes, u32 flags) {
    return GlobalReAlloc(mem, bytes, flags);
}

u32 MEW4GAPI HeapCompact(u32 heap, u32 flags) {
    (void)flags;
    mew4g_mutex_lock(&g_private_heaps_lock);
    bool valid_heap = heap == g_default_heap || private_heap_find(heap);
    mew4g_mutex_unlock(&g_private_heaps_lock);
    if (!valid_heap) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    heap_reclaim_empty();
    return 0x40000u; // slab chunk size
}

BOOL MEW4GAPI HeapValidate(u32 heap, u32 flags, const void* mem) {
    (void)flags;
    mew4g_mutex_lock(&g_private_heaps_lock);
    bool valid_heap = heap == g_default_heap || private_heap_find(heap);
    u32 owner = heap == g_default_heap ? 0 : heap;
    bool valid = valid_heap && (!mem || heap_owned(mem, owner));
    mew4g_mutex_unlock(&g_private_heaps_lock);
    return valid ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI HeapWalk(u32 heap, void* entry) {
    (void)heap; (void)entry;
    return FALSE_;
}

u32 MEW4GAPI GetTempFileNameA(const char* path, const char* prefix, u32 unique,
                              char* out) {
    if (!prefix || !out) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    char dir[260];
    dir[0] = 0;
    if (path && *path) {
        strncpy(dir, path, sizeof(dir) - 1);
        dir[sizeof(dir) - 1] = 0;
    } else {
        GetTempPathA(sizeof(dir), dir);
    }
    usize n = strlen(dir);
    while (n && (dir[n - 1] == '\\' || dir[n - 1] == '/'))
        dir[--n] = 0;
    char pre3[4];
    usize plen = 0;
    while (plen < 3 && prefix[plen]) {
        pre3[plen] = prefix[plen];
        plen++;
    }
    pre3[plen] = 0;
    if (unique != 0) {
        u32 id = unique & 0xffffu;
        if (!id) id = 1;
        char guest[640];
        snprintf(guest, sizeof(guest), "%s\\%s%04X.tmp", dir, pre3, id);
        if (strlen(guest) >= 260) {
            teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
            return 0;
        }
        strncpy(out, guest, 259);
        out[259] = 0;
        return id;
    }
    for (u32 id = 1; id <= 0xffffu; id++) {
        char guest[640];
        snprintf(guest, sizeof(guest), "%s\\%s%04X.tmp", dir, pre3, id);
        if (strlen(guest) >= 260) {
            teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
            return 0;
        }
        char host[1024];
        if (!vfs_resolve(guest, host, sizeof(host), true))
            continue;
        int fd = open(host, O_CREAT | O_EXCL | O_WRONLY, 0600);
        if (fd >= 0) {
            close(fd);
            strncpy(out, guest, 259);
            out[259] = 0;
            return id;
        }
        if (errno != EEXIST)
            break;
    }
    teb_set_last_error(183u); // ERROR_ALREADY_EXISTS
    return 0;
}

u32 MEW4GAPI GetTempFileNameW(const u16* path, const u16* prefix, u32 unique,
                              u16* out) {
    if (!prefix || !out) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    char p[512], pre[64] = "";
    if (path)
        utf16_to_utf8(path, -1, p, sizeof(p));
    utf16_to_utf8(prefix, -1, pre, sizeof(pre));
    char guest[260];
    u32 id = GetTempFileNameA(path ? p : nullptr, pre, unique, guest);
    if (!id)
        return 0;
    utf8_to_utf16(guest, -1, out, 260);
    return id;
}

u32 MEW4GAPI GetShortPathNameW(const u16* name, u16* out, u32 cap) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    char tmp[1024];
    utf16_to_utf8(name, -1, tmp, sizeof(tmp));
    char full[1024];
    char* fp = nullptr;
    if (!GetFullPathNameA(tmp, sizeof(full), full, &fp))
        return 0;
    i32 need = utf8_to_utf16(full, -1, nullptr, 0);
    if (!out || cap == 0 || cap <= (u32)need)
        return (u32)need + 1;
    utf8_to_utf16(full, -1, out, (i32)cap);
    return (u32)need;
}

BOOL MEW4GAPI GetDiskFreeSpaceW(const u16* directory, u32* spc, u32* bps,
                               u32* free_clusters, u32* total_clusters) {
    char tmp[1024];
    if (directory)
        utf16_to_utf8(directory, -1, tmp, sizeof(tmp));
    return GetDiskFreeSpaceA(directory ? tmp : nullptr, spc, bps, free_clusters,
                             total_clusters);
}

BOOL MEW4GAPI GetSystemPowerStatus(SYSTEM_POWER_STATUS_* status) {
    if (!status)
        return FALSE_;
    memset(status, 0, sizeof(*status));
    status->ACLineStatus = 1;      // online
    status->BatteryFlag = 128;     // no battery
    status->BatteryLifePercent = 255;
    status->BatteryLifeTime = 0xffffffffu;
    status->BatteryFullLifeTime = 0xffffffffu;
    return TRUE_;
}

BOOL MEW4GAPI IsDBCSLeadByteEx(u32 codepage, u8 ch) {
    switch (codepage) {
    case 932: return (ch >= 0x81 && ch <= 0x9f) || (ch >= 0xe0 && ch <= 0xfc);
    case 936: return ch >= 0x81 && ch <= 0xfe;
    case 949: return ch >= 0x81 && ch <= 0xfe;
    case 950: return ch >= 0x81 && ch <= 0xfe;
    case 1361: return (ch >= 0x84 && ch <= 0xd3) || (ch >= 0xd8 && ch <= 0xde) ||
                      (ch >= 0xe0 && ch <= 0xf9);
    default: return FALSE_;
    }
}

BOOL MEW4GAPI IsDBCSLeadByte(u8 ch) {
    (void)ch;
    return FALSE_; // ACP is CP1252 (single-byte)
}


} // extern "C"
