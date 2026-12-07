#pragma once

#include "core/common.h"

i32 string_len_a(const char* s);
i32 string_len_w(const u16* s);

// Returns number of bytes/units needed excluding the terminator.
i32 utf16_to_utf8(const u16* src, i32 src_len, char* dst, i32 dst_cap);
i32 utf8_to_utf16(const char* src, i32 src_len, u16* dst, i32 dst_cap);

// Active ANSI code page (Windows-1252) <-> UTF-8 conversions for Win32 *A APIs.
// Always NUL-terminate when dst && dst_cap > 0 (for nul_terminated or truncated
// input) without splitting multi-byte UTF-8 sequences.
i32 acp_to_utf8(const char* src, i32 src_len, char* dst, i32 dst_cap);
i32 utf8_to_acp(const char* src, i32 src_len, char* dst, i32 dst_cap);

u32 cp_to_utf8(u32 codepage, const char* src, i32 src_len, char* dst, i32 dst_cap);
u32 cp_from_utf8(u32 codepage, const char* src, i32 src_len, u16* dst, i32 dst_cap);
