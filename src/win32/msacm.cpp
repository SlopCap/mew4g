// Minimal ACM (audio compression manager). FMOD imports acmStreamOpen and
// falls back to its internal decoders when ACM reports "not supported", which
// is the correct behavior for the formats mew4g lets the host decode via
// FMOD/OpenAL.

#include "win32/msacm.h"

#include "win32/win32.h"
#include "module/module.h"

namespace {

constexpr u32 kMmsyserrInvalHandle = 5;
constexpr u32 kMmsyserrNotSupported = 8;
constexpr u32 kAcmErrNotPossible = 512;
constexpr u32 kAcmMetricMaxSizeFormat = 50;

u32 MEW4GAPI acmGetVersion(void) {
    return 0x04000000;
}

u32 MEW4GAPI acmMetrics(void* hao, u32 metric, void* output) {
    (void)hao;
    if (output) {
        if (metric == kAcmMetricMaxSizeFormat)
            *(u32*)output = 50; // >= sizeof(WAVEFORMATEXTENSIBLE)
        else
            *(u32*)output = 0;
    }
    return 0;
}

u32 MEW4GAPI acmStreamOpen(void** stream, void* driver, const void* src,
                           const void* dst, const void* filter, u32 callback,
                           u32 instance, u32 flags) {
    (void)driver;
    (void)src;
    (void)dst;
    (void)filter;
    (void)callback;
    (void)instance;
    (void)flags;
    if (stream)
        *stream = nullptr;
    return kMmsyserrNotSupported;
}

u32 MEW4GAPI acmStreamClose(void* stream, u32 flags) {
    (void)flags;
    if (!stream)
        return kMmsyserrInvalHandle;
    return 0;
}

u32 MEW4GAPI acmStreamPrepareHeader(void* stream, void* header, u32 flags) {
    (void)stream;
    (void)header;
    (void)flags;
    return kAcmErrNotPossible;
}

u32 MEW4GAPI acmStreamUnprepareHeader(void* stream, void* header, u32 flags) {
    (void)stream;
    (void)header;
    (void)flags;
    return kAcmErrNotPossible;
}

u32 MEW4GAPI acmStreamConvert(void* stream, void* header, u32 flags) {
    (void)stream;
    (void)header;
    (void)flags;
    return kAcmErrNotPossible;
}

u32 MEW4GAPI acmStreamReset(void* stream, u32 flags) {
    (void)stream;
    (void)flags;
    return kAcmErrNotPossible;
}

u32 MEW4GAPI acmStreamSize(void* stream, u32 input_size, u32* output_size,
                           u32 flags) {
    (void)stream;
    (void)input_size;
    (void)flags;
    if (output_size)
        *output_size = 0;
    return kAcmErrNotPossible;
}

u32 MEW4GAPI acmFormatSuggest(void* driver, const void* src, void* dst,
                              u32 size, u32 flags) {
    (void)driver;
    (void)src;
    (void)dst;
    (void)size;
    (void)flags;
    return kAcmErrNotPossible;
}

} // namespace

static const ModuleExport g_msacm_exports[] = {
    {"acmGetVersion", 0, (void*)&acmGetVersion, nullptr},
    {"acmMetrics", 0, (void*)&acmMetrics, nullptr},
    {"acmStreamOpen", 0, (void*)&acmStreamOpen, nullptr},
    {"acmStreamClose", 0, (void*)&acmStreamClose, nullptr},
    {"acmStreamPrepareHeader", 0, (void*)&acmStreamPrepareHeader, nullptr},
    {"acmStreamUnprepareHeader", 0, (void*)&acmStreamUnprepareHeader, nullptr},
    {"acmStreamConvert", 0, (void*)&acmStreamConvert, nullptr},
    {"acmStreamReset", 0, (void*)&acmStreamReset, nullptr},
    {"acmStreamSize", 0, (void*)&acmStreamSize, nullptr},
    {"acmFormatSuggest", 0, (void*)&acmFormatSuggest, nullptr},
};

void msacm_init(void) {
    module_register_builtin("msacm32.dll", g_msacm_exports,
                            (u32)ARRAY_SIZE(g_msacm_exports), 0, nullptr);
}
