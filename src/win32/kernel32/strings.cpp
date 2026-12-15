#include "win32/kernel32/internal.h"

extern "C" {

i32 MEW4GAPI lstrcmpA(const char* a, const char* b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && (u8)*a == (u8)*b) { a++; b++; }
    return (i32)(u8)*a - (i32)(u8)*b;
}

i32 MEW4GAPI lstrcmpiA(const char* a, const char* b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && tolower((u8)*a) == tolower((u8)*b)) { a++; b++; }
    return (i32)tolower((u8)*a) - (i32)tolower((u8)*b);
}

i32 MEW4GAPI lstrcmpW(const u16* a, const u16* b) {
    if (!a) a = (const u16*)u"";
    if (!b) b = (const u16*)u"";
    while (*a && *a == *b) { a++; b++; }
    return (i32)*a - (i32)*b;
}

i32 MEW4GAPI lstrcmpiW(const u16* a, const u16* b) {
    if (!a) a = (const u16*)u"";
    if (!b) b = (const u16*)u"";
    return unicode::compare_fold(a, string_len_w(a), b, string_len_w(b));
}

char* MEW4GAPI lstrcpyA(char* dst, const char* src) {
    char* d = dst;
    if (!dst) return dst;
    if (!src) src = "";
    while ((*d++ = *src++)) {}
    return dst;
}

char* MEW4GAPI lstrcpynA(char* dst, const char* src, i32 n) {
    if (!dst || n <= 0) return dst;
    i32 i = 0;
    if (src) {
        for (; i < n - 1 && src[i]; i++)
            dst[i] = src[i];
    }
    dst[i] = 0;
    return dst;
}

char* MEW4GAPI lstrcatA(char* dst, const char* src) {
    if (!dst) return dst;
    char* d = dst + strlen(dst);
    if (!src) src = "";
    while ((*d++ = *src++)) {}
    return dst;
}

i32 MEW4GAPI lstrlenA(const char* s) {
    return string_len_a(s);
}

u16* MEW4GAPI lstrcpynW(u16* dst, const u16* src, i32 n) {
    if (!dst || n <= 0) return dst;
    i32 i = 0;
    if (src) {
        for (; i < n - 1 && src[i]; i++)
            dst[i] = src[i];
    }
    dst[i] = 0;
    return dst;
}

i32 MEW4GAPI lstrlenW(const u16* s) {
    return string_len_w(s);
}

static bool valid_utf8(const char* src, i32 length) {
    for (i32 i = 0; i < length;) {
        u8 c = (u8)src[i++];
        if (c < 0x80) continue;
        int count; u32 code; u32 minimum;
        if (c >= 0xc2 && c <= 0xdf) { count = 1; code = c & 0x1f; minimum = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { count = 2; code = c & 0x0f; minimum = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { count = 3; code = c & 7; minimum = 0x10000; }
        else return false;
        if (count > length - i) return false;
        while (count--) {
            u8 next = (u8)src[i++];
            if ((next & 0xc0) != 0x80) return false;
            code = (code << 6) | (next & 0x3f);
        }
        if (code < minimum || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff))
            return false;
    }
    return true;
}

i32 MEW4GAPI MultiByteToWideChar(u32 cp, u32 flags, const char* src, i32 src_len, u16* dst,
                               i32 dst_cap) {
    if (!src || !src_len || src_len < -1 || dst_cap < 0 || (!dst && dst_cap) ||
        (dst_cap && (const void*)src == (const void*)dst)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER); return 0;
    }
    if (cp == 0 || cp == 3) cp = 1252;   // CP_ACP / CP_THREAD_ACP
    else if (cp == 1) cp = 437;          // CP_OEMCP
    bool utf8 = cp == 65001;
    bool cp932 = cp == 932;
    if (!utf8 && !cp932 && !unicode::codepage_is_single_byte(cp)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER); return 0;
    }
    if ((utf8 && (flags & ~8u)) || (!utf8 && (flags & ~0x0fu))) {
        teb_set_last_error(1004); return 0;
    }
    i32 length = src_len == -1 ? (i32)strlen(src) + 1 : src_len;
    if (utf8 && (flags & 8) && !valid_utf8(src, length)) {
        teb_set_last_error(1113); return 0;
    }
    i32 need;
    if (utf8) {
        need = utf8_to_utf16(src, length, nullptr, 0);
    } else if (cp932) {
        need = unicode::cp932_to_utf16(src, length, nullptr, 0, (flags & 8u) != 0);
        if (need < 0) {
            teb_set_last_error(1113);
            return 0;
        }
    } else {
        need = length;
    }
    if (!dst_cap) return need;
    if (need > dst_cap) { teb_set_last_error(122); return 0; }
    if (utf8) {
        utf8_to_utf16(src, length, dst, dst_cap);
    } else if (cp932) {
        unicode::cp932_to_utf16(src, length, dst, dst_cap, false);
    } else {
        for (i32 i = 0; i < length; ++i)
            dst[i] = unicode::codepage_to_wide(cp, (u8)src[i]);
    }
    return need;
}

i32 MEW4GAPI WideCharToMultiByte(u32 cp, u32 flags, const u16* src, i32 src_len, char* dst,
                               i32 dst_cap, const char* def_char, BOOL* used_def) {
    if (!src || !src_len || src_len < -1 || dst_cap < 0 || (!dst && dst_cap) ||
        (dst_cap && (const void*)src == (const void*)dst)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER); return 0;
    }
    if (cp == 0 || cp == 3) cp = 1252;   // CP_ACP / CP_THREAD_ACP
    else if (cp == 1) cp = 437;          // CP_OEMCP
    bool utf8 = cp == 65001;
    bool cp932 = cp == 932;
    if (!utf8 && !cp932 && !unicode::codepage_is_single_byte(cp)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER); return 0;
    }
    constexpr u32 kWcSingleByteFlags = 0x0010u | 0x0020u | 0x0040u | 0x0200u | 0x0400u;
    if ((utf8 && (flags & ~0x80u)) || (!utf8 && (flags & ~kWcSingleByteFlags)) ||
        (utf8 && (def_char || used_def))) {
        teb_set_last_error((flags && ((utf8 && (flags & ~0x80u)) ||
                                     (!utf8 && (flags & ~kWcSingleByteFlags)))) ? 1004 : ERROR_INVALID_PARAMETER);
        return 0;
    }
    i32 length = src_len == -1 ? string_len_w(src) + 1 : src_len;
    if (utf8 && (flags & 0x80)) {
        for (i32 i = 0; i < length; ++i) {
            if (src[i] >= 0xd800 && src[i] <= 0xdbff) {
                if (i + 1 >= length || src[i + 1] < 0xdc00 || src[i + 1] > 0xdfff) {
                    teb_set_last_error(1113); return 0;
                }
                ++i;
            } else if (src[i] >= 0xdc00 && src[i] <= 0xdfff) {
                teb_set_last_error(1113); return 0;
            }
        }
    }
    bool default_used = false;
    i32 need;
    if (utf8) {
        need = utf16_to_utf8(src, length, nullptr, 0);
    } else if (cp932) {
        need = unicode::utf16_to_cp932(src, length, nullptr, 0, def_char, &default_used);
    } else {
        need = length;
        // Report whether the conversion would need the default character even
        // for a size-only query.
        for (i32 i = 0; i < length; ++i) {
            if (unicode::wide_to_codepage(cp, src[i]) < 0) {
                default_used = true;
                break;
            }
        }
    }
    if (used_def) *used_def = default_used ? TRUE_ : FALSE_;
    if (!dst_cap) return need;
    if (need > dst_cap) { teb_set_last_error(122); return 0; }
    if (utf8) {
        utf16_to_utf8(src, length, dst, dst_cap);
    } else if (cp932) {
        unicode::utf16_to_cp932(src, length, dst, dst_cap, def_char, nullptr);
    } else {
        for (i32 i = 0; i < length; ++i) {
            i32 c = unicode::wide_to_codepage(cp, src[i]);
            if (c < 0) c = def_char ? (u8)*def_char : '?';
            dst[i] = (char)c;
        }
    }
    return need;
}

// The TLS slot helpers are implemented in thread.cpp (with the documented
// index validation and last-error behaviour). Declared here only so this
// translation unit's export table can reference them; defining a second copy
// would make the effective implementation depend on link order.
u32 MEW4GAPI TlsAlloc(void);
BOOL MEW4GAPI TlsFree(u32 index);
void* MEW4GAPI TlsGetValue(u32 index);
BOOL MEW4GAPI TlsSetValue(u32 index, void* value);

// CRT startup helpers commonly imported by msvcr80.
LONG MEW4GAPI InterlockedIncrement(LONG* value) {
    return __atomic_add_fetch(value, 1, __ATOMIC_SEQ_CST);
}

LONG MEW4GAPI InterlockedDecrement(LONG* value) {
    return __atomic_sub_fetch(value, 1, __ATOMIC_SEQ_CST);
}

LONG MEW4GAPI InterlockedExchange(LONG* target, LONG value) {
    return __atomic_exchange_n(target, value, __ATOMIC_SEQ_CST);
}

LONG MEW4GAPI InterlockedExchangeAdd(LONG* target, LONG value) {
    return __atomic_fetch_add(target, value, __ATOMIC_SEQ_CST);
}

LONG MEW4GAPI InterlockedCompareExchange(LONG* target, LONG exchange, LONG comparand) {
    __atomic_compare_exchange_n(target, &comparand, exchange, false,
                                __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return comparand;
}

i64 MEW4GAPI InterlockedCompareExchange64(i64* target, i64 exchange, i64 comparand) {
    __atomic_compare_exchange_n(target, &comparand, exchange, false,
                                __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return comparand;
}

u32 MEW4GAPI SetHandleCount(u32 count) {
    return count;
}


BOOL MEW4GAPI IsBadStringPtrA(const char* ptr, u32 max) {
    (void)ptr; (void)max; return FALSE_;
}

BOOL MEW4GAPI IsBadStringPtrW(const u16* ptr, u32 max) {
    (void)ptr; (void)max; return FALSE_;
}

BOOL MEW4GAPI SetConsoleCtrlHandler(void* handler, BOOL add) {
    (void)handler; (void)add; return TRUE_;
}

u32 MEW4GAPI GetUserDefaultLocaleName(u16* name, i32 len) {
    if (!name || len < 6)
        return 0;
    const char* value = "en-US";
    utf8_to_utf16(value, -1, name, len);
    return 6;
}

u32 MEW4GAPI LocaleNameToLCID(const u16* name, u32 flags) {
    (void)name; (void)flags; return 0x0409;
}

static const char* locale_name_for_lcid(u32 lcid) {
    switch (lcid) {
    case 0x0409: return "en-US";
    case 0x0809: return "en-GB";
    case 0x0c09: return "en-AU";
    case 0x1009: return "en-CA";
    case 0x0407: return "de-DE";
    case 0x040c: return "fr-FR";
    case 0x0419: return "ru-RU";
    case 0x0411: return "ja-JP";
    default: return nullptr;
    }
}

i32 MEW4GAPI LCIDToLocaleName(u32 lcid, u16* name, i32 cap, u32 flags) {
    (void)flags;
    if (!lcid)
        lcid = 0x0409;
    const char* value = locale_name_for_lcid(lcid);
    if (!value) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    i32 need = (i32)strlen(value) + 1;
    if (!name || cap == 0)
        return need;
    if (cap < need) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    utf8_to_utf16(value, -1, name, cap);
    return need;
}

BOOL MEW4GAPI IsValidLocaleName(const u16* name) {
    if (!name || !*name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    static const char* names[] = {"en-US", "en-GB", "en-AU", "en-CA",
                                  "de-DE", "fr-FR", "ru-RU", "ja-JP"};
    char buf[128];
    utf16_to_utf8(name, -1, buf, sizeof(buf));
    for (u32 i = 0; i < ARRAY_SIZE(names); i++)
        if (strcasecmp(buf, names[i]) == 0)
            return TRUE_;
    return FALSE_;
}

u32 MEW4GAPI GetUserDefaultLCID(void) { return 0x0409; }
u32 MEW4GAPI GetSystemDefaultLCID(void) { return 0x0409; }

static bool is_console_handle(u32 h) {
    if (!h || h == kInvalidHandleValue)
        return false;
    if ((i32)h == -10 || (i32)h == -11 || (i32)h == -12)
        return true;
    FileObject* f = file_from_handle(h);
    return f && f->console;
}

BOOL MEW4GAPI GetConsoleMode(u32 console, u32* mode) {
    if (!is_console_handle(console)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!mode) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    *mode = 0x0003; // ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT
    return TRUE_;
}

BOOL MEW4GAPI SetConsoleMode(u32 console, u32 mode) {
    (void)mode;
    if (!is_console_handle(console)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI DisableThreadLibraryCalls(u32 module) {
    (void)module;
    return TRUE_;
}

u32 MEW4GAPI SetCriticalSectionSpinCount(u32 cs, u32 count) {
    (void)cs; (void)count; return count;
}

// Minimal SxS answer: mew4g has no side-by-side assembly store, so every
// lookup is treated as covered by the implicit process activation context.
// The VC8/VC9 CRT startup relies on this in its DllMain: it calls
// FindActCtxSectionStringW for its own DLL name and refuses to initialize
// (R6034) when the answer is negative, even for a private-deployment CRT
// next to the game executable. Callers that then compare the returned
// context data against the WinSxS directory pass because no module in this
// runtime lives under WinSxS.
static BOOL actctx_section_string(void* returned_data) {
    if (returned_data) {
        u32 cb = *(u32*)returned_data;
        if (!cb || cb > 0x100)
            cb = 0x20;
        memset(returned_data, 0, cb);
        *(u32*)returned_data = cb;
    }
    return TRUE_;
}

BOOL MEW4GAPI FindActCtxSectionStringW(u32 flags, void* extension, u32 section_id,
                                       const u16* string_to_find, void* returned_data) {
    (void)flags;
    (void)extension;
    (void)section_id;
    (void)string_to_find;
    return actctx_section_string(returned_data);
}

BOOL MEW4GAPI FindActCtxSectionStringA(u32 flags, void* extension, u32 section_id,
                                       const char* string_to_find, void* returned_data) {
    (void)flags;
    (void)extension;
    (void)section_id;
    (void)string_to_find;
    return actctx_section_string(returned_data);
}

BOOL MEW4GAPI FindActCtxSectionGUID(u32 flags, void* extension, u32 section_id,
                                    const void* guid_to_find, void* returned_data) {
    (void)guid_to_find;
    return actctx_section_string(returned_data);
}

BOOL MEW4GAPI IsValidCodePage(u32 codepage) {
    return codepage == 0 || codepage == 65001 || codepage == 932 ||
           codepage == 437 || codepage == 850 ||
           unicode::codepage_is_single_byte(codepage);
}

u32 MEW4GAPI GetLongPathNameW(const u16* short_path, u16* long_path, u32 length) {
    if (!short_path)
        return 0;
    u32 needed = 0;
    while (short_path[needed])
        needed++;
    if (!long_path || length <= needed) {
        if (long_path && length)
            long_path[0] = 0;
        return needed + 1;
    }
    for (u32 i = 0; i <= needed; i++)
        long_path[i] = short_path[i];
    return needed;
}

u32 MEW4GAPI GetLongPathNameA(const char* short_path, char* long_path, u32 length) {
    if (!short_path)
        return 0;
    u32 needed = (u32)strlen(short_path);
    if (!long_path || length <= needed) {
        if (long_path && length)
            long_path[0] = 0;
        return needed + 1;
    }
    memcpy(long_path, short_path, needed + 1);
    return needed;
}

BOOL MEW4GAPI GetStringTypeW(u32 info, const u16* src, i32 count, u16* out) {
    if (!src || !out || count < -1)
        return FALSE_;
    if (info != 1 && info != 2)
        return FALSE_;
    i32 n = count == -1 ? -1 : count;
    for (i32 i = 0; n < 0 || i < n;) {
        if (n < 0 && src[i] == 0)
            break;
        i32 units = 1;
        u32 cp = unicode::cp_at(src, n < 0 ? i + 2 : n, i, &units);
        u16 type = 0;
        if (info == 1) {
            if (unicode::is_upper(cp)) type |= 0x0001;
            if (unicode::is_lower(cp)) type |= 0x0002;
            if (unicode::is_digit(cp)) type |= 0x0004;
            if (unicode::is_space(cp)) type |= 0x0008;
            if (unicode::is_punct(cp)) type |= 0x0010;
            if (unicode::is_cntrl(cp)) type |= 0x0020;
            if (cp == ' ' || cp == '\t') type |= 0x0040;
            if (unicode::is_xdigit(cp)) type |= 0x0080;
            if (unicode::is_alpha(cp)) type |= 0x0100;
        }
        // A surrogate pair is two WCHARs: classify both, as Windows does.
        out[i] = type;
        if (units == 2)
            out[i + 1] = type;
        i += units;
    }
    return TRUE_;
}

BOOL MEW4GAPI GetStringTypeA(u32 locale, u32 info, const char* src, i32 count, u16* out) {
    (void)locale;
    if (!src || !out || count < -1)
        return FALSE_;
    if (info != 1 && info != 2)
        return FALSE_;
    i32 n = count == -1 ? -1 : count;
    for (i32 i = 0; n < 0 || i < n; i++) {
        unsigned char ch = (unsigned char)src[i];
        if (n < 0 && ch == 0)
            break;
        u16 type = 0;
        if (info == 1) {
            if (isupper(ch)) type |= 0x0001;
            if (islower(ch)) type |= 0x0002;
            if (isdigit(ch)) type |= 0x0004;
            if (isspace(ch)) type |= 0x0008;
            if (ispunct(ch)) type |= 0x0010;
            if (iscntrl(ch)) type |= 0x0020;
            if (ch == ' ' || ch == '\t') type |= 0x0040;
            if (isxdigit(ch)) type |= 0x0080;
            if (isalpha(ch)) type |= 0x0100;
        }
        out[i] = type;
    }
    return TRUE_;
}

i32 MEW4GAPI LCMapStringW(u32 locale, u32 flags, const u16* src, i32 count,
                        u16* dst, i32 dst_len) {
    (void)locale;
    if (!src || dst_len < 0) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    i32 n = count == -1 ? -1 : count;
    i32 need = 0;
    while (n < 0 ? src[need] != 0 : need < n)
        need++;
    if (flags & 0x00000400u) { // LCMAP_SORTKEY: dst is a byte key buffer
        // The collation flags are the NORM_* bits, which share the Win32 values
        // with unicode::CollateFlag.
        i32 key_len = unicode::collation_key(src, need, nullptr, 0, flags & 0x08031007u);
        if (key_len < 0) {
            teb_set_last_error(1113); // ERROR_NO_UNICODE_TRANSLATION
            return 0;
        }
        if (dst_len == 0)
            return key_len;
        if (!dst || dst_len < key_len) {
            teb_set_last_error(dst ? ERROR_INSUFFICIENT_BUFFER : ERROR_INVALID_PARAMETER);
            return 0;
        }
        unicode::collation_key(src, need, (u8*)dst, dst_len, flags & 0x08031007u);
        return key_len;
    }
    u32 map_flags = 0;
    if (flags & 0x00000100) map_flags |= unicode::kLower; // LCMAP_LOWERCASE
    if (flags & 0x00000200) map_flags |= unicode::kUpper; // LCMAP_UPPERCASE
    i32 mapped_len = unicode::map(src, need, nullptr, 0, map_flags);
    if (mapped_len < 0) {
        teb_set_last_error(1113); // ERROR_NO_UNICODE_TRANSLATION
        return 0;
    }
    i32 total = mapped_len + (count == -1 ? 1 : 0);
    if (dst_len == 0)
        return total;
    if (!dst || dst_len < total) {
        if (dst && dst_len > 0)
            dst[0] = 0;
        teb_set_last_error(dst ? ERROR_INSUFFICIENT_BUFFER : ERROR_INVALID_PARAMETER);
        return 0;
    }
    unicode::map(src, need, dst, dst_len, map_flags);
    if (count == -1)
        dst[mapped_len] = 0;
    return total;
}

i32 MEW4GAPI LCMapStringA(u32 locale, u32 flags, const char* src, i32 count,
                        char* dst, i32 dst_len) {
    (void)locale;
    if (!src || dst_len < 0) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    i32 n = count == -1 ? -1 : count;
    i32 need = 0;
    while (n < 0 ? src[need] != 0 : need < n)
        need++;
    if (flags & 0x00000400u) { // LCMAP_SORTKEY: return raw key bytes
        i32 wlen = MultiByteToWideChar(1252, 0, src, need, nullptr, 0);
        if (wlen < 0) {
            teb_set_last_error(1113);
            return 0;
        }
        u16* wide = (u16*)malloc(((usize)wlen + 1) * 2);
        if (!wide) {
            teb_set_last_error(8);
            return 0;
        }
        if (wlen)
            MultiByteToWideChar(1252, 0, src, need, wide, wlen);
        i32 key_len = unicode::collation_key(wide, wlen, nullptr, 0, flags & 0x08031007u);
        if (key_len < 0) {
            free(wide);
            teb_set_last_error(1113);
            return 0;
        }
        if (dst_len == 0) {
            free(wide);
            return key_len;
        }
        if (!dst || dst_len < key_len) {
            free(wide);
            teb_set_last_error(dst ? ERROR_INSUFFICIENT_BUFFER : ERROR_INVALID_PARAMETER);
            return 0;
        }
        unicode::collation_key(wide, wlen, (u8*)dst, dst_len, flags & 0x08031007u);
        free(wide);
        return key_len;
    }
    i32 wlen = need ? MultiByteToWideChar(1252, 0, src, need, nullptr, 0) : 0;
    if (need && wlen <= 0) {
        teb_set_last_error(1113);
        return 0;
    }
    u16* wide = (u16*)malloc(((usize)wlen + 1) * sizeof(u16));
    if (!wide) {
        teb_set_last_error(8);
        return 0;
    }
    if (wlen)
        MultiByteToWideChar(1252, 0, src, need, wide, wlen);
    wide[wlen] = 0;
    i32 mapped_wlen = LCMapStringW(locale, flags, wide, wlen, nullptr, 0);
    if (wlen && mapped_wlen <= 0) {
        free(wide);
        return 0;
    }
    u16* mapped_w = (u16*)malloc(((usize)mapped_wlen + 1) * sizeof(u16));
    if (!mapped_w) {
        free(wide);
        teb_set_last_error(8);
        return 0;
    }
    if (mapped_wlen)
        LCMapStringW(locale, flags, wide, wlen, mapped_w, mapped_wlen);
    mapped_w[mapped_wlen] = 0;
    free(wide);
    i32 out_len = mapped_wlen ? WideCharToMultiByte(1252, 0, mapped_w, mapped_wlen, nullptr, 0, nullptr, nullptr) : 0;
    if (mapped_wlen && out_len <= 0) {
        free(mapped_w);
        teb_set_last_error(1113);
        return 0;
    }
    i32 total = out_len + (count == -1 ? 1 : 0);
    if (dst_len == 0) {
        free(mapped_w);
        return total;
    }
    if (!dst || dst_len < total) {
        free(mapped_w);
        if (dst && dst_len > 0)
            dst[0] = 0;
        teb_set_last_error(dst ? ERROR_INSUFFICIENT_BUFFER : ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (out_len)
        WideCharToMultiByte(1252, 0, mapped_w, mapped_wlen, dst, out_len, nullptr, nullptr);
    free(mapped_w);
    if (count == -1)
        dst[out_len] = 0;
    return total;
}

// String comparison used by msvcrt's locale helpers. Return values are the
// Win32 CSTR_* constants, not strcmp's. NORM_IGNORECASE folds case.
i32 MEW4GAPI CompareStringA(u32 locale, u32 flags, const char* a, i32 alen,
                            const char* b, i32 blen) {
    (void)locale;
    if (!a || !b) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (alen < 0)
        alen = (i32)strlen(a);
    if (blen < 0)
        blen = (i32)strlen(b);
    bool fold = (flags & 0x00000001) != 0;
    i32 n = alen < blen ? alen : blen;
    for (i32 i = 0; i < n; i++) {
        i32 ca = (u8)a[i];
        i32 cb = (u8)b[i];
        if (fold) {
            ca = tolower(ca);
            cb = tolower(cb);
        }
        if (ca < cb)
            return 1; // CSTR_LESS_THAN
        if (ca > cb)
            return 3; // CSTR_GREATER_THAN
    }
    if (alen < blen)
        return 1;
    if (alen > blen)
        return 3;
    return 2; // CSTR_EQUAL
}

i32 MEW4GAPI CompareStringW(u32 locale, u32 flags, const u16* a, i32 alen,
                            const u16* b, i32 blen) {
    (void)locale;
    if (!a || !b) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (alen < 0) {
        alen = 0;
        while (a[alen])
            alen++;
    }
    if (blen < 0) {
        blen = 0;
        while (b[blen])
            blen++;
    }
    // Linguistic comparison through the same collation keys LCMAP_SORTKEY
    // produces, so sort keys and CompareStringW always agree.
    i32 order = unicode::compare_collated(a, alen, b, blen, flags & 0x08031007u);
    return order < 0 ? 1 : (order > 0 ? 3 : 2);
}

i32 MEW4GAPI CompareStringOrdinal(const u16* a, i32 alen, const u16* b, i32 blen,
                                  BOOL ignore_case) {
    if (!a || !b) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (alen < 0) {
        alen = 0;
        while (a[alen])
            alen++;
    }
    if (blen < 0) {
        blen = 0;
        while (b[blen])
            blen++;
    }
    i32 n = alen < blen ? alen : blen;
    for (i32 i = 0; i < n; i++) {
        u32 ca = a[i];
        u32 cb = b[i];
        if (ignore_case) {
            ca = unicode::to_upper(ca);
            cb = unicode::to_upper(cb);
        }
        if (ca < cb)
            return 1; // CSTR_LESS_THAN
        if (ca > cb)
            return 3; // CSTR_GREATER_THAN
    }
    if (alen < blen)
        return 1;
    if (alen > blen)
        return 3;
    return 2; // CSTR_EQUAL
}

i32 MEW4GAPI LCMapStringEx(const u16* locale, u32 flags, const u16* src,
                          i32 count, u16* dst, i32 dst_len, const void* version,
                          const void* reserved, i32 sort_handle) {
    (void)locale; (void)version; (void)reserved; (void)sort_handle;
    return LCMapStringW(0, flags, src, count, dst, dst_len);
}

u64 MEW4GAPI VerSetConditionMask(u64 mask, u32 type, u8 condition) {
    u32 index = 0;
    u32 bit = type;
    while (bit > 1) {
        bit >>= 1;
        index++;
    }
    u64 shift = (u64)index * 3;
    mask &= ~((u64)7 << shift);
    mask |= ((u64)condition & 7) << shift;
    return mask;
}

// VerifyVersionInfo compares the caller's OSVERSIONINFOEX fields against the
// version this process reports (10.0.19045, workstation, NT platform). Each
// tested field owns three bits of the condition mask, starting with
// VER_MINORVERSION at bit 0; this matches VerSetConditionMask.
namespace {
constexpr u32 kVerMinorVersion = 0x01;
constexpr u32 kVerMajorVersion = 0x02;
constexpr u32 kVerBuildNumber = 0x04;
constexpr u32 kVerPlatformId = 0x08;
constexpr u32 kVerServicePackMinor = 0x10;
constexpr u32 kVerServicePackMajor = 0x20;
constexpr u32 kVerSuiteName = 0x40;
constexpr u32 kVerProductType = 0x80;
constexpr u32 kVerEqual = 1;
constexpr u32 kVerGreater = 2;
constexpr u32 kVerGreaterEqual = 3;
constexpr u32 kVerLess = 4;
constexpr u32 kVerLessEqual = 5;
constexpr u32 kVerAnd = 6;
constexpr u32 kVerOr = 7;
constexpr u32 kErrorOldWinVersion = 1150;
constexpr u32 kErrorBadArguments = 160;

bool ver_compare_values(u32 actual, u32 requested, u32 condition) {
    switch (condition) {
    case kVerEqual: return actual == requested;
    case kVerGreater: return actual > requested;
    case kVerGreaterEqual: return actual >= requested;
    case kVerLess: return actual < requested;
    case kVerLessEqual: return actual <= requested;
    default: return false;
    }
}

// For the version tuple, the fields are compared lexicographically: 10.0 is
// greater than 6.1 even though the minor version is smaller. Once a field
// differs, the remaining (less significant) fields are not compared.
u32 ver_update_condition(u32* last_condition, u32 condition) {
    switch (*last_condition) {
    case 0:
        *last_condition = condition;
        break;
    case kVerEqual:
        if (condition >= kVerEqual && condition <= kVerLessEqual) {
            *last_condition = condition;
            return condition;
        }
        break;
    case kVerGreater:
    case kVerGreaterEqual:
        if (condition >= kVerEqual && condition <= kVerGreaterEqual)
            return condition;
        break;
    case kVerLess:
    case kVerLessEqual:
        if (condition == kVerEqual ||
            (condition >= kVerLess && condition <= kVerLessEqual))
            return condition;
        break;
    default:
        break;
    }
    return *last_condition & 0x0f;
}

BOOL verify_version_info(const OSVERSIONINFOEXA* info, u32 type_mask, u64 condition_mask) {
    if (!type_mask || !condition_mask) {
        teb_set_last_error(kErrorBadArguments);
        return FALSE_;
    }
    constexpr u32 major = 10;
    constexpr u32 minor = 0;
    constexpr u32 build = 19045;
    constexpr u32 platform = VER_PLATFORM_WIN32_NT;
    constexpr u32 sp_major = 0;
    constexpr u32 sp_minor = 0;
    constexpr u32 suite_mask = 0;
    constexpr u32 product_type = 1; // VER_NT_WORKSTATION

    if ((type_mask & kVerProductType) &&
        !ver_compare_values(product_type, info->wProductType,
                            (u32)(condition_mask >> (7 * 3)) & 7))
        goto mismatch;
    if (type_mask & kVerSuiteName) {
        switch ((u32)(condition_mask >> (6 * 3)) & 7) {
        case kVerAnd:
            if ((info->wSuiteMask & suite_mask) != info->wSuiteMask)
                goto mismatch;
            break;
        case kVerOr:
            if (!(info->wSuiteMask & suite_mask) && info->wSuiteMask)
                goto mismatch;
            break;
        default:
            teb_set_last_error(kErrorBadArguments);
            return FALSE_;
        }
    }
    if ((type_mask & kVerPlatformId) &&
        !ver_compare_values(platform, info->dwPlatformId,
                            (u32)(condition_mask >> (3 * 3)) & 7))
        goto mismatch;
    if ((type_mask & kVerBuildNumber) &&
        !ver_compare_values(build, info->dwBuildNumber,
                            (u32)(condition_mask >> (2 * 3)) & 7))
        goto mismatch;

    if (type_mask & (kVerMajorVersion | kVerMinorVersion | kVerServicePackMajor |
                     kVerServicePackMinor)) {
        u32 condition;
        u32 last_condition = 0;
        bool succeeded = true;
        bool do_next_check = true;
        if (type_mask & kVerMajorVersion) {
            condition = ver_update_condition(&last_condition,
                                             (u32)(condition_mask >> (1 * 3)) & 7);
            succeeded = ver_compare_values(major, info->dwMajorVersion, condition);
            do_next_check = (major == info->dwMajorVersion) &&
                            condition >= kVerEqual && condition <= kVerLessEqual;
        }
        if ((type_mask & kVerMinorVersion) && do_next_check) {
            condition = ver_update_condition(&last_condition,
                                             (u32)(condition_mask >> (0 * 3)) & 7);
            succeeded = ver_compare_values(minor, info->dwMinorVersion, condition);
            do_next_check = (minor == info->dwMinorVersion) &&
                            condition >= kVerEqual && condition <= kVerLessEqual;
        }
        if ((type_mask & kVerServicePackMajor) && do_next_check) {
            condition = ver_update_condition(&last_condition,
                                             (u32)(condition_mask >> (5 * 3)) & 7);
            succeeded = ver_compare_values(sp_major, info->wServicePackMajor, condition);
            do_next_check = (sp_major == info->wServicePackMajor) &&
                            condition >= kVerEqual && condition <= kVerLessEqual;
        }
        if ((type_mask & kVerServicePackMinor) && do_next_check) {
            condition = ver_update_condition(&last_condition,
                                             (u32)(condition_mask >> (4 * 3)) & 7);
            succeeded = ver_compare_values(sp_minor, info->wServicePackMinor, condition);
        }
        if (!succeeded)
            goto mismatch;
    }
    teb_set_last_error(0);
    return TRUE_;

mismatch:
    teb_set_last_error(kErrorOldWinVersion);
    return FALSE_;
}
} // namespace

BOOL MEW4GAPI VerifyVersionInfoA(void* version_info, u32 type_mask,
                                u64 condition_mask) {
    if (!version_info) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    return verify_version_info((const OSVERSIONINFOEXA*)version_info, type_mask,
                               condition_mask);
}

BOOL MEW4GAPI VerifyVersionInfoW(void* version_info, u32 type_mask,
                                u64 condition_mask) {
    if (!version_info) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    // OSVERSIONINFOEXW stores 16-bit characters in szCSDVersion, so the fields
    // after it are not at the same offsets as in the ANSI structure.
    const OSVERSIONINFOEXW* w = (const OSVERSIONINFOEXW*)version_info;
    OSVERSIONINFOEXA a;
    memset(&a, 0, sizeof(a));
    a.dwOSVersionInfoSize = sizeof(a);
    a.dwMajorVersion = w->dwMajorVersion;
    a.dwMinorVersion = w->dwMinorVersion;
    a.dwBuildNumber = w->dwBuildNumber;
    a.dwPlatformId = w->dwPlatformId;
    a.wServicePackMajor = w->wServicePackMajor;
    a.wServicePackMinor = w->wServicePackMinor;
    a.wSuiteMask = w->wSuiteMask;
    a.wProductType = w->wProductType;
    a.wReserved = w->wReserved;
    return verify_version_info(&a, type_mask, condition_mask);
}

BOOL MEW4GAPI AreFileApisANSI(void) {
    return TRUE_;
}

void MEW4GAPI InitializeSListHead(void* head) {
    if (head)
        memset(head, 0, 8);
}

void MEW4GAPI InitializeConditionVariable(void* cv) {
    if (cv)
        *(u32*)cv = 0;
}

extern "C" void thread_cv_signal(void* cv);
extern "C" void thread_cv_broadcast(void* cv);

void MEW4GAPI WakeConditionVariable(void* cv) {
    (void)cv;
    thread_cv_signal(cv);
}

void MEW4GAPI WakeAllConditionVariable(void* cv) {
    (void)cv;
    thread_cv_broadcast(cv);
}

static u32 format_message_text(u32 flags, const void* source, u32 msg_id,
                               char* out, u32 out_size) {
    char tmp[512];
    if ((flags & 0x400) && source)
        snprintf(tmp, sizeof(tmp), "%s", (const char*)source);
    else
        snprintf(tmp, sizeof(tmp), "Error %u", msg_id);
    u32 need = (u32)strlen(tmp) + 1;
    if (flags & 0x100) { // FORMAT_MESSAGE_ALLOCATE_BUFFER
        if (!out) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        char* mem = (char*)malloc(need);
        if (!mem) {
            teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
            return 0;
        }
        memcpy(mem, tmp, need);
        *(char**)out = mem;
        return need - 1;
    }
    if (!out || out_size < need) {
        if (out && out_size)
            out[0] = 0;
        teb_set_last_error(!out ? ERROR_INVALID_PARAMETER : ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    memcpy(out, tmp, need);
    return need - 1;
}

u32 MEW4GAPI FormatMessageA(u32 flags, const void* source, u32 msg_id,
                            u32 language, char* out, u32 out_size, void* args) {
    (void)language; (void)args;
    return format_message_text(flags, source, msg_id, out, out_size);
}

u32 MEW4GAPI FormatMessageW(u32 flags, const void* source, u32 msg_id,
                            u32 language, u16* out, u32 out_size, void* args) {
    (void)language; (void)args;
    u16 wtmp[512];
    const u16* src_w = nullptr;
    u32 wlen = 0;
    if ((flags & 0x400) && source) {
        src_w = (const u16*)source;
        wlen = (u32)string_len_w(src_w);
    } else {
        char tmp[64];
        snprintf(tmp, sizeof(tmp), "Error %u", msg_id);
        wlen = (u32)utf8_to_utf16(tmp, -1, wtmp, (i32)ARRAY_SIZE(wtmp));
        src_w = wtmp;
    }
    if (flags & 0x100) { // FORMAT_MESSAGE_ALLOCATE_BUFFER
        if (!out) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        u16* mem = (u16*)malloc(((usize)wlen + 1) * sizeof(u16));
        if (!mem) {
            teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
            return 0;
        }
        memcpy(mem, src_w, (usize)wlen * sizeof(u16));
        mem[wlen] = 0;
        *(u16**)out = mem;
        return wlen;
    }
    if (!out || out_size <= wlen) {
        if (out && out_size)
            out[0] = 0;
        teb_set_last_error(!out ? ERROR_INVALID_PARAMETER : ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    memcpy(out, src_w, (usize)wlen * sizeof(u16));
    out[wlen] = 0;
    return wlen;
}


} // extern "C"
