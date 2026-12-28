// normaliz.dll: forwards to the kernel32/kernelbase IDN and normalization
// entry points, matching Windows' Normaliz.dll export surface.

#include "win32/normaliz.h"

#include "core/common.h"
#include "module/module.h"
#include "win32/win32.h"

extern "C" i32 MEW4GAPI IdnToAscii(u32 flags, const u16* input, i32 input_len,
                                   u16* output, i32 output_cap);
extern "C" i32 MEW4GAPI IdnToUnicode(u32 flags, const u16* input, i32 input_len,
                                     u16* output, i32 output_cap);
extern "C" i32 MEW4GAPI IdnToNameprepUnicode(u32 flags, const u16* input, i32 input_len,
                                             u16* output, i32 output_cap);
extern "C" BOOL MEW4GAPI IsNormalizedString(i32 form, const u16* str, i32 len);
extern "C" i32 MEW4GAPI NormalizeString(i32 form, const u16* src, i32 src_len,
                                        u16* dst, i32 dst_cap);

static const ModuleExport g_normaliz_exports[] = {
    {"IdnToAscii", 1, (void*)&IdnToAscii, nullptr},
    {"IdnToNameprepUnicode", 2, (void*)&IdnToNameprepUnicode, nullptr},
    {"IdnToUnicode", 3, (void*)&IdnToUnicode, nullptr},
    {"IsNormalizedString", 4, (void*)&IsNormalizedString, nullptr},
    {"NormalizeString", 5, (void*)&NormalizeString, nullptr},
};

void normaliz_init(void) {
    Module* m = module_register_builtin("normaliz.dll", g_normaliz_exports,
                                        (u32)ARRAY_SIZE(g_normaliz_exports), 1,
                                        nullptr);
    if (m)
        module_mark_ordinals(m);
}
