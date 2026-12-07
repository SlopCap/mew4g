// CRT helpers required by the native Microsoft d3dcompiler_47.dll (loaded by
// mew4g for DXVK's D3D10 layer) that the game's old msvcrt.dll does not export.
//
// All functions use the cdecl ABI, as the CRT does. Secure-CRT calls zero the
// destination and return EINVAL/ERANGE on bad parameters, matching MSVC.

#include "win32/crt_extras.h"

#include "core/common.h"
#include "core/heap.h"
#include "core/log.h"
#include "core/strings.h"
#include "module/module.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>

namespace {

constexpr i32 kEinval = 22;   // EINVAL
constexpr i32 kErange = 34;   // ERANGE
constexpr i32 kStruncate = 80; // STRUNCATE
constexpr usize kTruncate = (usize)-1;

extern "C" i32 __CxxFrameHandler3();
extern "C" void MEW4GAPI RtlUnwind(void*, void*, void*, void*);
extern "C" void* MEW4GCDECL msvcrt_eh_call_handler(void*, void*);
extern "C" i32 MEW4GCDECL msvcrt_eh_call_filter(void*, void*, void*);
extern "C" NORETURN void MEW4GCDECL msvcrt_eh_call_finally(void*, void*);

// ---------------------------------------------------------------------------
// Float-to-integer helpers (src/core/crt_helpers.S)
// ---------------------------------------------------------------------------
extern "C" void mew4g_ftol2(void);
extern "C" void mew4g_ftol2_sse(void);

// ---------------------------------------------------------------------------
// Narrow CRT helpers
// ---------------------------------------------------------------------------
extern "C" usize MEW4GCDECL crt_strnlen(const char* s, usize n) {
    usize i = 0;
    if (!s)
        return 0;
    while (i < n && s[i])
        i++;
    return i;
}

extern "C" u64 MEW4GCDECL crt_strtoui64(const char* s, char** end, i32 base) {
    return (u64)strtoull(s ? s : "", end, base);
}

static i32 check_dest(void* dst, usize size) {
    return (dst && size) ? 0 : kEinval;
}

static void clear_dest(char* dst, usize size) {
    if (dst && size)
        dst[0] = 0;
}

static void clear_wdest(u16* dst, usize size) {
    if (dst && size)
        dst[0] = 0;
}

extern "C" i32 MEW4GCDECL crt_memcpy_s(void* dst, usize dst_size,
                                       const void* src, usize count) {
    if (count == 0)
        return 0;
    if (check_dest(dst, dst_size) || !src) {
        if (dst && dst_size)
            memset(dst, 0, dst_size);
        return kEinval;
    }
    if (count > dst_size) {
        memset(dst, 0, dst_size);
        return kErange;
    }
    memcpy(dst, src, count);
    return 0;
}

extern "C" i32 MEW4GCDECL crt_memmove_s(void* dst, usize dst_size,
                                        const void* src, usize count) {
    if (count == 0)
        return 0;
    if (check_dest(dst, dst_size) || !src) {
        if (dst && dst_size)
            memset(dst, 0, dst_size);
        return kEinval;
    }
    if (count > dst_size) {
        memset(dst, 0, dst_size);
        return kErange;
    }
    memmove(dst, src, count);
    return 0;
}

extern "C" i32 MEW4GCDECL crt_strcpy_s(char* dst, usize dst_size,
                                       const char* src) {
    if (check_dest(dst, dst_size) || !src) {
        clear_dest(dst, dst_size);
        return kEinval;
    }
    usize len = strlen(src);
    if (len >= dst_size) {
        clear_dest(dst, dst_size);
        return kErange;
    }
    memcpy(dst, src, len + 1);
    return 0;
}

extern "C" i32 MEW4GCDECL crt_strncpy_s(char* dst, usize dst_size,
                                        const char* src, usize count) {
    if (count == 0 && dst == nullptr && dst_size == 0)
        return 0;
    if (check_dest(dst, dst_size) || !src) {
        clear_dest(dst, dst_size);
        return kEinval;
    }
    if (count == kTruncate) {
        usize len = strnlen(src, dst_size);
        if (len >= dst_size) {
            memcpy(dst, src, dst_size - 1);
            dst[dst_size - 1] = 0;
            return kStruncate;
        }
        memcpy(dst, src, len);
        dst[len] = 0;
        return 0;
    }
    usize len = strnlen(src, count);
    if (len >= dst_size) {
        clear_dest(dst, dst_size);
        return kErange;
    }
    memcpy(dst, src, len);
    dst[len] = 0;
    return 0;
}

extern "C" i32 MEW4GCDECL crt_strcat_s(char* dst, usize dst_size,
                                       const char* src) {
    if (check_dest(dst, dst_size) || !src) {
        clear_dest(dst, dst_size);
        return kEinval;
    }
    usize dlen = strnlen(dst, dst_size);
    if (dlen == dst_size) {
        clear_dest(dst, dst_size);
        return kErange;
    }
    usize slen = strlen(src);
    if (dlen + slen >= dst_size) {
        clear_dest(dst, dst_size);
        return kErange;
    }
    memcpy(dst + dlen, src, slen + 1);
    return 0;
}

// ---------------------------------------------------------------------------
// Wide (UTF-16) CRT helpers
// ---------------------------------------------------------------------------
static usize wlen(const u16* s) {
    usize n = 0;
    if (s)
        while (s[n])
            n++;
    return n;
}

extern "C" i32 MEW4GCDECL crt_wcscpy_s(u16* dst, usize dst_size, const u16* src) {
    if (check_dest(dst, dst_size) || !src) {
        clear_wdest(dst, dst_size);
        return kEinval;
    }
    usize len = wlen(src);
    if (len >= dst_size) {
        clear_wdest(dst, dst_size);
        return kErange;
    }
    memcpy(dst, src, (len + 1) * sizeof(u16));
    return 0;
}

extern "C" i32 MEW4GCDECL crt_wcsncpy_s(u16* dst, usize dst_size,
                                        const u16* src, usize count) {
    if (count == 0 && dst == nullptr && dst_size == 0)
        return 0;
    if (check_dest(dst, dst_size) || !src) {
        clear_wdest(dst, dst_size);
        return kEinval;
    }
    if (count == kTruncate) {
        usize len = 0;
        while (len < dst_size && src[len])
            len++;
        if (len >= dst_size) {
            memcpy(dst, src, (dst_size - 1) * sizeof(u16));
            dst[dst_size - 1] = 0;
            return kStruncate;
        }
        memcpy(dst, src, len * sizeof(u16));
        dst[len] = 0;
        return 0;
    }
    usize len = 0;
    while (len < count && src[len])
        len++;
    if (len >= dst_size) {
        clear_wdest(dst, dst_size);
        return kErange;
    }
    memcpy(dst, src, len * sizeof(u16));
    dst[len] = 0;
    return 0;
}

extern "C" i32 MEW4GCDECL crt_wcscat_s(u16* dst, usize dst_size, const u16* src) {
    if (check_dest(dst, dst_size) || !src) {
        clear_wdest(dst, dst_size);
        return kEinval;
    }
    usize dlen = 0;
    while (dlen < dst_size && dst[dlen])
        dlen++;
    if (dlen == dst_size) {
        clear_wdest(dst, dst_size);
        return kErange;
    }
    usize slen = wlen(src);
    if (dlen + slen >= dst_size) {
        clear_wdest(dst, dst_size);
        return kErange;
    }
    memcpy(dst + dlen, src, (slen + 1) * sizeof(u16));
    return 0;
}

extern "C" i32 MEW4GCDECL crt_wcsncat_s(u16* dst, usize dst_size,
                                        const u16* src, usize count) {
    if (check_dest(dst, dst_size) || !src) {
        clear_wdest(dst, dst_size);
        return kEinval;
    }
    usize dlen = 0;
    while (dlen < dst_size && dst[dlen])
        dlen++;
    if (dlen == dst_size) {
        clear_wdest(dst, dst_size);
        return kErange;
    }
    usize avail = dst_size - dlen - 1;
    if (count == kTruncate) {
        usize slen = 0;
        while (slen <= avail && src[slen])
            slen++;
        if (slen > avail) {
            memcpy(dst + dlen, src, avail * sizeof(u16));
            dst[dlen + avail] = 0;
            return kStruncate;
        }
        memcpy(dst + dlen, src, slen * sizeof(u16));
        dst[dlen + slen] = 0;
        return 0;
    }
    usize slen = 0;
    while (slen < count && src[slen])
        slen++;
    if (slen > avail) {
        clear_wdest(dst, dst_size);
        return kErange;
    }
    memcpy(dst + dlen, src, slen * sizeof(u16));
    dst[dlen + slen] = 0;
    return 0;
}

// ---------------------------------------------------------------------------
// Path helpers
// ---------------------------------------------------------------------------
// The secure split-path variant reports ERANGE and clears every component when
// a destination is too small instead of silently truncating.
static bool copy_wfield_checked(u16* dst, usize dst_size, const u16* src, usize len) {
    if (!dst || !dst_size)
        return true;
    if (len >= dst_size) {
        dst[0] = 0;
        return false;
    }
    memcpy(dst, src, len * sizeof(u16));
    dst[len] = 0;
    return true;
}

// MSVC requires a NULL destination to come with a zero size, and a size to come
// with a destination; anything else is EINVAL rather than a silent no-op.
static bool wdest_pair_ok(const u16* dst, usize size) {
    return (dst == nullptr) == (size == 0);
}

extern "C" i32 MEW4GCDECL crt_wsplitpath_s(const u16* path, u16* drive,
                                           usize drive_size, u16* dir,
                                           usize dir_size, u16* fname,
                                           usize fname_size, u16* ext,
                                           usize ext_size) {
    if (!path)
        return kEinval;
    if (!wdest_pair_ok(drive, drive_size) || !wdest_pair_ok(dir, dir_size) ||
        !wdest_pair_ok(fname, fname_size) || !wdest_pair_ok(ext, ext_size))
        return kEinval;
    const usize n = wlen(path);
    usize pos = 0;

    bool ok = true;
    if (n >= 2 && path[1] == ':') {
        ok &= copy_wfield_checked(drive, drive_size, path, 2);
        pos = 2;
    } else {
        ok &= copy_wfield_checked(drive, drive_size, path, 0);
    }

    usize last_sep = (usize)-1;
    for (usize i = pos; i < n; i++)
        if (path[i] == '\\' || path[i] == '/')
            last_sep = i;
    usize name_start = pos;
    if (last_sep != (usize)-1) {
        ok &= copy_wfield_checked(dir, dir_size, path + pos, last_sep - pos + 1);
        name_start = last_sep + 1;
    } else {
        ok &= copy_wfield_checked(dir, dir_size, path + pos, 0);
    }

    usize dot = (usize)-1;
    for (usize i = name_start; i < n; i++)
        if (path[i] == '.')
            dot = i;
    if (dot != (usize)-1) {
        ok &= copy_wfield_checked(fname, fname_size, path + name_start, dot - name_start);
        ok &= copy_wfield_checked(ext, ext_size, path + dot, n - dot);
    } else {
        ok &= copy_wfield_checked(fname, fname_size, path + name_start, n - name_start);
        ok &= copy_wfield_checked(ext, ext_size, path + n, 0);
    }
    if (!ok) {
        if (drive && drive_size) drive[0] = 0;
        if (dir && dir_size) dir[0] = 0;
        if (fname && fname_size) fname[0] = 0;
        if (ext && ext_size) ext[0] = 0;
        return kErange;
    }
    return 0;
}

extern "C" i32 MEW4GCDECL crt_wmakepath_s(u16* dst, usize dst_size,
                                          const u16* drive, const u16* dir,
                                          const u16* fname, const u16* ext) {
    if (!dst || !dst_size)
        return kEinval;
    u16 tmp[1024];
    usize pos = 0;
    auto push_ch = [&](u16 ch) {
        if (pos < ARRAY_SIZE(tmp) - 1)
            tmp[pos++] = ch;
    };
    auto push_str = [&](const u16* s) {
        if (!s)
            return;
        for (usize i = 0; s[i] && pos < ARRAY_SIZE(tmp) - 1; i++)
            tmp[pos++] = s[i];
    };
    if (drive && drive[0]) {
        push_ch(drive[0]);
        push_ch(u':');
    }
    if (dir && dir[0]) {
        push_str(dir);
        u16 last = tmp[pos - 1];
        if (last != u'\\' && last != u'/')
            push_ch(u'\\');
    }
    if (fname && fname[0])
        push_str(fname);
    if (ext && ext[0]) {
        if (ext[0] != u'.')
            push_ch(u'.');
        push_str(ext);
    }
    tmp[pos] = 0;
    return crt_wcscpy_s(dst, dst_size, tmp);
}

// ---------------------------------------------------------------------------
// printf family
//
// Guest printf formats use MSVC conventions and UTF-16 strings while the host
// libc consumes 32-bit wchar_t, so `%ls`/`%S`/`%I64` cannot be handed to
// vsnprintf/vsscanf directly. This engine walks the format itself: numeric
// conversions are delegated to the host with a normalised `ll` spec, strings
// and characters are converted to UTF-8 by hand, and MSVC's five length-
// modifier spellings are all translated.
// ---------------------------------------------------------------------------

struct FmtBuf {
    char* data = nullptr;
    usize len = 0;
    usize cap = 0;
    bool oom = false;
};

static bool fb_reserve(FmtBuf* b, usize extra) {
    if (b->oom)
        return false;
    usize need = b->len + extra;
    if (need <= b->cap)
        return true;
    usize cap = b->cap ? b->cap : 128;
    while (cap < need) {
        if (cap > ((usize)-1) / 2) {
            b->oom = true;
            return false;
        }
        cap *= 2;
    }
    char* p = (char*)realloc(b->data, cap);
    if (!p) {
        b->oom = true;
        return false;
    }
    b->data = p;
    b->cap = cap;
    return true;
}

static void fb_putn(FmtBuf* b, const char* s, usize n) {
    if (!n || !s || !fb_reserve(b, n))
        return;
    memcpy(b->data + b->len, s, n);
    b->len += n;
}

static void fb_putc(FmtBuf* b, char c) {
    fb_putn(b, &c, 1);
}

static void fb_put_cp(FmtBuf* b, u32 cp) {
    char out[4];
    usize n;
    if (cp < 0x80) {
        out[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        out[0] = (char)(0xF0 | (cp >> 18));
        out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    fb_putn(b, out, n);
}

// Decodes one UTF-16 code point, advancing past a surrogate pair.
static const u16* u16_next(const u16* s, u32* cp) {
    u32 c = *s++;
    if (c >= 0xD800 && c <= 0xDBFF && *s >= 0xDC00 && *s <= 0xDFFF)
        c = 0x10000 + ((c - 0xD800) << 10) + (*s++ - 0xDC00);
    *cp = c;
    return s;
}

static usize u16_byte_len(const u16* s, i32 max_chars) {
    usize n = 0;
    i32 count = 0;
    while (s && *s && (max_chars < 0 || count < max_chars)) {
        u32 cp;
        s = u16_next(s, &cp);
        n += cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
        ++count;
    }
    return n;
}

static void fb_put_u16(FmtBuf* b, const u16* s, i32 max_chars) {
    if (!s)
        return;
    i32 count = 0;
    while (*s && (max_chars < 0 || count < max_chars)) {
        u32 cp;
        s = u16_next(s, &cp);
        fb_put_cp(b, cp);
        ++count;
    }
}

enum FmtLen : u8 {
    LEN_NONE,
    LEN_HH,
    LEN_H,
    LEN_L,
    LEN_LL,
    LEN_W,
    LEN_I32,
    LEN_I64,
    LEN_J,
    LEN_Z,
    LEN_T,
    LEN_BIG_L,
};

struct FmtSpec {
    char flags[6];
    usize nflags;
    i32 width;
    i32 prec;
    FmtLen len;
};

static bool spec_has(const FmtSpec& sp, char flag) {
    for (usize i = 0; i < sp.nflags; i++)
        if (sp.flags[i] == flag)
            return true;
    return false;
}

// Emits `n` bytes of `text` padded to the field width. Zero padding is only
// meaningful for numbers and is handled by the host for those.
static void emit_field(FmtBuf* b, const char* text, usize n, const FmtSpec& sp) {
    usize width = sp.width > 0 ? (usize)sp.width : 0;
    usize pad = width > n ? width - n : 0;
    bool left = spec_has(sp, '-');
    if (!left)
        for (usize i = 0; i < pad; i++)
            fb_putc(b, ' ');
    fb_putn(b, text, n);
    if (left)
        for (usize i = 0; i < pad; i++)
            fb_putc(b, ' ');
}

static void emit_u16_field(FmtBuf* b, const u16* s, const FmtSpec& sp) {
    usize n = u16_byte_len(s, sp.prec);
    usize width = sp.width > 0 ? (usize)sp.width : 0;
    usize pad = width > n ? width - n : 0;
    bool left = spec_has(sp, '-');
    if (!left)
        for (usize i = 0; i < pad; i++)
            fb_putc(b, ' ');
    fb_put_u16(b, s, sp.prec);
    if (left)
        for (usize i = 0; i < pad; i++)
            fb_putc(b, ' ');
}

// Rebuilds "%<flags><width><.precision><length><conv>" for the host.
static usize build_numeric_spec(char* out, usize cap, const FmtSpec& sp, bool is_64,
                                char conv, i32 forced_width = -1, bool force_zero = false) {
    usize k = 0;
    auto put = [&](char c) {
        if (k + 1 < cap)
            out[k++] = c;
    };
    put('%');
    for (usize i = 0; i < sp.nflags; i++)
        put(sp.flags[i]);
    if (sp.width < 0 && forced_width >= 0) {
        if (force_zero && !spec_has(sp, '-'))
            put('0');
        char digits[16];
        int n = snprintf(digits, sizeof(digits), "%d", forced_width);
        for (int i = 0; i < n; i++)
            put(digits[i]);
    } else if (sp.width >= 0) {
        char digits[16];
        int n = snprintf(digits, sizeof(digits), "%d", sp.width);
        for (int i = 0; i < n; i++)
            put(digits[i]);
    }
    if (sp.prec >= 0) {
        put('.');
        char digits[16];
        int n = snprintf(digits, sizeof(digits), "%d", sp.prec);
        for (int i = 0; i < n; i++)
            put(digits[i]);
    }
    if (is_64) {
        put('l');
        put('l');
    }
    put(conv);
    out[k < cap ? k : cap - 1] = 0;
    return k;
}

static void emit_integer(FmtBuf* b, const FmtSpec& sp, char conv, bool is_signed,
                         i64 sv, u64 uv) {
    char full[96];
    build_numeric_spec(full, sizeof(full), sp, true, conv);
    int need = is_signed ? snprintf(nullptr, 0, full, (long long)sv)
                         : snprintf(nullptr, 0, full, (unsigned long long)uv);
    if (need <= 0)
        return;
    if (!fb_reserve(b, (usize)need + 1))
        return;
    int wrote = is_signed ? snprintf(b->data + b->len, b->cap - b->len, full, (long long)sv)
                          : snprintf(b->data + b->len, b->cap - b->len, full,
                                     (unsigned long long)uv);
    if (wrote > 0)
        b->len += (usize)wrote;
}

static void emit_double(FmtBuf* b, const FmtSpec& sp, char conv, double value) {
    char full[96];
    build_numeric_spec(full, sizeof(full), sp, false, conv);
    int need = snprintf(nullptr, 0, full, value);
    if (need <= 0)
        return;
    if (!fb_reserve(b, (usize)need + 1))
        return;
    int wrote = snprintf(b->data + b->len, b->cap - b->len, full, value);
    if (wrote > 0)
        b->len += (usize)wrote;
}

// In a narrow printf %s is a narrow string and %S is a wide one; in a wide
// printf the two swap. %ls/%ws are always wide, %hs always narrow.
static bool string_is_wide(const FmtSpec& sp, char conv, bool wide_mode) {
    if (conv == 'S' || conv == 'C')
        return !wide_mode;
    if (sp.len == LEN_L || sp.len == LEN_W)
        return true;
    if (sp.len == LEN_H)
        return false;
    return wide_mode;
}

static void format_core(FmtBuf* b, const char* fmt, va_list ap, bool wide_mode) {
    if (!fmt)
        return;
    usize i = 0;
    while (fmt[i]) {
        char c = fmt[i++];
        if (c != '%') {
            fb_putc(b, c);
            continue;
        }
        if (fmt[i] == '%') {
            fb_putc(b, '%');
            ++i;
            continue;
        }

        usize spec_start = i - 1;
        FmtSpec sp;
        memset(&sp, 0, sizeof(sp));
        sp.width = -1;
        sp.prec = -1;
        sp.len = LEN_NONE;

        while (fmt[i] && strchr("-+ #0", fmt[i]) && sp.nflags < sizeof(sp.flags))
            sp.flags[sp.nflags++] = fmt[i++];
        if (fmt[i] == '*') {
            ++i;
            int w = va_arg(ap, int);
            if (w < 0) {
                w = -w;
                if (sp.nflags < sizeof(sp.flags))
                    sp.flags[sp.nflags++] = '-';
            }
            sp.width = w;
        } else if (fmt[i] >= '0' && fmt[i] <= '9') {
            i32 w = 0;
            while (fmt[i] >= '0' && fmt[i] <= '9')
                w = w * 10 + (fmt[i++] - '0');
            sp.width = w;
        }
        if (fmt[i] == '.') {
            ++i;
            if (fmt[i] == '*') {
                ++i;
                int p = va_arg(ap, int);
                sp.prec = p < 0 ? -1 : p;
            } else {
                i32 p = 0;
                while (fmt[i] >= '0' && fmt[i] <= '9')
                    p = p * 10 + (fmt[i++] - '0');
                sp.prec = p;
            }
        }

        if (fmt[i] == 'h') {
            ++i;
            if (fmt[i] == 'h') {
                ++i;
                sp.len = LEN_HH;
            } else {
                sp.len = LEN_H;
            }
        } else if (fmt[i] == 'l') {
            ++i;
            if (fmt[i] == 'l') {
                ++i;
                sp.len = LEN_LL;
            } else {
                sp.len = LEN_L;
            }
        } else if (fmt[i] == 'I') {
            ++i;
            if (fmt[i] == '6' && fmt[i + 1] == '4') {
                i += 2;
                sp.len = LEN_I64;
            } else if (fmt[i] == '3' && fmt[i + 1] == '2') {
                i += 2;
                sp.len = LEN_I32;
            } else {
                sp.len = LEN_I32; // %I is the pointer-sized integer
            }
        } else if (fmt[i] == 'w') {
            ++i;
            sp.len = LEN_W;
        } else if (fmt[i] == 'j') {
            ++i;
            sp.len = LEN_J;
        } else if (fmt[i] == 'z') {
            ++i;
            sp.len = LEN_Z;
        } else if (fmt[i] == 't') {
            ++i;
            sp.len = LEN_T;
        } else if (fmt[i] == 'L') {
            ++i;
            sp.len = LEN_BIG_L;
        }

        char conv = fmt[i];
        if (!conv) {
            // Unterminated conversion: emit the text seen so far verbatim.
            fb_putn(b, fmt + spec_start, i - spec_start);
            break;
        }
        ++i;

        switch (conv) {
        case 'd': case 'i': {
            i64 v;
            switch (sp.len) {
            case LEN_LL: case LEN_I64: case LEN_J:
                v = va_arg(ap, long long);
                break;
            case LEN_H:
                v = (i16)va_arg(ap, int);
                break;
            case LEN_HH:
                v = (i8)va_arg(ap, int);
                break;
            default:
                v = va_arg(ap, int);
                break;
            }
            emit_integer(b, sp, 'd', true, v, 0);
            break;
        }
        case 'u': case 'o': case 'x': case 'X': {
            u64 v;
            switch (sp.len) {
            case LEN_LL: case LEN_I64: case LEN_J:
                v = va_arg(ap, unsigned long long);
                break;
            case LEN_H:
                v = (u16)va_arg(ap, unsigned int);
                break;
            case LEN_HH:
                v = (u8)va_arg(ap, unsigned int);
                break;
            default:
                v = (u32)va_arg(ap, unsigned int);
                break;
            }
            emit_integer(b, sp, conv, false, 0, v);
            break;
        }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G':
        case 'a': case 'A':
            // MSVC's long double is 64 bits and is passed as a double.
            emit_double(b, sp, conv, va_arg(ap, double));
            break;
        case 'p': {
            void* p = va_arg(ap, void*);
            char full[96];
            build_numeric_spec(full, sizeof(full), sp, false, 'X', 8, true);
            int need = snprintf(nullptr, 0, full, (unsigned int)(uptr)p);
            if (need > 0 && fb_reserve(b, (usize)need + 1)) {
                int wrote = snprintf(b->data + b->len, b->cap - b->len, full,
                                    (unsigned int)(uptr)p);
                if (wrote > 0)
                    b->len += (usize)wrote;
            }
            break;
        }
        case 'c': case 'C': {
            int ch = va_arg(ap, int);
            if (string_is_wide(sp, conv, wide_mode)) {
                u16 wc[2] = {(u16)ch, 0};
                emit_u16_field(b, wc, sp);
            } else {
                char cc = (char)ch;
                emit_field(b, &cc, 1, sp);
            }
            break;
        }
        case 's': case 'S': {
            const void* arg = va_arg(ap, const void*);
            if (string_is_wide(sp, conv, wide_mode)) {
                const u16* s = arg ? (const u16*)arg : (const u16*)u"";
                emit_u16_field(b, s, sp);
            } else {
                const char* s = arg ? (const char*)arg : "(null)";
                usize n = strlen(s);
                if (sp.prec >= 0 && (usize)sp.prec < n)
                    n = (usize)sp.prec;
                emit_field(b, s, n, sp);
            }
            break;
        }
        case 'n': {
            void* p = va_arg(ap, void*);
            if (p) {
                switch (sp.len) {
                case LEN_HH: *(i8*)p = (i8)b->len; break;
                case LEN_H: *(i16*)p = (i16)b->len; break;
                case LEN_LL: case LEN_I64: case LEN_J: *(i64*)p = (i64)b->len; break;
                default: *(i32*)p = (i32)b->len; break;
                }
            }
            break;
        }
        default:
            // Unknown conversion: emit it verbatim.
            fb_putn(b, fmt + spec_start, i - spec_start);
            break;
        }
    }
}

static void format_wide_core(FmtBuf* b, const u16* fmt, va_list ap) {
    if (!fmt)
        return;
    i32 need = utf16_to_utf8(fmt, -1, nullptr, 0);
    if (need < 0)
        return;
    char* narrow = (char*)malloc((usize)need + 1);
    if (!narrow)
        return;
    utf16_to_utf8(fmt, -1, narrow, need + 1);
    format_core(b, narrow, ap, true);
    free(narrow);
}

static i32 clamp_len(usize n) {
    return n > 0x7fffffffu ? (i32)0x7fffffff : (i32)n;
}

// Formats a wide format into UTF-16. Writes at most `dst_count` units (a NUL
// only when the whole result fits) and returns the full unit count.
static i32 wide_format_to(u16* dst, u32 dst_count, const u16* fmt, va_list ap) {
    FmtBuf b;
    format_wide_core(&b, fmt, ap);
    i32 needed = utf8_to_utf16(b.data, (i32)b.len, nullptr, 0);
    if (needed < 0)
        needed = 0;
    if (dst && dst_count) {
        utf8_to_utf16(b.data, (i32)b.len, dst, (i32)dst_count);
        if ((u32)needed < dst_count)
            dst[needed] = 0;
    }
    free(b.data);
    return needed;
}

extern "C" i32 MEW4GCDECL crt_vsprintf_s(char* dst, usize dst_size,
                                         const char* fmt, va_list ap) {
    if (!dst || !dst_size || !fmt)
        return -1;
    i32 n = crt_narrow_vformat(dst, dst_size, fmt, ap);
    if (n < 0 || (usize)n >= dst_size) {
        dst[0] = 0;
        return -1;
    }
    return n;
}

extern "C" i32 MEW4GCDECL crt_sprintf_s(char* dst, usize dst_size,
                                        const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = crt_vsprintf_s(dst, dst_size, fmt, ap);
    va_end(ap);
    return n;
}

extern "C" i32 MEW4GCDECL crt_swprintf_s(u16* dst, usize dst_size,
                                         const u16* fmt, ...) {
    if (!dst || !dst_size || !fmt)
        return -1;
    va_list ap;
    va_start(ap, fmt);
    i32 n = wide_format_to(dst, (u32)dst_size, fmt, ap);
    va_end(ap);
    if ((usize)n >= dst_size) {
        dst[0] = 0;
        return -1;
    }
    return n;
}

extern "C" i32 MEW4GCDECL crt_snwprintf_s(u16* dst, usize dst_size,
                                          usize count, const u16* fmt, ...) {
    if (!dst || !dst_size || !fmt)
        return -1;
    usize limit = (count == kTruncate || count >= dst_size) ? dst_size - 1 : count;
    u32 cap = limit >= 0xffffffffu ? 0xffffffffu : (u32)(limit + 1);
    va_list ap;
    va_start(ap, fmt);
    i32 n = wide_format_to(dst, cap, fmt, ap);
    va_end(ap);
    if ((usize)n > limit) {
        if (count != kTruncate)
            dst[0] = 0;
        return -1;
    }
    return n;
}

// ---------------------------------------------------------------------------
// C++ runtime helpers
// ---------------------------------------------------------------------------
// operator new/delete must use the same heap as the CRT's malloc/free
// (HeapAlloc on the process heap): a block from host malloc() is not owned by
// the guest heap, so free()/HeapFree() on it fails and leaks. The guest import
// is also not overridden when the loaded msvcrt.dll already exports it, so a
// native CRT keeps its own allocator.
extern "C" u32 MEW4GAPI GetProcessHeap(void);
extern "C" void* MEW4GAPI HeapAlloc(u32 heap, u32 flags, u32 size);
extern "C" i32 MEW4GAPI HeapFree(u32 heap, u32 flags, void* mem);

extern "C" void* MEW4GCDECL crt_new_array(u32 size) {
    return HeapAlloc(GetProcessHeap(), 0, size ? size : 1);
}

extern "C" void MEW4GCDECL crt_delete_array(void* p) {
    HeapFree(GetProcessHeap(), 0, p);
}

extern "C" i32 MEW4GCDECL crt_cxx_frame_handler3(void*, void*, void*, void*) {
    return 1; // EXCEPTION_CONTINUE_SEARCH
}

// /GS cookie shared with VC2005+ DLLs that link against msvcrt.dll (they
// import the symbol, so a native msvcrt uses its own copy and this one only
// backs the builtin CRT).
u32 g_security_cookie = 0xbb40e64eu;

extern "C" MEW4GCDECL void crt_security_init_cookie(void) {
    u64 seed = (u64)(uptr)&g_security_cookie;
    seed ^= (u64)time(nullptr) << 20;
    seed ^= (u64)(uptr)&seed;
    u32 cookie = (u32)(seed ^ (seed >> 32));
    if (cookie == 0 || cookie == 0xbb40e64eu)
        cookie = 0x5a3c91e7u;
    g_security_cookie = cookie;
}

// VC2005+ SEH registration frame. `scopetable` is the address of the scope
// table's entries XORed with the /GS cookie; the four cookie-offset words sit
// immediately before those entries.
struct Eh4Frame {
    u32 prev;
    u32 handler;
    u32 scopetable;
    i32 trylevel;
    u32 ebp;
};

struct Eh4ScopeEntry {
    i32 prev;
    void* filter;
    void* handler;
};

struct Eh4ExceptionRecord {
    u32 code;
    u32 flags;
    void* record;
    void* address;
    u32 number_parameters;
    u32 information[15];
};

constexpr i32 kEh4TryLevelEnd = -2;
constexpr u32 kUnwinding = 0x2;
constexpr u32 kExitUnwind = 0x4;

static bool eh4_check_cookies(Eh4Frame* frame, u32 cookie, const i32* hdr) {
    // hdr = { GSCookieOffset, GSCookieXOROffset, EHCookieOffset,
    //         EHCookieXOROffset }; negative offsets mean the cookie is absent.
    if (hdr[0] >= 0) {
        u32 gs = *(u32*)((u8*)frame + hdr[0]) ^ (u32)(uptr)((u8*)frame + hdr[1]);
        if (gs != cookie)
            return false;
    }
    if (hdr[2] >= 0) {
        u32 eh = *(u32*)((u8*)frame + hdr[2]) ^ (u32)(uptr)((u8*)frame + hdr[3]);
        if (eh != cookie)
            return false;
    }
    return true;
}

// _local_unwind4: run the __finally action of every scope above `last_level`.
static void eh4_local_unwind(Eh4Frame* frame, u32 cookie, i32 last_level, void* ebp) {
    const Eh4ScopeEntry* st = (const Eh4ScopeEntry*)((uptr)(frame->scopetable ^ cookie) + 16);
    while (frame->trylevel != kEh4TryLevelEnd && frame->trylevel != last_level) {
        i32 level = frame->trylevel;
        if (level < 0) {
            LOG_ERROR("crt: invalid EH4 trylevel %d", level);
            abort();
        }
        frame->trylevel = st[level].prev;
        if (!st[level].filter)
            msvcrt_eh_call_handler(st[level].handler, ebp);
    }
}

// _except_handler4_common(cookie, __security_check_cookie, record, frame,
//                         context, dispatcher): the /GS-aware SEH dispatcher
// used by VC2005+ binaries. Scope entries are those of _except_handler3, but
// the table pointer is cookie-encoded and the try-level chain ends at -2.
extern "C" i32 MEW4GCDECL crt_except_handler4_common(void* cookie_ptr, void* check_cookie,
                                                     void* rec_ptr, void* frame_ptr,
                                                     void* context, void* dispatcher) {
    (void)check_cookie;
    (void)dispatcher;
    Eh4Frame* frame = (Eh4Frame*)frame_ptr;
    Eh4ExceptionRecord* rec = (Eh4ExceptionRecord*)rec_ptr;
    if (!cookie_ptr || !frame || !rec)
        return 1; // EXCEPTION_CONTINUE_SEARCH

    u32 cookie = *(u32*)cookie_ptr;
    uptr scope = (uptr)(frame->scopetable ^ cookie);
    if (!is_guest_range((const void*)(scope + 16), 16 + 3 * sizeof(u32))) {
        LOG_ERROR("crt: corrupt EH4 scope table (frame=%p scope=%p)",
                  (void*)frame, (void*)scope);
        abort();
    }
    const i32* hdr = (const i32*)scope;
    if (!eh4_check_cookies(frame, cookie, hdr)) {
        LOG_ERROR("crt: /GS cookie mismatch (frame=%p)", (void*)frame);
        abort();
    }
    const Eh4ScopeEntry* st = (const Eh4ScopeEntry*)(scope + 16);

    if (rec->flags & (kUnwinding | kExitUnwind)) {
        eh4_local_unwind(frame, cookie, kEh4TryLevelEnd, &frame->ebp);
        return 1;
    }

    void* pointers[2] = {rec, context};
    ((void**)frame)[-1] = pointers;

    i32 trylevel = frame->trylevel;
    while (trylevel != kEh4TryLevelEnd) {
        if (trylevel < 0) {
            LOG_ERROR("crt: invalid EH4 trylevel %d", trylevel);
            abort();
        }
        const Eh4ScopeEntry* entry = &st[trylevel];
        if (entry->filter) {
            i32 disposition = msvcrt_eh_call_filter(entry->filter, pointers, &frame->ebp);
            if (disposition == -1) // EXCEPTION_CONTINUE_EXECUTION
                return 0;
            if (disposition == 1) { // EXCEPTION_EXECUTE_HANDLER
                RtlUnwind(frame, nullptr, rec, nullptr);
                eh4_local_unwind(frame, cookie, trylevel, &frame->ebp);
                frame->trylevel = entry->prev;
                LOG_DEBUG("crt: EH4 __except frame=%p level=%d handler=%p",
                          (void*)frame, trylevel, entry->handler);
                msvcrt_eh_call_finally(entry->handler, &frame->ebp);
            }
        }
        trylevel = entry->prev;
    }
    return 1;
}

} // namespace

static u32* crt_cookie_addr(void) {
    return &g_security_cookie;
}

// Narrow formatting with MSVC _vsnprintf-style truncation: the destination is
// always NUL-terminated, and the full (untruncated) byte count is returned.
extern "C" i32 MEW4GCDECL crt_narrow_vformat(char* dst, usize dst_size,
                                             const char* fmt, va_list ap) {
    FmtBuf b;
    format_core(&b, fmt, ap, false);
    usize total = b.len;
    if (dst && dst_size) {
        usize n = total < dst_size - 1 ? total : dst_size - 1;
        if (n)
            memcpy(dst, b.data, n);
        dst[n] = 0;
    }
    free(b.data);
    return clamp_len(total);
}

// _vsnwprintf: count == 0 reports the length; an exact fit returns `count`
// without a terminator; a longer result returns -1.
extern "C" i32 MEW4GCDECL crt_vsnwprintf_msvc(u16* buffer, u32 count,
                                              const u16* format, va_list args) {
    if (!format || (!buffer && count > 0))
        return -1;
    if (count == 0)
        return wide_format_to(nullptr, 0, format, args);
    // `count` is the number of characters to store, not including the NUL.
    if (count == 0xffffffffu)
        return -1;
    i32 needed = wide_format_to(buffer, count + 1, format, args);
    if ((u32)needed > count)
        return -1;
    return needed;
}

i32 crt_wide_vformat(u16* dst, usize dst_size, const u16* fmt, va_list ap) {
    return wide_format_to(dst, (u32)dst_size, fmt, ap);
}

extern "C" u32 MEW4GAPI LoadLibraryA(const char* name);

void crt_extras_install(void) {
    u32 base = LoadLibraryA("msvcrt.dll");
    Module* m = base ? module_find_by_base(base) : module_find("msvcrt.dll");
    if (!m) {
        LOG_WARN("crt_extras: msvcrt.dll not available");
        return;
    }

    static const ModuleExport exports[] = {
        {"_ftol2", 0, (void*)&mew4g_ftol2, nullptr},
        {"_ftol2_sse", 0, (void*)&mew4g_ftol2_sse, nullptr},
        {"_strtoui64", 0, (void*)&crt_strtoui64, nullptr},
        {"strnlen", 0, (void*)&crt_strnlen, nullptr},
        {"memcpy_s", 0, (void*)&crt_memcpy_s, nullptr},
        {"memmove_s", 0, (void*)&crt_memmove_s, nullptr},
        {"strcpy_s", 0, (void*)&crt_strcpy_s, nullptr},
        {"strncpy_s", 0, (void*)&crt_strncpy_s, nullptr},
        {"strcat_s", 0, (void*)&crt_strcat_s, nullptr},
        {"wcscpy_s", 0, (void*)&crt_wcscpy_s, nullptr},
        {"wcsncpy_s", 0, (void*)&crt_wcsncpy_s, nullptr},
        {"wcscat_s", 0, (void*)&crt_wcscat_s, nullptr},
        {"wcsncat_s", 0, (void*)&crt_wcsncat_s, nullptr},
        {"_wsplitpath_s", 0, (void*)&crt_wsplitpath_s, nullptr},
        {"_wmakepath_s", 0, (void*)&crt_wmakepath_s, nullptr},
        {"sprintf_s", 0, (void*)&crt_sprintf_s, nullptr},
        {"vsprintf_s", 0, (void*)&crt_vsprintf_s, nullptr},
        {"swprintf_s", 0, (void*)&crt_swprintf_s, nullptr},
        {"_snwprintf_s", 0, (void*)&crt_snwprintf_s, nullptr},
        {"??_U@YAPAXI@Z", 0, (void*)&crt_new_array, nullptr},
        {"??_V@YAXPAX@Z", 0, (void*)&crt_delete_array, nullptr},
        {"__CxxFrameHandler3", 0, (void*)&__CxxFrameHandler3, nullptr},
        {"_except_handler4_common", 0, (void*)&crt_except_handler4_common, nullptr},
        {"__security_cookie", 0, (void*)crt_cookie_addr(), nullptr},
        {"__security_init_cookie", 0, (void*)&crt_security_init_cookie, nullptr},
    };

    u32 installed = 0;
    for (u32 i = 0; i < ARRAY_SIZE(exports); i++) {
        // A real Microsoft CRT already implements its own allocator; replacing
        // operator new[] there would cross heaps on delete.
        bool allocator = strcmp(exports[i].name, "??_U@YAPAXI@Z") == 0 ||
                         strcmp(exports[i].name, "??_V@YAXPAX@Z") == 0;
        if (allocator && module_find_export(m, exports[i].name, 0))
            continue;
        if (module_add_export(m, exports[i].name, exports[i].fn))
            installed++;
    }
    LOG_DEBUG("crt_extras: installed %u msvcrt helpers", installed);
}
