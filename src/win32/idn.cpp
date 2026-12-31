// IDNA (RFC 3490), Nameprep (RFC 3491) and Punycode (RFC 3492).
//
// Windows' IdnToAscii/IdnToUnicode/IdnToNameprepUnicode implement the original
// IDNA2003 algorithm. Nameprep is built on utf8proc (NFKC plus full Unicode
// case folding) with the RFC 3454 B.1 mappings and prohibited-character checks;
// Punycode is implemented here directly.

#include "win32/idn.h"

#include "core/unicode.h"

#include <utf8proc.h>

#include <stdlib.h>
#include <string.h>

namespace idn {
namespace {

constexpr u32 kFlagAllowUnassigned = 1u;
constexpr u32 kFlagUseStd3AsciiRules = 2u;
constexpr u32 kKnownFlags = kFlagAllowUnassigned | kFlagUseStd3AsciiRules;

struct CpVec {
    u32* d = nullptr;
    u32 len = 0;
    u32 cap = 0;
};

struct ByteVec {
    u8* d = nullptr;
    u32 len = 0;
    u32 cap = 0;
};

void cp_free(CpVec* v) {
    free(v->d);
    v->d = nullptr;
    v->len = v->cap = 0;
}

void byte_free(ByteVec* v) {
    free(v->d);
    v->d = nullptr;
    v->len = v->cap = 0;
}

bool cp_reserve(CpVec* v, u32 need) {
    if (need <= v->cap)
        return true;
    u32 cap = v->cap ? v->cap : 32;
    while (cap < need) {
        if (cap > 0x7fffffffu)
            return false;
        cap *= 2;
    }
    if ((usize)cap > (usize)-1 / sizeof(u32))
        return false;
    u32* next = (u32*)realloc(v->d, (usize)cap * sizeof(u32));
    if (!next)
        return false;
    v->d = next;
    v->cap = cap;
    return true;
}

bool cp_push(CpVec* v, u32 cp) {
    if (v->len == 0x7fffffffu || !cp_reserve(v, v->len + 1))
        return false;
    v->d[v->len++] = cp;
    return true;
}

bool cp_insert(CpVec* v, u32 index, u32 cp) {
    if (index > v->len || v->len == 0x7fffffffu || !cp_reserve(v, v->len + 1))
        return false;
    memmove(v->d + index + 1, v->d + index, (usize)(v->len - index) * sizeof(u32));
    v->d[index] = cp;
    v->len++;
    return true;
}

bool byte_reserve(ByteVec* v, u32 need) {
    if (need <= v->cap)
        return true;
    u32 cap = v->cap ? v->cap : 64;
    while (cap < need) {
        if (cap > 0x7fffffffu)
            return false;
        cap *= 2;
    }
    u8* next = (u8*)realloc(v->d, cap);
    if (!next)
        return false;
    v->d = next;
    v->cap = cap;
    return true;
}

bool byte_push(ByteVec* v, u8 b) {
    if (v->len == 0x7fffffffu || !byte_reserve(v, v->len + 1))
        return false;
    v->d[v->len++] = b;
    return true;
}

bool byte_append(ByteVec* v, const void* data, u32 n) {
    if (!n)
        return true;
    if (v->len > 0x7fffffffu - n || !byte_reserve(v, v->len + n))
        return false;
    memcpy(v->d + v->len, data, n);
    v->len += n;
    return true;
}

bool append_utf8(ByteVec* v, u32 cp) {
    u8 buf[4];
    u32 n;
    if (cp < 0x80) {
        buf[0] = (u8)cp;
        n = 1;
    } else if (cp < 0x800) {
        buf[0] = (u8)(0xc0 | (cp >> 6));
        buf[1] = (u8)(0x80 | (cp & 0x3f));
        n = 2;
    } else if (cp < 0x10000) {
        buf[0] = (u8)(0xe0 | (cp >> 12));
        buf[1] = (u8)(0x80 | ((cp >> 6) & 0x3f));
        buf[2] = (u8)(0x80 | (cp & 0x3f));
        n = 3;
    } else if (cp <= 0x10ffff) {
        buf[0] = (u8)(0xf0 | (cp >> 18));
        buf[1] = (u8)(0x80 | ((cp >> 12) & 0x3f));
        buf[2] = (u8)(0x80 | ((cp >> 6) & 0x3f));
        buf[3] = (u8)(0x80 | (cp & 0x3f));
        n = 4;
    } else {
        return false;
    }
    return byte_append(v, buf, n);
}

bool is_b1(u32 cp) {
    return cp == 0x00ad || cp == 0x034f || cp == 0x1806 ||
           (cp >= 0x180b && cp <= 0x180d) ||
           (cp >= 0x200b && cp <= 0x200d) ||
           cp == 0x2060 || (cp >= 0xfe00 && cp <= 0xfe0f) ||
           cp == 0xfeff;
}

bool is_noncharacter(u32 cp) {
    if (cp >= 0xfdd0 && cp <= 0xfdef)
        return true;
    return (cp & 0xffffu) == 0xfffeu || (cp & 0xffffu) == 0xffffu;
}

Status validate_cp(u32 cp, bool allow_unassigned) {
    if (cp <= 0x20 || cp == 0x7f)
        return kInvalidName;
    if (cp < 0x80)
        return kOk;
    if (cp >= 0xd800 && cp <= 0xdfff)
        return kNoUnicodeTranslation;
    if (is_noncharacter(cp))
        return kInvalidName;
    if (cp >= 0x2ff0 && cp <= 0x2ffb)
        return kInvalidName;
    if (cp >= 0xfff9 && cp <= 0xfffd)
        return kInvalidName;
    if (cp == 0xe0001 || (cp >= 0xe0020 && cp <= 0xe007f))
        return kInvalidName;
    utf8proc_category_t cat = utf8proc_category((utf8proc_int32_t)cp);
    if (cat == UTF8PROC_CATEGORY_CC || cat == UTF8PROC_CATEGORY_CF ||
        cat == UTF8PROC_CATEGORY_CO || cat == UTF8PROC_CATEGORY_CS)
        return kInvalidName;
    if (cat == UTF8PROC_CATEGORY_CN && !allow_unassigned)
        return kInvalidName;
    return kOk;
}

Status decode_utf16(const u16* src, i32 len, bool map_dots, CpVec* out) {
    for (i32 i = 0; i < len; i++) {
        u32 cp = src[i];
        if (cp >= 0xd800 && cp <= 0xdbff) {
            if (i + 1 >= len || src[i + 1] < 0xdc00 || src[i + 1] > 0xdfff)
                return kNoUnicodeTranslation;
            cp = 0x10000u + ((cp - 0xd800u) << 10) + ((u32)src[++i] - 0xdc00u);
        } else if (cp >= 0xdc00 && cp <= 0xdfff) {
            return kNoUnicodeTranslation;
        }
        if (cp <= 0x20 || cp == 0x7f)
            return kInvalidName;
        if (map_dots && (cp == 0x3002 || cp == 0xff0e || cp == 0xff61))
            cp = '.';
        if (!cp_push(out, cp))
            return kOutOfMemory;
    }
    return kOk;
}

// Applies RFC 3491 Nameprep to a sequence of code points. Dots are preserved;
// callers split labels after the whole string has been prepared.
Status prep_codepoints(const u32* in, u32 len, bool allow_unassigned, CpVec* out) {
    ByteVec utf8;
    for (u32 i = 0; i < len; i++) {
        if (is_b1(in[i]))
            continue;
        if (!append_utf8(&utf8, in[i])) {
            byte_free(&utf8);
            return kOutOfMemory;
        }
    }

    if (utf8.len == 0) {
        byte_free(&utf8);
        return kInvalidName;
    }

    utf8proc_uint8_t* mapped = nullptr;
    unsigned options = UTF8PROC_STABLE | UTF8PROC_COMPAT | UTF8PROC_COMPOSE |
                       UTF8PROC_CASEFOLD;
    utf8proc_ssize_t mapped_len = utf8proc_map(
        utf8.d, (utf8proc_ssize_t)utf8.len, &mapped, options);
    byte_free(&utf8);
    if (mapped_len < 0) {
        if (mapped_len == UTF8PROC_ERROR_NOMEM)
            return kOutOfMemory;
        if (mapped_len == UTF8PROC_ERROR_INVALIDUTF8)
            return kNoUnicodeTranslation;
        return kInvalidName;
    }

    utf8proc_ssize_t pos = 0;
    Status st = kOk;
    while (pos < mapped_len) {
        utf8proc_int32_t cp = 0;
        utf8proc_ssize_t step = utf8proc_iterate(mapped + pos, mapped_len - pos, &cp);
        if (step <= 0) {
            st = kInvalidName;
            break;
        }
        pos += step;
        if (is_b1((u32)cp))
            continue;
        st = validate_cp((u32)cp, allow_unassigned);
        if (st != kOk)
            break;
        if (!cp_push(out, (u32)cp)) {
            st = kOutOfMemory;
            break;
        }
    }
    utf8proc_free(mapped);
    return st;
}

bool is_ldh(u32 cp) {
    return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') ||
           (cp >= '0' && cp <= '9') || cp == '-';
}

Status validate_label(const u32* label, u32 len, u32 flags) {
    if (len == 0)
        return kInvalidName;
    if (flags & kFlagUseStd3AsciiRules) {
        for (u32 i = 0; i < len; i++) {
            if (label[i] < 0x80 && !is_ldh(label[i]))
                return kInvalidName;
        }
        if (label[0] == '-' || label[len - 1] == '-')
            return kInvalidName;
    }
    for (u32 i = 0; i < len; i++) {
        if (label[i] == '.')
            return kInvalidName;
    }

    // RFC 3454 section 6 bidi rules.
    bool randal = false;
    bool lcat = false;
    for (u32 i = 0; i < len; i++) {
        const utf8proc_property_t* prop =
            utf8proc_get_property((utf8proc_int32_t)label[i]);
        utf8proc_bidi_class_t bidi = (utf8proc_bidi_class_t)prop->bidi_class;
        if (bidi == UTF8PROC_BIDI_CLASS_R || bidi == UTF8PROC_BIDI_CLASS_AL)
            randal = true;
        else if (bidi == UTF8PROC_BIDI_CLASS_L)
            lcat = true;
    }
    if (randal) {
        if (lcat)
            return kInvalidName;
        const utf8proc_property_t* first =
            utf8proc_get_property((utf8proc_int32_t)label[0]);
        const utf8proc_property_t* last =
            utf8proc_get_property((utf8proc_int32_t)label[len - 1]);
        if (first->bidi_class != UTF8PROC_BIDI_CLASS_R &&
            first->bidi_class != UTF8PROC_BIDI_CLASS_AL)
            return kInvalidName;
        if (last->bidi_class != UTF8PROC_BIDI_CLASS_R &&
            last->bidi_class != UTF8PROC_BIDI_CLASS_AL)
            return kInvalidName;
    }
    return kOk;
}

u32 adapt_bias(u32 delta, u32 numpoints, bool first_time) {
    delta = first_time ? delta / 700 : delta / 2;
    delta += delta / numpoints;
    u32 k = 0;
    while (delta > 455) { // ((36 - 1) * 26) / 2
        delta /= 35;       // 36 - 1
        k += 36;
    }
    return k + (36 * delta) / (delta + 38);
}

u8 encode_digit(u32 digit) {
    return (u8)(digit < 26 ? 'a' + digit : '0' + (digit - 26));
}

int decode_digit(u8 c) {
    if (c >= 'a' && c <= 'z')
        return c - 'a';
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= '0' && c <= '9')
        return c - '0' + 26;
    return -1;
}

Status punycode_encode(const u32* input, u32 len, ByteVec* out) {
    u32 n = 128;
    u32 delta = 0;
    u32 bias = 72;
    u32 basic = 0;
    for (u32 i = 0; i < len; i++) {
        if (input[i] < 0x80) {
            if (!byte_push(out, (u8)input[i]))
                return kOutOfMemory;
            basic++;
        }
    }
    u32 handled = basic;
    if (basic && !byte_push(out, '-'))
        return kOutOfMemory;

    while (handled < len) {
        u32 m = 0xffffffffu;
        for (u32 i = 0; i < len; i++) {
            if (input[i] >= n && input[i] < m)
                m = input[i];
        }
        if (m == 0xffffffffu)
            return kInvalidName;
        if (m - n > (0xffffffffu - delta) / (handled + 1))
            return kInvalidName;
        delta += (m - n) * (handled + 1);
        n = m;

        for (u32 i = 0; i < len; i++) {
            u32 cp = input[i];
            if (cp < n) {
                if (delta == 0xffffffffu)
                    return kInvalidName;
                delta++;
            }
            if (cp == n) {
                u32 q = delta;
                for (u32 k = 36;; k += 36) {
                    u32 t = k <= bias ? 1 : (k >= bias + 26 ? 26 : k - bias);
                    if (q < t)
                        break;
                    u32 digit = t + (q - t) % (36 - t);
                    if (!byte_push(out, encode_digit(digit)))
                        return kOutOfMemory;
                    q = (q - t) / (36 - t);
                }
                if (!byte_push(out, encode_digit(q)))
                    return kOutOfMemory;
                bias = adapt_bias(delta, handled + 1, handled == basic);
                delta = 0;
                handled++;
            }
        }
        if (delta == 0xffffffffu || n == 0xffffffffu)
            return kInvalidName;
        delta++;
        n++;
    }
    return kOk;
}

Status punycode_decode(const u8* input, u32 len, CpVec* out) {
    if (len == 0)
        return kInvalidName;
    i32 delimiter = -1;
    for (u32 i = 0; i < len; i++) {
        if (input[i] >= 0x80)
            return kInvalidName;
        if (input[i] == '-')
            delimiter = (i32)i;
    }
    u32 pos = 0;
    if (delimiter >= 0) {
        for (u32 i = 0; i < (u32)delimiter; i++) {
            if (!cp_push(out, input[i]))
                return kOutOfMemory;
        }
        pos = (u32)delimiter + 1;
    }
    u32 n = 128;
    u32 i = 0;
    u32 bias = 72;
    while (pos < len) {
        u32 old_i = i;
        u64 w = 1;
        for (u32 k = 36;; k += 36) {
            if (pos >= len)
                return kInvalidName;
            int digit = decode_digit(input[pos++]);
            if (digit < 0)
                return kInvalidName;
            if ((u64)digit > (0xffffffffu - i) / w)
                return kInvalidName;
            i += (u32)((u64)digit * w);
            u32 t = k <= bias ? 1 : (k >= bias + 26 ? 26 : k - bias);
            if ((u32)digit < t)
                break;
            if (w > 0xffffffffu / (36 - t))
                return kInvalidName;
            w *= 36 - t;
        }
        u32 out_len = out->len + 1;
        bias = adapt_bias(i - old_i, out_len, old_i == 0);
        if (i / out_len > 0x10ffffu - n)
            return kInvalidName;
        n += i / out_len;
        i %= out_len;
        if (n > 0x10ffffu || (n >= 0xd800u && n <= 0xdfffu))
            return kInvalidName;
        if (!cp_insert(out, i, n))
            return kOutOfMemory;
        i++;
    }
    return kOk;
}

Status encode_utf16(const u32* cps, u32 len, u16** out, i32* out_len) {
    if (len > 0x7fffffffu / 2)
        return kOutOfMemory;
    u16* buf = (u16*)malloc(((usize)len * 2 + 1) * sizeof(u16));
    if (!buf)
        return kOutOfMemory;
    u32 w = 0;
    for (u32 i = 0; i < len; i++) {
        if (cps[i] <= 0xffffu) {
            buf[w++] = (u16)cps[i];
        } else {
            u32 cp = cps[i] - 0x10000u;
            buf[w++] = (u16)(0xd800u + (cp >> 10));
            buf[w++] = (u16)(0xdc00u + (cp & 0x3ffu));
        }
    }
    buf[w] = 0;
    *out = buf;
    *out_len = (i32)w;
    return kOk;
}

// Converts one already-prepared label into its ASCII/ACE form.
Status label_to_ascii(const u32* label, u32 len, u32 flags, ByteVec* out) {
    if (len == 0 || len > 63)
        return kInvalidName;
    Status st = validate_label(label, len, flags);
    if (st != kOk)
        return st;

    if (len >= 4 && label[0] == 'x' && label[1] == 'n' &&
        label[2] == '-' && label[3] == '-') {
        // Existing ACE label: validate by decoding, Nameprep'ing and
        // re-encoding, then emit the canonical lowercase form.
        ByteVec payload;
        for (u32 i = 4; i < len; i++) {
            if (label[i] >= 0x80 || !byte_push(&payload, (u8)label[i])) {
                byte_free(&payload);
                return kInvalidName;
            }
        }
        CpVec decoded;
        st = punycode_decode(payload.d, payload.len, &decoded);
        CpVec prepared;
        if (st == kOk)
            st = prep_codepoints(decoded.d, decoded.len, (flags & kFlagAllowUnassigned) != 0,
                                 &prepared);
        if (st == kOk)
            st = validate_label(prepared.d, prepared.len, flags);
        bool non_ascii = false;
        if (st == kOk) {
            for (u32 i = 0; i < prepared.len; i++) {
                if (prepared.d[i] >= 0x80) {
                    non_ascii = true;
                    break;
                }
            }
            if (!non_ascii)
                st = kInvalidName;
        }
        ByteVec reencoded;
        if (st == kOk)
            st = punycode_encode(prepared.d, prepared.len, &reencoded);
        if (st == kOk && (reencoded.len != payload.len ||
                          memcmp(reencoded.d, payload.d, reencoded.len) != 0))
            st = kInvalidName;
        if (st == kOk && !byte_append(out, "xn--", 4))
            st = kOutOfMemory;
        if (st == kOk && !byte_append(out, payload.d, payload.len))
            st = kOutOfMemory;
        byte_free(&payload);
        cp_free(&decoded);
        cp_free(&prepared);
        byte_free(&reencoded);
        return st;
    }

    bool ascii_only = true;
    for (u32 i = 0; i < len; i++) {
        if (label[i] >= 0x80) {
            ascii_only = false;
            break;
        }
    }
    if (ascii_only) {
        for (u32 i = 0; i < len; i++) {
            if (!byte_push(out, (u8)label[i]))
                return kOutOfMemory;
        }
        return kOk;
    }

    ByteVec encoded;
    st = punycode_encode(label, len, &encoded);
    if (st != kOk) {
        byte_free(&encoded);
        return st;
    }
    if (encoded.len > 63 - 4) {
        byte_free(&encoded);
        return kInvalidName;
    }
    if (!byte_append(out, "xn--", 4) ||
        !byte_append(out, encoded.d, encoded.len))
        st = kOutOfMemory;
    byte_free(&encoded);
    return st;
}

Status to_ascii_impl(u32 flags, const u16* input, i32 input_len, u16** out, i32* out_len) {
    if (flags & ~kKnownFlags)
        return kInvalidFlags;
    CpVec raw;
    Status st = decode_utf16(input, input_len, true, &raw);
    if (st != kOk) {
        cp_free(&raw);
        return st;
    }
    if (raw.len == 0) {
        cp_free(&raw);
        return kInvalidName;
    }
    CpVec prepared;
    st = prep_codepoints(raw.d, raw.len, (flags & kFlagAllowUnassigned) != 0, &prepared);
    cp_free(&raw);
    if (st != kOk) {
        cp_free(&prepared);
        return st;
    }
    if (prepared.len == 0) {
        cp_free(&prepared);
        return kInvalidName;
    }

    ByteVec ascii;
    u32 i = 0;
    while (i < prepared.len) {
        u32 start = i;
        while (i < prepared.len && prepared.d[i] != '.')
            i++;
        u32 seg_len = i - start;
        if (seg_len == 0) {
            st = kInvalidName;
            break;
        }
        st = label_to_ascii(prepared.d + start, seg_len, flags, &ascii);
        if (st != kOk)
            break;
        if (i < prepared.len) {
            if (!byte_push(&ascii, '.')) {
                st = kOutOfMemory;
                break;
            }
            i++;
            if (i == prepared.len)
                break; // trailing root dot
        }
    }
    cp_free(&prepared);
    if (st != kOk) {
        byte_free(&ascii);
        return st;
    }
    // ASCII bytes -> UTF-16 code units (1:1).
    u16* buf = (u16*)malloc(((usize)ascii.len + 1) * sizeof(u16));
    if (!buf) {
        byte_free(&ascii);
        return kOutOfMemory;
    }
    for (u32 j = 0; j < ascii.len; j++)
        buf[j] = ascii.d[j];
    buf[ascii.len] = 0;
    *out = buf;
    *out_len = (i32)ascii.len;
    byte_free(&ascii);
    return kOk;
}

Status to_unicode_impl(u32 flags, const u16* input, i32 input_len, u16** out, i32* out_len) {
    if (flags & ~kKnownFlags)
        return kInvalidFlags;
    CpVec raw;
    Status st = decode_utf16(input, input_len, true, &raw);
    if (st != kOk) {
        cp_free(&raw);
        return st;
    }
    if (raw.len == 0) {
        cp_free(&raw);
        return kInvalidName;
    }

    CpVec unicode;
    u32 i = 0;
    while (i < raw.len) {
        u32 start = i;
        while (i < raw.len && raw.d[i] != '.')
            i++;
        u32 seg_len = i - start;
        if (seg_len == 0) {
            st = kInvalidName;
            break;
        }
        bool ascii_only = true;
        for (u32 j = 0; j < seg_len; j++) {
            if (raw.d[start + j] >= 0x80) {
                ascii_only = false;
                break;
            }
        }
        if (!ascii_only) {
            CpVec prepared;
            st = prep_codepoints(raw.d + start, seg_len,
                                 (flags & kFlagAllowUnassigned) != 0, &prepared);
            if (st == kOk)
                st = validate_label(prepared.d, prepared.len, flags);
            if (st == kOk) {
                for (u32 j = 0; j < prepared.len; j++) {
                    if (!cp_push(&unicode, prepared.d[j])) {
                        st = kOutOfMemory;
                        break;
                    }
                }
            }
            cp_free(&prepared);
            if (st != kOk)
                break;
        } else {
            if (seg_len > 63) {
                st = kInvalidName;
                break;
            }
            u8 label[64];
            for (u32 j = 0; j < seg_len; j++) {
                u32 cp = raw.d[start + j];
                if (cp >= 'A' && cp <= 'Z')
                    cp += 'a' - 'A';
                label[j] = (u8)cp;
            }
            if (flags & kFlagUseStd3AsciiRules) {
                for (u32 j = 0; j < seg_len; j++) {
                    if (!is_ldh(label[j])) {
                        st = kInvalidName;
                        break;
                    }
                }
                if (st == kOk && (label[0] == '-' || label[seg_len - 1] == '-'))
                    st = kInvalidName;
                if (st != kOk)
                    break;
            }
            if (seg_len >= 4 && label[0] == 'x' && label[1] == 'n' &&
                label[2] == '-' && label[3] == '-') {
                CpVec decoded;
                st = punycode_decode(label + 4, seg_len - 4, &decoded);
                CpVec prepared;
                if (st == kOk)
                    st = prep_codepoints(decoded.d, decoded.len,
                                         (flags & kFlagAllowUnassigned) != 0, &prepared);
                if (st == kOk)
                    st = validate_label(prepared.d, prepared.len, flags);
                bool non_ascii = false;
                if (st == kOk) {
                    for (u32 j = 0; j < prepared.len; j++) {
                        if (prepared.d[j] >= 0x80) {
                            non_ascii = true;
                            break;
                        }
                    }
                    if (!non_ascii)
                        st = kInvalidName;
                }
                ByteVec reencoded;
                if (st == kOk)
                    st = punycode_encode(prepared.d, prepared.len, &reencoded);
                if (st == kOk && (reencoded.len != seg_len - 4 ||
                                  memcmp(reencoded.d, label + 4, reencoded.len) != 0))
                    st = kInvalidName;
                if (st == kOk) {
                    for (u32 j = 0; j < prepared.len; j++) {
                        if (!cp_push(&unicode, prepared.d[j])) {
                            st = kOutOfMemory;
                            break;
                        }
                    }
                }
                cp_free(&decoded);
                cp_free(&prepared);
                byte_free(&reencoded);
                if (st != kOk)
                    break;
            } else {
                for (u32 j = 0; j < seg_len; j++) {
                    if (!cp_push(&unicode, label[j])) {
                        st = kOutOfMemory;
                        break;
                    }
                }
                if (st != kOk)
                    break;
            }
        }
        if (i < raw.len) {
            if (!cp_push(&unicode, '.')) {
                st = kOutOfMemory;
                break;
            }
            i++;
            if (i == raw.len)
                break; // trailing root dot
        }
    }
    cp_free(&raw);
    if (st != kOk) {
        cp_free(&unicode);
        return st;
    }
    st = encode_utf16(unicode.d, unicode.len, out, out_len);
    cp_free(&unicode);
    return st;
}

Status nameprep_impl(u32 flags, const u16* input, i32 input_len, u16** out, i32* out_len) {
    if (flags & ~kKnownFlags)
        return kInvalidFlags;
    CpVec raw;
    Status st = decode_utf16(input, input_len, false, &raw);
    if (st != kOk) {
        cp_free(&raw);
        return st;
    }
    if (raw.len == 0) {
        cp_free(&raw);
        return kInvalidName;
    }
    CpVec prepared;
    st = prep_codepoints(raw.d, raw.len, (flags & kFlagAllowUnassigned) != 0, &prepared);
    cp_free(&raw);
    if (st != kOk) {
        cp_free(&prepared);
        return st;
    }
    if (prepared.len == 0) {
        cp_free(&prepared);
        return kInvalidName;
    }

    // Validate each dot-separated label (STD3 rules, bidi, no embedded dots
    // after splitting, etc.) while keeping the Nameprep output verbatim.
    u32 i = 0;
    while (i < prepared.len) {
        u32 start = i;
        while (i < prepared.len && prepared.d[i] != '.')
            i++;
        u32 seg_len = i - start;
        if (seg_len == 0) {
            st = kInvalidName;
            break;
        }
        st = validate_label(prepared.d + start, seg_len, flags);
        if (st != kOk)
            break;
        if (i < prepared.len) {
            i++;
            if (i == prepared.len)
                break; // trailing root dot
        }
    }
    if (st != kOk) {
        cp_free(&prepared);
        return st;
    }
    st = encode_utf16(prepared.d, prepared.len, out, out_len);
    cp_free(&prepared);
    return st;
}

} // namespace

Status to_ascii(u32 flags, const u16* input, i32 input_len, u16** out, i32* out_len) {
    return to_ascii_impl(flags, input, input_len, out, out_len);
}

Status to_unicode(u32 flags, const u16* input, i32 input_len, u16** out, i32* out_len) {
    return to_unicode_impl(flags, input, input_len, out, out_len);
}

Status nameprep(u32 flags, const u16* input, i32 input_len, u16** out, i32* out_len) {
    return nameprep_impl(flags, input, input_len, out, out_len);
}

} // namespace idn
