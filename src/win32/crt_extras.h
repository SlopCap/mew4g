#pragma once

#include "core/common.h"
#include <stdarg.h>

// Format a Windows UTF-16 string using the wide CRT's argument conventions.
i32 crt_wide_vformat(u16* dst, usize dst_size, const u16* fmt, va_list ap);

extern "C" {

// Format a narrow format string with MSVC printf conventions. The destination
// is NUL-terminated and the full (untruncated) byte count is returned.
i32 crt_narrow_vformat(char* dst, usize dst_size, const char* fmt, va_list ap);

// _vsnwprintf with MSVC truncation semantics: count == 0 reports the length,
// an exact fit returns `count`, and a longer result returns -1.
i32 crt_vsnwprintf_msvc(u16* buffer, u32 count, const u16* fmt, va_list args);

} // extern "C"

// Adds the CRT helpers that DXVK's D3D10 layer needs (via the native
// d3dcompiler_47.dll) to the game's msvcrt module. The msvcrt.dll shipped with
// older games lacks the secure-CRT functions, the float-to-int helpers and the
// modern C++ runtime entry points, so imports would otherwise bind to the
// terminating unimplemented-export stub.
void crt_extras_install(void);
