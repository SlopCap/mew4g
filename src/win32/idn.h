#pragma once

#include "core/common.h"

// RFC 3490 IDNA conversion (Nameprep + Punycode), backed by utf8proc.
// The input length is the number of UTF-16 units to process, excluding any
// terminator. On success *out receives a malloc'd UTF-16 string (without a
// terminator) and *out_len its length in units. The caller frees *out.
namespace idn {

enum Status : u32 {
    kOk = 0,
    kInvalidFlags,
    kInvalidName,
    kNoUnicodeTranslation,
    kOutOfMemory,
};

Status to_ascii(u32 flags, const u16* input, i32 input_len, u16** out, i32* out_len);
Status to_unicode(u32 flags, const u16* input, i32 input_len, u16** out, i32* out_len);
Status nameprep(u32 flags, const u16* input, i32 input_len, u16** out, i32* out_len);

} // namespace idn
