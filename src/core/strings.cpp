#include "core/strings.h"
#include "core/unicode.h"

i32 string_len_a(const char* s) {
    if (!s)
        return 0;
    i32 n = 0;
    while (s[n])
        n++;
    return n;
}

i32 string_len_w(const u16* s) {
    if (!s)
        return 0;
    i32 n = 0;
    while (s[n])
        n++;
    return n;
}

i32 utf16_to_utf8(const u16* src, i32 src_len, char* dst, i32 dst_cap) {
    if (!src) {
        if (dst && dst_cap > 0)
            dst[0] = 0;
        return 0;
    }
    bool nul_terminated = src_len < 0;
    if (src_len < 0) {
        src_len = 0;
        while (src[src_len])
            src_len++;
    }
    i32 out = 0;
    i32 written = 0;
    bool truncated = false;
    for (i32 i = 0; i < src_len; i++) {
        u32 cp = src[i];
        if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (i + 1 < src_len && src[i + 1] >= 0xDC00 && src[i + 1] <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (src[++i] - 0xDC00);
            } else {
                cp = 0xFFFD;
            }
        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            cp = 0xFFFD;
        }
        u8 buf[4];
        int n;
        if (cp < 0x80) {
            buf[0] = (u8)cp;
            n = 1;
        } else if (cp < 0x800) {
            buf[0] = (u8)(0xC0 | (cp >> 6));
            buf[1] = (u8)(0x80 | (cp & 0x3F));
            n = 2;
        } else if (cp < 0x10000) {
            buf[0] = (u8)(0xE0 | (cp >> 12));
            buf[1] = (u8)(0x80 | ((cp >> 6) & 0x3F));
            buf[2] = (u8)(0x80 | (cp & 0x3F));
            n = 3;
        } else {
            buf[0] = (u8)(0xF0 | (cp >> 18));
            buf[1] = (u8)(0x80 | ((cp >> 12) & 0x3F));
            buf[2] = (u8)(0x80 | ((cp >> 6) & 0x3F));
            buf[3] = (u8)(0x80 | (cp & 0x3F));
            n = 4;
        }
        if (dst && !truncated && out + n <= dst_cap) {
            memcpy(dst + out, buf, n);
            written = out + n;
        } else {
            truncated = true;
        }
        out += n;
    }
    // Match Win32: an exactly-sized buffer gets no terminator. Writing one
    // here would clobber the final character; callers that convert with an
    // explicit length (MultiByteToWideChar with cbMultiByte > 0) pass a buffer
    // sized to that length. NUL-terminated input and real truncation keep the
    // defensive terminator without leaving uninitialized gap bytes or splitting
    // a multi-byte UTF-8 sequence.
    if (dst && out < dst_cap) {
        dst[out] = 0;
    } else if (dst && dst_cap > 0 && (nul_terminated || out > dst_cap)) {
        i32 term = written < dst_cap ? written : dst_cap - 1;
        if (term > 0 && term < written) {
            while (term > 0 && ((u8)dst[term] & 0xC0) == 0x80)
                term--;
        }
        dst[term] = 0;
    }
    return out;
}

i32 utf8_to_utf16(const char* src, i32 src_len, u16* dst, i32 dst_cap) {
    if (!src) {
        if (dst && dst_cap > 0)
            dst[0] = 0;
        return 0;
    }
    bool nul_terminated = src_len < 0;
    if (src_len < 0)
        src_len = string_len_a(src);

    i32 out = 0;
    i32 written = 0;
    bool truncated = false;
    for (i32 i = 0; i < src_len;) {
        u8 c = (u8)src[i++];
        u32 cp;
        int extra = 0;
        if (c < 0x80) cp = c;
        else if (c >= 0xC2 && c <= 0xDF) { cp = c & 0x1F; extra = 1; }
        else if (c >= 0xE0 && c <= 0xEF) { cp = c & 0x0F; extra = 2; }
        else if (c >= 0xF0 && c <= 0xF4) { cp = c & 0x07; extra = 3; }
        else cp = 0xFFFD;
        for (int k = 0; k < extra; ++k) {
            if (i >= src_len) { cp = 0xFFFD; break; }
            u8 cc = (u8)src[i];
            if ((cc & 0xC0) != 0x80 ||
                (k == 0 && ((c == 0xE0 && cc < 0xA0) ||
                            (c == 0xED && cc >= 0xA0) ||
                            (c == 0xF0 && cc < 0x90) ||
                            (c == 0xF4 && cc >= 0x90)))) {
                cp = 0xFFFD;
                break;
            }
            ++i;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (cp >= 0x10000) {
            cp -= 0x10000;
            if (dst && !truncated && out + 2 <= dst_cap) {
                dst[out] = (u16)(0xD800 + (cp >> 10));
                dst[out + 1] = (u16)(0xDC00 + (cp & 0x3FF));
                written = out + 2;
            } else {
                truncated = true;
            }
            out += 2;
        } else {
            if (dst && !truncated && out < dst_cap) {
                dst[out] = (u16)cp;
                written = out + 1;
            } else {
                truncated = true;
            }
            out++;
        }
    }
    // See utf16_to_utf8: never overwrite data in an exactly-sized buffer, and
    // never leave uninitialized gap units or an unpaired high surrogate.
    if (dst && out < dst_cap) {
        dst[out] = 0;
    } else if (dst && dst_cap > 0 && (nul_terminated || out > dst_cap)) {
        i32 term = written < dst_cap ? written : dst_cap - 1;
        if (term > 0 && dst[term - 1] >= 0xD800 && dst[term - 1] <= 0xDBFF)
            term--;
        dst[term] = 0;
    }
    return out;
}

i32 acp_to_utf8(const char* src, i32 src_len, char* dst, i32 dst_cap) {
    if (!src) {
        if (dst && dst_cap > 0)
            dst[0] = 0;
        return 0;
    }
    bool nul_terminated = src_len < 0;
    if (src_len < 0)
        src_len = string_len_a(src);
    i32 out = 0;
    i32 written = 0;
    bool truncated = false;
    for (i32 i = 0; i < src_len; i++) {
        u32 cp = unicode::codepage_to_wide(1252, (u8)src[i]);
        u8 buf[3];
        int n;
        if (cp < 0x80) {
            buf[0] = (u8)cp;
            n = 1;
        } else if (cp < 0x800) {
            buf[0] = (u8)(0xC0 | (cp >> 6));
            buf[1] = (u8)(0x80 | (cp & 0x3F));
            n = 2;
        } else {
            buf[0] = (u8)(0xE0 | (cp >> 12));
            buf[1] = (u8)(0x80 | ((cp >> 6) & 0x3F));
            buf[2] = (u8)(0x80 | (cp & 0x3F));
            n = 3;
        }
        if (dst && !truncated && out + n <= dst_cap) {
            memcpy(dst + out, buf, (usize)n);
            written = out + n;
        } else {
            truncated = true;
        }
        out += n;
    }
    if (dst && out < dst_cap) {
        dst[out] = 0;
    } else if (dst && dst_cap > 0 && (nul_terminated || out > dst_cap)) {
        i32 term = written < dst_cap ? written : dst_cap - 1;
        if (term > 0 && term < written) {
            while (term > 0 && ((u8)dst[term] & 0xC0) == 0x80)
                term--;
        }
        dst[term] = 0;
    }
    return out;
}

i32 utf8_to_acp(const char* src, i32 src_len, char* dst, i32 dst_cap) {
    if (!src) {
        if (dst && dst_cap > 0)
            dst[0] = 0;
        return 0;
    }
    bool nul_terminated = src_len < 0;
    if (src_len < 0)
        src_len = string_len_a(src);
    i32 out = 0;
    for (i32 i = 0; i < src_len;) {
        u8 c = (u8)src[i++];
        u32 cp;
        int extra = 0;
        if (c < 0x80) cp = c;
        else if (c >= 0xC2 && c <= 0xDF) { cp = c & 0x1F; extra = 1; }
        else if (c >= 0xE0 && c <= 0xEF) { cp = c & 0x0F; extra = 2; }
        else if (c >= 0xF0 && c <= 0xF4) { cp = c & 0x07; extra = 3; }
        else cp = 0xFFFD;
        for (int k = 0; k < extra; ++k) {
            if (i >= src_len) { cp = 0xFFFD; break; }
            u8 cc = (u8)src[i];
            if ((cc & 0xC0) != 0x80 ||
                (k == 0 && ((c == 0xE0 && cc < 0xA0) ||
                            (c == 0xED && cc >= 0xA0) ||
                            (c == 0xF0 && cc < 0x90) ||
                            (c == 0xF4 && cc >= 0x90)))) {
                cp = 0xFFFD;
                break;
            }
            ++i;
            cp = (cp << 6) | (cc & 0x3F);
        }
        i32 mapped = cp <= 0xFFFF ? unicode::wide_to_codepage(1252, (u16)cp) : -1;
        char b = (char)(mapped >= 0 ? mapped : '?');
        if (dst && out < dst_cap)
            dst[out] = b;
        out++;
    }
    if (dst && out < dst_cap) {
        dst[out] = 0;
    } else if (dst && dst_cap > 0 && (nul_terminated || out > dst_cap)) {
        dst[dst_cap - 1] = 0;
    }
    return out;
}

u32 cp_to_utf8(u32 codepage, const char* src, i32 src_len, char* dst, i32 dst_cap) {
    if (!src) {
        if (dst && dst_cap > 0)
            dst[0] = 0;
        return 0;
    }
    if (src_len < 0)
        src_len = string_len_a(src);
    if (codepage == 65001) {
        if (dst && dst_cap > 0) {
            i32 c = src_len < dst_cap - 1 ? src_len : dst_cap - 1;
            memcpy(dst, src, (usize)c);
            dst[c] = 0;
        }
        return (u32)src_len;
    }
    if (codepage == 0 || codepage == 3 || codepage == 1252)
        return (u32)acp_to_utf8(src, src_len, dst, dst_cap);
    i32 wlen = codepage == 932
                   ? unicode::cp932_to_utf16(src, src_len, nullptr, 0, false)
                   : src_len;
    if (wlen <= 0) {
        if (dst && dst_cap > 0)
            dst[0] = 0;
        return 0;
    }
    u16* wide = (u16*)malloc((usize)wlen * sizeof(u16));
    if (!wide)
        return 0;
    if (codepage == 932) {
        unicode::cp932_to_utf16(src, src_len, wide, wlen, false);
    } else {
        for (i32 i = 0; i < src_len; ++i)
            wide[i] = unicode::codepage_to_wide(codepage, (u8)src[i]);
    }
    i32 n = utf16_to_utf8(wide, wlen, dst, dst_cap);
    free(wide);
    return (u32)(n > 0 ? n : 0);
}

u32 cp_from_utf8(u32 codepage, const char* src, i32 src_len, u16* dst, i32 dst_cap) {
    (void)codepage;
    i32 n = utf8_to_utf16(src, src_len, dst, dst_cap);
    return (u32)(n > 0 ? n : 0);
}
