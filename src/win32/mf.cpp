// msdmo.dll, mfplat.dll, mf.dll: minimal DirectShow DMO & Media Foundation
// builtins. Media Foundation reports E_NOTIMPL from MFStartup/factory calls so
// optional recording/capture paths disable themselves cleanly while DMO media
// type lifetime helpers (MoInitMediaType / MoFreeMediaType / ...) work.

#include "win32/mf.h"
#include "core/common.h"
#include "core/fp_state.h"
#include "module/module.h"
#include "win32/win32.h"

#include <string.h>

extern "C" void* MEW4GAPI CoTaskMemAlloc(u32 size);
extern "C" void MEW4GAPI CoTaskMemFree(void* ptr);

namespace {

constexpr i32 S_OK_ = 0;
constexpr i32 E_NOTIMPL_ = (i32)0x80004001u;
constexpr i32 E_POINTER_ = (i32)0x80004003u;
constexpr i32 E_OUTOFMEMORY_ = (i32)0x8007000Eu;

struct DmoMediaType {
    GUID majortype;
    GUID subtype;
    BOOL bFixedSizeSamples;
    BOOL bTemporalCompression;
    u32 lSampleSize;
    GUID formattype;
    void* pUnk;
    u32 cbFormat;
    u8* pbFormat;
};

static_assert(sizeof(DmoMediaType) == 0x48, "DMO_MEDIA_TYPE x86 layout");

typedef u32(MEW4GAPI* IUnknownAddRefFn)(void*);
typedef u32(MEW4GAPI* IUnknownReleaseFn)(void*);

// --- msdmo.dll -------------------------------------------------------------

i32 MEW4GAPI msdmo_MoInitMediaType(DmoMediaType* pmt, u32 cbFormat) {
    if (!pmt)
        return E_POINTER_;
    memset(pmt, 0, sizeof(*pmt));
    if (cbFormat) {
        pmt->pbFormat = (u8*)CoTaskMemAlloc(cbFormat);
        if (!pmt->pbFormat)
            return E_OUTOFMEMORY_;
        pmt->cbFormat = cbFormat;
    }
    return S_OK_;
}

i32 MEW4GAPI msdmo_MoFreeMediaType(DmoMediaType* pmt) {
    if (!pmt)
        return E_POINTER_;
    if (pmt->pUnk) {
        void** vt = *(void***)pmt->pUnk;
        if (vt && vt[2]) {
            GuestCallFp fp;
            ((IUnknownReleaseFn)vt[2])(pmt->pUnk);
        }
        pmt->pUnk = nullptr;
    }
    if (pmt->pbFormat) {
        CoTaskMemFree(pmt->pbFormat);
        pmt->pbFormat = nullptr;
    }
    pmt->cbFormat = 0;
    return S_OK_;
}

i32 MEW4GAPI msdmo_MoCopyMediaType(DmoMediaType* dst, const DmoMediaType* src) {
    if (!dst || !src)
        return E_POINTER_;
    *dst = *src;
    dst->pbFormat = nullptr;
    dst->cbFormat = 0;
    if (src->pUnk) {
        void** vt = *(void***)src->pUnk;
        if (vt && vt[1]) {
            GuestCallFp fp;
            ((IUnknownAddRefFn)vt[1])(src->pUnk);
        }
    }
    if (src->cbFormat && src->pbFormat) {
        dst->pbFormat = (u8*)CoTaskMemAlloc(src->cbFormat);
        if (!dst->pbFormat) {
            if (dst->pUnk) {
                void** vt = *(void***)dst->pUnk;
                if (vt && vt[2]) {
                    GuestCallFp fp;
                    ((IUnknownReleaseFn)vt[2])(dst->pUnk);
                }
                dst->pUnk = nullptr;
            }
            return E_OUTOFMEMORY_;
        }
        memcpy(dst->pbFormat, src->pbFormat, src->cbFormat);
        dst->cbFormat = src->cbFormat;
    }
    return S_OK_;
}

i32 MEW4GAPI msdmo_MoCreateMediaType(DmoMediaType** ppmt, u32 cbFormat) {
    if (!ppmt)
        return E_POINTER_;
    *ppmt = nullptr;
    DmoMediaType* mt = (DmoMediaType*)CoTaskMemAlloc(sizeof(DmoMediaType));
    if (!mt)
        return E_OUTOFMEMORY_;
    i32 hr = msdmo_MoInitMediaType(mt, cbFormat);
    if (hr < 0) {
        CoTaskMemFree(mt);
        return hr;
    }
    *ppmt = mt;
    return S_OK_;
}

i32 MEW4GAPI msdmo_MoDeleteMediaType(DmoMediaType* pmt) {
    if (!pmt)
        return E_POINTER_;
    msdmo_MoFreeMediaType(pmt);
    CoTaskMemFree(pmt);
    return S_OK_;
}

i32 MEW4GAPI msdmo_DMOEnum(const GUID* category, u32 flags, u32 in_count,
                           const void* in_types, u32 out_count,
                           const void* out_types, void** pp_enum) {
    (void)category; (void)flags; (void)in_count; (void)in_types;
    (void)out_count; (void)out_types;
    if (pp_enum)
        *pp_enum = nullptr;
    return E_NOTIMPL_;
}

// --- mfplat.dll ------------------------------------------------------------

i32 MEW4GAPI mfplat_MFStartup(u32 version, u32 flags) {
    (void)version; (void)flags;
    return E_NOTIMPL_;
}

i32 MEW4GAPI mfplat_MFShutdown(void) {
    return S_OK_;
}

i32 MEW4GAPI mfplat_MFTEnum(GUID category, u32 flags, const void* input_type,
                            const void* output_type, void* attributes,
                            GUID** pp_clsid, u32* pc_mfts) {
    (void)category; (void)flags; (void)input_type; (void)output_type;
    (void)attributes;
    if (pp_clsid)
        *pp_clsid = nullptr;
    if (pc_mfts)
        *pc_mfts = 0;
    return S_OK_;
}

i32 MEW4GAPI mfplat_MFCreateMediaType(void** pp_type) {
    if (pp_type)
        *pp_type = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI mfplat_MFCalculateImageSize(const GUID* subtype, u32 width,
                                         u32 height, u32* pcb_size) {
    (void)subtype; (void)width; (void)height;
    if (pcb_size)
        *pcb_size = 0;
    return E_NOTIMPL_;
}

i32 MEW4GAPI mfplat_MFCreateAttributes(void** pp_attrs, u32 initial_size) {
    (void)initial_size;
    if (pp_attrs)
        *pp_attrs = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI mfplat_MFCreateSample(void** pp_sample) {
    if (pp_sample)
        *pp_sample = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI mfplat_MFCreateMemoryBuffer(u32 max_len, void** pp_buf) {
    (void)max_len;
    if (pp_buf)
        *pp_buf = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI mfplat_MFCreateAlignedMemoryBuffer(u32 max_len, u32 align_req,
                                                void** pp_buf) {
    (void)max_len; (void)align_req;
    if (pp_buf)
        *pp_buf = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI mfplat_MFCreateTempFile(u32 access_mode, u32 open_mode, u32 flags,
                                     void** pp_file) {
    (void)access_mode; (void)open_mode; (void)flags;
    if (pp_file)
        *pp_file = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI mfplat_MFCreateFile(u32 access_mode, u32 open_mode, u32 flags,
                                 const u16* url, void** pp_file) {
    (void)access_mode; (void)open_mode; (void)flags; (void)url;
    if (pp_file)
        *pp_file = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI mfplat_MFInitAMMediaTypeFromMFMediaType(void* mf_type,
                                                     GUID format_block_type,
                                                     DmoMediaType* am_type) {
    (void)mf_type; (void)format_block_type; (void)am_type;
    return E_NOTIMPL_;
}

// --- mf.dll ----------------------------------------------------------------

i32 MEW4GAPI mf_MFCreateASFProfile(void** pp_profile) {
    if (pp_profile)
        *pp_profile = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI mf_MFCreateASFContentInfo(void** pp_info) {
    if (pp_info)
        *pp_info = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI mf_MFCreateASFMultiplexer(void** pp_mux) {
    if (pp_mux)
        *pp_mux = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI mf_MFCreateMediaSession(void* config, void** pp_session) {
    (void)config;
    if (pp_session)
        *pp_session = nullptr;
    return E_NOTIMPL_;
}

const ModuleExport g_msdmo_exports[] = {
    {"MoInitMediaType", 0, (void*)&msdmo_MoInitMediaType, nullptr},
    {"MoFreeMediaType", 0, (void*)&msdmo_MoFreeMediaType, nullptr},
    {"MoCopyMediaType", 0, (void*)&msdmo_MoCopyMediaType, nullptr},
    {"MoCreateMediaType", 0, (void*)&msdmo_MoCreateMediaType, nullptr},
    {"MoDeleteMediaType", 0, (void*)&msdmo_MoDeleteMediaType, nullptr},
    {"DMOEnum", 0, (void*)&msdmo_DMOEnum, nullptr},
};

const ModuleExport g_mfplat_exports[] = {
    {"MFStartup", 0, (void*)&mfplat_MFStartup, nullptr},
    {"MFShutdown", 0, (void*)&mfplat_MFShutdown, nullptr},
    {"MFTEnum", 0, (void*)&mfplat_MFTEnum, nullptr},
    {"MFCreateMediaType", 0, (void*)&mfplat_MFCreateMediaType, nullptr},
    {"MFCalculateImageSize", 0, (void*)&mfplat_MFCalculateImageSize, nullptr},
    {"MFCreateAttributes", 0, (void*)&mfplat_MFCreateAttributes, nullptr},
    {"MFCreateSample", 0, (void*)&mfplat_MFCreateSample, nullptr},
    {"MFCreateMemoryBuffer", 0, (void*)&mfplat_MFCreateMemoryBuffer, nullptr},
    {"MFCreateAlignedMemoryBuffer", 0, (void*)&mfplat_MFCreateAlignedMemoryBuffer, nullptr},
    {"MFCreateTempFile", 0, (void*)&mfplat_MFCreateTempFile, nullptr},
    {"MFCreateFile", 0, (void*)&mfplat_MFCreateFile, nullptr},
    {"MFInitAMMediaTypeFromMFMediaType", 0, (void*)&mfplat_MFInitAMMediaTypeFromMFMediaType, nullptr},
};

const ModuleExport g_mf_exports[] = {
    {"MFCreateASFProfile", 0, (void*)&mf_MFCreateASFProfile, nullptr},
    {"MFCreateASFContentInfo", 0, (void*)&mf_MFCreateASFContentInfo, nullptr},
    {"MFCreateASFMultiplexer", 0, (void*)&mf_MFCreateASFMultiplexer, nullptr},
    {"MFCreateMediaSession", 0, (void*)&mf_MFCreateMediaSession, nullptr},
};

} // namespace

void mf_init(void) {
    module_register_builtin("msdmo.dll", g_msdmo_exports,
                            (u32)(sizeof(g_msdmo_exports) / sizeof(g_msdmo_exports[0])),
                            1, nullptr);
    module_register_builtin("mfplat.dll", g_mfplat_exports,
                            (u32)(sizeof(g_mfplat_exports) / sizeof(g_mfplat_exports[0])),
                            1, nullptr);
    module_register_builtin("mf.dll", g_mf_exports,
                            (u32)(sizeof(g_mf_exports) / sizeof(g_mf_exports[0])),
                            1, nullptr);
}
