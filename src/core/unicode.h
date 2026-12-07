#pragma once

#include "core/common.h"

// UTF-16 helpers for the Win32 wide-character APIs, backed by utf8proc.
//
// Windows reports case mappings, character classes and normalization in terms
// of Unicode code points, while guest strings are UTF-16. Every helper here
// decodes surrogate pairs before consulting the tables, so astral characters
// behave like they do on Windows instead of being classified as two unrelated
// units. The tables are utf8proc's; the Win32 semantics (which category counts
// as whitespace, which mapping is simple) are ours.
namespace unicode {

// UTF-16 units (1 or 2) that encode the character starting at s[i], clamped to
// what fits in [i, len). An unpaired surrogate counts as one unit.
i32 units_at(const u16* s, i32 len, i32 i);

// Code point at s[i]; *units receives units_at(s, len, i).
u32 cp_at(const u16* s, i32 len, i32 i, i32* units);

// Writes the UTF-16 encoding of cp (1 or 2 units) and returns the count.
i32 encode(u32 cp, u16* dst);

// Simple (single code point) case mappings, as used by LCMapString.
u32 to_lower(u32 cp);
u32 to_upper(u32 cp);

bool is_upper(u32 cp);
bool is_lower(u32 cp);
bool is_alpha(u32 cp);
bool is_digit(u32 cp);      // Unicode category Nd
bool is_space(u32 cp);
bool is_punct(u32 cp);      // Unicode category P*
bool is_cntrl(u32 cp);      // Unicode category Cc
bool is_xdigit(u32 cp);     // ASCII 0-9, A-F, a-f

// Mapping flags for map().
enum MapFlag : u32 {
    kLower     = 1u << 0,  // simple lowercase mapping
    kUpper     = 1u << 1,  // simple uppercase mapping
    kCompose   = 1u << 2,  // NFC: recompose canonical decompositions
    kDecompose = 1u << 3,  // NFD: canonical decomposition
    kCompat    = 1u << 4,  // NFKD/NFKC: compatibility decomposition
};

// Applies the requested mappings to src[0..len). Returns the number of UTF-16
// units the result needs; when dst has room for that many units the result is
// also written there. Returns -1 if the input cannot be mapped (unpaired
// surrogate in a normalization pass, or out of memory).
//
// Case mapping alone never changes the length, so it takes a fast path that
// does not allocate. Normalization runs through utf8proc.
i32 map(const u16* src, i32 len, u16* dst, i32 cap, u32 flags);

// Case-insensitive, code-unit ordered comparison of two UTF-16 strings using
// simple case mappings. Returns <0, 0 or >0.
i32 compare_fold(const u16* a, i32 alen, const u16* b, i32 blen);

// Windows single-byte code pages the runtime models: OEM 437, Windows-1250..1258,
// ISO-8859-1 (28591), and US-ASCII (20127). Bytes below 0x80 map to themselves;
// undefined bytes map to their own value, matching Windows.
bool codepage_is_single_byte(u32 codepage);
u16 codepage_to_wide(u32 codepage, u8 byte);

// Byte for a UTF-16 unit in the given code page, or -1 when the character is
// not representable in it.
i32 wide_to_codepage(u32 codepage, u16 unit);

// Shift-JIS / Windows-31J (CP932) conversion.
// Returns UTF-16 units needed (or written if dst && cap >= need), or -1 if
// `err_invalid` is true and an invalid/truncated byte sequence is encountered.
i32 cp932_to_utf16(const char* src, i32 src_len, u16* dst, i32 cap, bool err_invalid);
// Returns CP932 bytes needed (or written if dst && cap >= need). Sets *used_def
// when any character fell back to def_char ('?' if null).
i32 utf16_to_cp932(const u16* src, i32 src_len, char* dst, i32 cap,
                   const char* def_char, bool* used_def);

// Case-insensitive UTF-8 string comparison using Unicode simple case folding.
bool utf8_iequals(const char* a, const char* b);

// Collation flags, using the Win32 NORM_*/SORT_* bit values so callers can pass
// their flags straight through. Bits outside this set are ignored.
enum CollateFlag : u32 {
    kCollateIgnoreCase      = 0x00000001, // NORM_IGNORECASE
    kCollateIgnoreNonSpace  = 0x00000002, // NORM_IGNORENONSPACE
    kCollateIgnoreSymbols   = 0x00000004, // NORM_IGNORESYMBOLS
    kCollateStringSort      = 0x00001000, // SORT_STRINGSORT
    kCollateIgnoreKanaType  = 0x00010000, // NORM_IGNOREKANATYPE
    kCollateIgnoreWidth     = 0x00020000, // NORM_IGNOREWIDTH
    kCollateLinguisticCase  = 0x08000000, // NORM_LINGUISTIC_CASING
};

// Builds a language-neutral collation key with UCA-style levels: primary
// weights ignore case and combining marks, secondary weights order accented
// forms after plain ones, tautiary weights put lowercase before uppercase.
// The weights come from utf8proc's decomposition, case and category data; the
// multi-level structure is what makes "cafe" sort before "caf\u00e9" and both
// before case variants, as Windows does.
//
// Word sort (the default) drops punctuation at every level; SORT_STRINGSORT
// keeps it as a weighted character. NORM_IGNOREWIDTH folds fullwidth ASCII,
// the ideographic space and halfwidth katakana.
//
// The key is a byte string with no embedded NUL, so it can be compared with
// memcmp or as a C string. Returns the number of bytes the key needs, including
// the terminating NUL byte; dst may be null to ask for the size. Only invalid
// arguments return -1.
i32 collation_key(const u16* src, i32 len, u8* dst, i32 cap, u32 flags);

// Compares two strings with the same collation that collation_key builds, so
// that CompareStringW and LCMAP_SORTKEY agree. Returns <0, 0 or >0. Both sides
// are walked with fixed stack buffers: no allocation, at any string length.
i32 compare_collated(const u16* a, i32 alen, const u16* b, i32 blen, u32 flags);

} // namespace unicode
