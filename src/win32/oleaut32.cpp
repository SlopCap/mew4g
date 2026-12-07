#include "win32/oleaut32.h"
#include "win32/win32.h"
#include "core/fp_state.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/unicode.h"
#include "module/module.h"

#include <math.h>
#include <strings.h>
#include <limits>
#include <type_traits>
#include <ctype.h>
#include <errno.h>

constexpr u16 VT_EMPTY_ = 0;
constexpr u16 VT_BSTR_ = 8;

static u16* bstr_alloc(const u16* src, u32 len) {
    if ((usize)len > ((usize)-1 - 6) / 2)
        return nullptr;
    u8* raw = (u8*)malloc(4 + ((usize)len + 1) * 2);
    if (!raw)
        return nullptr;
    *(u32*)raw = len * 2;
    u16* dst = (u16*)(raw + 4);
    if (src && len)
        memcpy(dst, src, (usize)len * 2);
    dst[len] = 0;
    return dst;
}

static void bstr_free(u16* b) {
    if (b)
        free((u8*)b - 4);
}

static u32 bstr_len(const u16* b) {
    if (!b)
        return 0;
    return *(const u32*)((const u8*)b - 4) / 2;
}

struct SafeArray_;
extern "C" i32 MEW4GAPI SafeArrayDestroy(SafeArray_* psa);
extern "C" i32 MEW4GAPI SafeArrayCopy(SafeArray_* psa, SafeArray_** out);

extern "C" {

u16* MEW4GAPI SysAllocString(const u16* src) {
    if (!src)
        return nullptr;
    u32 len = 0;
    while (src[len])
        len++;
    return bstr_alloc(src, len);
}

u16* MEW4GAPI SysAllocStringLen(const u16* src, u32 len) {
    return bstr_alloc(src, len);
}

u16* MEW4GAPI SysAllocStringByteLen(const char* src, u32 len) {
    if ((usize)len > (usize)-1 - 6)
        return nullptr;
    u8* raw = (u8*)malloc(4 + (usize)len + 2);
    if (!raw)
        return nullptr;
    *(u32*)raw = len;
    u8* dst = raw + 4;
    if (src && len)
        memcpy(dst, src, len);
    dst[len] = 0;
    dst[len + 1] = 0;
    return (u16*)dst;
}

void MEW4GAPI SysFreeString(u16* b) {
    bstr_free(b);
}

u32 MEW4GAPI SysStringLen(u16* b) {
    return bstr_len(b);
}

u32 MEW4GAPI SysStringByteLen(u16* b) {
    return b ? *(u32*)((u8*)b - 4) : 0;
}

i32 MEW4GAPI SysReAllocString(u16** out, const u16* src) {
    if (!out)
        return 0;
    u16* next = SysAllocString(src);
    if (!next && src) return 0;
    bstr_free(*out);
    *out = next;
    return 1;
}

i32 MEW4GAPI SysReAllocStringLen(u16** out, const u16* src, u32 len) {
    if (!out)
        return 0;
    u16* old = *out;
    bool in_place = (!src || src == old) && old != nullptr;
    // bstr_alloc() with a null source leaves the payload uninitialised, so the
    // in-place copy must only read bytes the old BSTR actually owns and then
    // zero the grown tail.
    u16* next = bstr_alloc(in_place ? nullptr : src, len);
    if (!next) return 0;
    if (in_place) {
        u32 old_len = bstr_len(old);
        u32 copy_len = old_len < len ? old_len : len;
        if (copy_len)
            memcpy(next, old, (usize)copy_len * 2);
        if (len > copy_len)
            memset(next + copy_len, 0, (usize)(len - copy_len) * 2);
    }
    bstr_free(old);
    *out = next;
    return 1;
}

void MEW4GAPI VariantInit(void* var) {
    if (var)
        memset(var, 0, 16);
}

i32 MEW4GAPI VariantClear(void* var) {
    if (!var)
        return (i32)0x80070057u;
    u16 vt = *(u16*)var;
    if (vt == VT_BSTR_) {
        u16* b = *(u16**)((u8*)var + 8);
        bstr_free(b);
    } else if (vt == 9 || vt == 13) { // VT_DISPATCH / VT_UNKNOWN
        void* obj = *(void**)((u8*)var + 8);
        if (obj) {
            void** vtable = *(void***)obj;
            GuestCallFp fp;
            ((u32(MEW4GAPI*)(void*))vtable[2])(obj);
        }
    } else if ((vt & 0x2000) && !(vt & 0x4000)) {
        SafeArray_* array = *(SafeArray_**)((u8*)var + 8);
        if (array) {
            i32 hr = SafeArrayDestroy(array);
            if (hr < 0) return hr;
        }
    } else if (vt == 30 || vt == 31) { // VT_LPSTR / VT_LPWSTR
        free(*(void**)((u8*)var + 8));
    }
    memset(var, 0, 16);
    return 0;
}

i32 MEW4GAPI VariantCopy(void* dst, const void* src) {
    if (!dst || !src)
        return (i32)0x80070057u;
    if (dst == src)
        return 0;
    u16 src_vt = *(const u16*)src;
    i32 clear_result = VariantClear(dst);
    if (clear_result < 0)
        return clear_result;
    memcpy(dst, src, 16);
    u16 vt = *(u16*)dst;
    if ((src_vt & 0x2000) && !(src_vt & 0x4000)) {
        SafeArray_* array = *(SafeArray_**)((u8*)dst + 8);
        *(SafeArray_**)((u8*)dst + 8) = nullptr;
        if (array) {
            i32 hr = SafeArrayCopy(array, (SafeArray_**)((u8*)dst + 8));
            if (hr < 0) { *(u16*)dst = VT_EMPTY_; return hr; }
        }
    }
    if (vt == 9 || vt == 13) { // VT_DISPATCH / VT_UNKNOWN
        void* obj = *(void**)((u8*)dst + 8);
        if (obj) {
            void** vtable = *(void***)obj;
            GuestCallFp fp;
            ((u32(MEW4GAPI*)(void*))vtable[1])(obj);
        }
    }
    if (vt == VT_BSTR_) {
        u16* b = *(u16**)((u8*)dst + 8);
        *(u16**)((u8*)dst + 8) = b ? SysAllocStringByteLen((const char*)b, SysStringByteLen((u16*)b)) : nullptr;
        if (b && !*(u16**)((u8*)dst + 8)) {
            *(u16*)dst = VT_EMPTY_;
            return (i32)0x8007000eu;
        }
    }
    return 0;
}

} // extern "C"

struct SafeArrayBound_ {
    u32 cElements;
    i32 lLbound;
};

struct SafeArray_ {
    u16 cDims;
    u16 fFeatures;
    u32 cbElements;
    u32 cLocks;
    void* pvData;
    SafeArrayBound_ rgsabound[1];
};

constexpr u16 FADF_BSTR_ = 0x0100;
constexpr u16 FADF_UNKNOWN_ = 0x0200;
constexpr u16 FADF_DISPATCH_ = 0x0400;
constexpr u16 FADF_VARIANT_ = 0x0800;
constexpr i32 DISP_E_BADINDEX_ = (i32)0x8002000Bu;
constexpr i32 E_INVALIDARG_ = (i32)0x80070057u;
constexpr i32 E_UNEXPECTED_ = (i32)0x8000FFFFu;
constexpr i32 MK_E_UNAVAILABLE_ = (i32)0x800401E3u;
constexpr u16 FADF_HAVEVARTYPE_ = 0x0080;

// Windows stores the optional VARTYPE immediately before the descriptor;
// the preceding space also accommodates a SAFEARRAY interface IID.
constexpr usize kSafeArrayHiddenSize = 16;
static u32* safearray_vt_slot(SafeArray_* psa) {
    return (u32*)((u8*)psa - sizeof(u32));
}

static void safearray_free_descriptor(SafeArray_* psa) {
    free((u8*)psa - kSafeArrayHiddenSize);
}

extern "C" {

i32 MEW4GAPI SafeArrayAllocDescriptor(u32 cDims, SafeArray_** out) {
    if (!out || cDims == 0 || cDims > 64)
        return E_INVALIDARG_;
    usize size = kSafeArrayHiddenSize + 16 + (usize)cDims * sizeof(SafeArrayBound_);
    u8* raw = (u8*)calloc(1, size);
    if (!raw)
        return (i32)0x8007000Eu; // E_OUTOFMEMORY
    SafeArray_* psa = (SafeArray_*)(raw + kSafeArrayHiddenSize);
    psa->cDims = (u16)cDims;
    *out = psa;
    return 0;
}

static bool safearray_count(const SafeArray_* psa, usize* result) {
    if (!psa || !psa->cDims || psa->cDims > 64 || !psa->cbElements) return false;
    usize n = 1;
    for (u32 i = 0; i < psa->cDims; ++i) {
        if (psa->rgsabound[i].cElements && n > (usize)-1 / psa->rgsabound[i].cElements)
            return false;
        n *= psa->rgsabound[i].cElements;
    }
    if (n > (usize)-1 / psa->cbElements) return false;
    *result = n;
    return true;
}

i32 MEW4GAPI SafeArrayAllocData(SafeArray_* psa) {
    usize count;
    if (!safearray_count(psa, &count) || psa->pvData) return E_INVALIDARG_;
    usize bytes = count * psa->cbElements;
    psa->pvData = calloc(1, bytes ? bytes : 1);
    return psa->pvData ? 0 : (i32)0x8007000eu;
}

static u32 safearray_element_size(u16 vt) {
    switch (vt) {
    case 16: case 17: return 1;      // VT_I1 / VT_UI1
    case 2: case 11: case 18: return 2; // VT_I2 / VT_BOOL / VT_UI2
    case 3: case 4: case 10: case 19: case 22: case 23: return 4; // I4/R4/ERROR/UI4/INT/UINT
    case 5: case 6: case 7: case 20: case 21: return 8; // R8/CY/DATE/I8/UI8
    case 8: case 9: case 13: return 4; // BSTR/DISPATCH/UNKNOWN are pointers
    case 12: case 14: return 16;    // VARIANT / DECIMAL
    default: return 0;
    }
}

SafeArray_* MEW4GAPI SafeArrayCreate(u16 vt, u32 cDims, const SafeArrayBound_* bounds) {
    if (cDims == 0 || cDims > 64 || !bounds)
        return nullptr;
    u32 cb = safearray_element_size(vt);
    if (!cb)
        return nullptr;
    SafeArray_* psa = nullptr;
    if (SafeArrayAllocDescriptor(cDims, &psa) < 0)
        return nullptr;
    psa->fFeatures = FADF_HAVEVARTYPE_;
    switch (vt & 0x0fff) {
    case 8: psa->fFeatures |= FADF_BSTR_; break;
    case 9: psa->fFeatures |= FADF_DISPATCH_; break;
    case 12: psa->fFeatures |= FADF_VARIANT_; break;
    case 13: psa->fFeatures |= FADF_UNKNOWN_; break;
    default: break;
    }
    psa->cbElements = cb;
    *safearray_vt_slot(psa) = vt;
    for (u32 i = 0; i < cDims; ++i)
        psa->rgsabound[i] = bounds[cDims - 1 - i];
    if (SafeArrayAllocData(psa) < 0) {
        safearray_free_descriptor(psa);
        return nullptr;
    }
    return psa;
}

i32 MEW4GAPI SafeArrayAccessData(SafeArray_* psa, void** data) {
    if (!psa || !data || !psa->pvData)
        return E_INVALIDARG_;
    psa->cLocks++;
    *data = psa->pvData;
    return 0;
}

i32 MEW4GAPI SafeArrayUnaccessData(SafeArray_* psa) {
    if (!psa)
        return E_INVALIDARG_;
    if (!psa->cLocks)
        return E_UNEXPECTED_;
    psa->cLocks--;
    return 0;
}

i32 MEW4GAPI SafeArrayDestroy(SafeArray_* psa) {
    if (!psa) return 0;
    if (psa->cLocks) return (i32)0x8002000du;
    usize count = 0;
    if (psa->pvData && !safearray_count(psa, &count)) return E_INVALIDARG_;
    if (psa->fFeatures & 0x20) return (i32)0x80004001u; // FADF_RECORD
    if (psa->pvData) {
        for (usize i = 0; i < count; ++i) {
            u8* element = (u8*)psa->pvData + i * psa->cbElements;
            if (psa->fFeatures & FADF_BSTR_) {
                bstr_free(*(u16**)element);
                *(u16**)element = nullptr;
            } else if (psa->fFeatures & (FADF_UNKNOWN_ | FADF_DISPATCH_)) {
                void* obj = *(void**)element;
                *(void**)element = nullptr;
                if (obj) {
                    GuestCallFp fp;
                    ((u32(MEW4GAPI*)(void*))(*(void***)obj)[2])(obj);
                }
            } else if (psa->fFeatures & FADF_VARIANT_) {
                i32 hr = VariantClear(element);
                if (hr < 0) return hr;
            }
        }
        if (!(psa->fFeatures & 0x7)) free(psa->pvData); // AUTO, STATIC, EMBEDDED
    }
    if (!(psa->fFeatures & 0x7)) safearray_free_descriptor(psa);
    return 0;
}

i32 MEW4GAPI SafeArrayCopy(SafeArray_* psa, SafeArray_** out) {
    if (!out) return E_INVALIDARG_;
    *out = nullptr;
    if (!psa) return 0;
    usize count;
    if (!safearray_count(psa, &count) || (psa->fFeatures & 0x20)) return E_INVALIDARG_;
    SafeArray_* copy = nullptr;
    i32 hr = SafeArrayAllocDescriptor(psa->cDims, &copy);
    if (hr < 0) return hr;
    copy->fFeatures = psa->fFeatures & ~(u16)0x7;
    copy->cbElements = psa->cbElements;
    if (psa->fFeatures & FADF_HAVEVARTYPE_)
        *safearray_vt_slot(copy) = *safearray_vt_slot(psa);
    memcpy(copy->rgsabound, psa->rgsabound, psa->cDims * sizeof(SafeArrayBound_));
    usize bytes = count * psa->cbElements;
    copy->pvData = calloc(1, bytes ? bytes : 1);
    if (!copy->pvData) { safearray_free_descriptor(copy); return (i32)0x8007000eu; }
    if (psa->pvData) {
        for (usize i = 0; i < count; ++i) {
            u8* src = (u8*)psa->pvData + i * psa->cbElements;
            u8* dst = (u8*)copy->pvData + i * psa->cbElements;
            if (psa->fFeatures & FADF_BSTR_) {
                u16* b = *(u16**)src;
                if (b) {
                    *(u16**)dst = SysAllocStringByteLen((const char*)b, SysStringByteLen(b));
                    if (!*(u16**)dst) { SafeArrayDestroy(copy); return (i32)0x8007000eu; }
                }
            } else if (psa->fFeatures & (FADF_UNKNOWN_ | FADF_DISPATCH_)) {
                void* obj = *(void**)src;
                *(void**)dst = obj;
                if (obj) {
                    GuestCallFp fp;
                    ((u32(MEW4GAPI*)(void*))(*(void***)obj)[1])(obj);
                }
            } else if (psa->fFeatures & FADF_VARIANT_) {
                hr = VariantCopy(dst, src);
                if (hr < 0) { SafeArrayDestroy(copy); return hr; }
            } else {
                memcpy(dst, src, psa->cbElements);
            }
        }
    }
    *out = copy;
    return 0;
}

i32 MEW4GAPI SafeArrayGetUBound(SafeArray_* psa, u32 dim, i32* bound) {
    if (!psa || !bound)
        return E_INVALIDARG_;
    if (dim == 0 || dim > psa->cDims)
        return DISP_E_BADINDEX_;
    const SafeArrayBound_& b = psa->rgsabound[psa->cDims - dim];
    *bound = b.lLbound + (i32)b.cElements - 1;
    return 0;
}

i32 MEW4GAPI SafeArrayGetLBound(SafeArray_* psa, u32 dim, i32* bound) {
    if (!psa || !bound)
        return E_INVALIDARG_;
    if (dim == 0 || dim > psa->cDims)
        return DISP_E_BADINDEX_;
    *bound = psa->rgsabound[psa->cDims - dim].lLbound;
    return 0;
}

i32 MEW4GAPI SafeArrayGetVartype(SafeArray_* psa, u16* vt) {
    if (!psa || !vt)
        return E_INVALIDARG_;
    if (psa->fFeatures & FADF_HAVEVARTYPE_) {
        *vt = *safearray_vt_slot(psa);
        return 0;
    }
    if (psa->fFeatures & FADF_BSTR_)
        *vt = VT_BSTR_;
    else if (psa->fFeatures & FADF_UNKNOWN_)
        *vt = 13; // VT_UNKNOWN
    else if (psa->fFeatures & FADF_DISPATCH_)
        *vt = 9; // VT_DISPATCH
    else if (psa->fFeatures & FADF_VARIANT_)
        *vt = 12; // VT_VARIANT
    else
        *vt = VT_EMPTY_;
    return 0;
}

i32 MEW4GAPI SafeArrayPtrOfIndex(SafeArray_* psa, i32* indices, void** data) {
    if (!psa || !indices || !data || !psa->pvData)
        return E_INVALIDARG_;
    usize count;
    if (!safearray_count(psa, &count))
        return E_INVALIDARG_;
    usize offset = 0, stride = 1;
    for (u32 d = 0; d < psa->cDims; d++) {
        const SafeArrayBound_& b = psa->rgsabound[psa->cDims - 1 - d];
        i64 idx = (i64)indices[d] - b.lLbound;
        if (idx < 0 || (u64)idx >= b.cElements)
            return DISP_E_BADINDEX_;
        offset += (usize)idx * stride;
        stride *= b.cElements;
    }
    *data = (u8*)psa->pvData + offset * psa->cbElements;
    return 0;
}

i32 MEW4GAPI SafeArrayPutElement(SafeArray_* psa, i32* indices, const void* data) {
    void* dst = nullptr;
    i32 hr = SafeArrayPtrOfIndex(psa, indices, &dst);
    if (hr < 0)
        return hr;
    if (psa->fFeatures & FADF_BSTR_) {
        u16* value = (u16*)data;
        u16* copy = value ? SysAllocStringByteLen((const char*)value, SysStringByteLen(value)) : nullptr;
        if (value && !copy)
            return (i32)0x8007000eu;
        bstr_free(*(u16**)dst);
        *(u16**)dst = copy;
    } else if (psa->fFeatures & (FADF_UNKNOWN_ | FADF_DISPATCH_)) {
        void* obj = (void*)data;
        void* old = *(void**)dst;
        if (obj) {
            GuestCallFp fp;
            ((u32(MEW4GAPI*)(void*))(*(void***)obj)[1])(obj);
        }
        if (old) {
            GuestCallFp fp;
            ((u32(MEW4GAPI*)(void*))(*(void***)old)[2])(old);
        }
        *(void**)dst = obj;
    } else if (psa->fFeatures & FADF_VARIANT_) {
        if (!data) return E_INVALIDARG_;
        return VariantCopy(dst, data);
    } else {
        if (!data) return E_INVALIDARG_;
        memcpy(dst, data, psa->cbElements);
    }
    return 0;
}

i32 MEW4GAPI VariantCopyInd(void* dst, const void* src) {
    if (!dst || !src)
        return E_INVALIDARG_;
    const void* current = src;
    u16 vt = *(const u16*)current;
    for (u32 depth = 0; vt == (0x4000 | 12); ++depth) {
        if (depth >= 32)
            return E_INVALIDARG_;
        current = *(void* const*)((const u8*)current + 8);
        if (!current)
            return E_INVALIDARG_;
        vt = *(const u16*)current;
    }
    if (!(vt & 0x4000))
        return VariantCopy(dst, current);

    const void* ref = *(void* const*)((const u8*)current + 8);
    if (!ref)
        return E_INVALIDARG_;
    u16 base = (u16)(vt & ~0x4000);
    u32 size = 0;
    if (base & 0x2000)
        size = 4;
    else switch (base) {
    case 16: case 17: size = 1; break;
    case 2: case 11: case 18: size = 2; break;
    case 3: case 4: case 8: case 9: case 10: case 13: case 19: case 22: case 23:
        size = 4; break;
    case 5: case 6: case 7: case 20: case 21: size = 8; break;
    case 14: size = 16; break;
    default: return (i32)0x80020008u; // DISP_E_BADVARTYPE
    }
    u32 shallow[4] = {};
    if (base == 14) {
        memcpy(shallow, ref, 16);
        *(u16*)shallow = base;
    } else {
        *(u16*)shallow = base;
        memcpy((u8*)shallow + 8, ref, size);
    }
    // Acquire an independent value before clearing dst: the source may point
    // into dst, and arrays, BSTRs and interfaces have ownership semantics.
    u32 owned[4] = {};
    i32 hr = VariantCopy(owned, shallow);
    if (hr < 0)
        return hr;
    hr = VariantClear(dst);
    if (hr < 0) {
        VariantClear(owned);
        return hr;
    }
    memcpy(dst, owned, sizeof(owned));
    return 0;
}

} // extern "C"

static double ole_date_from_parts(u32 year, u32 month, u32 day, u32 hour,
                                  u32 minute, u32 second) {
    // Days from the civil date to 1970-01-01 (Howard Hinnant's algorithm).
    i64 y = (i64)year;
    u32 m = month;
    y -= m <= 2;
    i64 era = (y >= 0 ? y : y - 399) / 400;
    u32 yoe = (u32)(y - era * 400);
    u32 doy = (153 * (m + (m > 2 ? (u32)-3 : 9)) + 2) / 5 + day - 1;
    u32 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    i64 days = era * 146097 + (i64)doe - 719468;
    double v = (double)(days + 25569); // OLE epoch 1899-12-30
    double frac = ((double)hour * 3600.0 + (double)minute * 60.0 + (double)second) / 86400.0;
    // OLE DATE is discontinuous around 0: for negative dates, the time-of-day
    // fraction increases the magnitude (e.g. -1.5 is 1899-12-29 12:00:00).
    return v < 0.0 ? (v - frac) : (v + frac);
}

static void ole_date_to_parts(double v, i64* year, u32* month, u32* day, u32* hour,
                              u32* minute, u32* second) {
    // Truncate toward zero for the signed day offset; take absolute fraction
    // for time-of-day.
    i64 day_int = (i64)v;
    double frac = v < 0.0 ? ((double)day_int - v) : (v - (double)day_int);
    i64 secs = (i64)(frac * 86400.0 + 0.5);
    if (secs >= 86400) {
        secs -= 86400;
        day_int += 1;
    }
    if (secs < 0) secs = 0;
    i64 days = day_int - 25569; // OLE epoch 1899-12-30
    i64 z = days + 719468;
    i64 era = (z >= 0 ? z : z - 146096) / 146097;
    u32 doe = (u32)(z - era * 146097);
    u32 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    i64 y = (i64)yoe + era * 400;
    u32 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    u32 mp = (5 * doy + 2) / 153;
    u32 d = doy - (153 * mp + 2) / 5 + 1;
    u32 m = mp < 10 ? mp + 3 : mp - 9;
    if (m <= 2) y++;
    *year = y;
    *month = m;
    *day = d;
    *hour = (u32)(secs / 3600);
    *minute = (u32)((secs % 3600) / 60);
    *second = (u32)(secs % 60);
}

extern "C" {

i32 MEW4GAPI VariantTimeToDosDateTime(double vtime, u16* dos_date, u16* dos_time) {
    if (!dos_date || !dos_time)
        return 0;
    i64 year;
    u32 month, day, hour, minute, second;
    ole_date_to_parts(vtime, &year, &month, &day, &hour, &minute, &second);
    if (year < 1980 || year > 2107 || month < 1 || month > 12 || day < 1)
        return 0;
    *dos_date = (u16)(((u32)(year - 1980) << 9) | (month << 5) | day);
    *dos_time = (u16)((hour << 11) | (minute << 5) | (second / 2));
    return 1;
}

i32 MEW4GAPI DosDateTimeToVariantTime(u16 dos_date, u16 dos_time, double* out) {
    if (!out)
        return 0;
    u32 day = dos_date & 0x1f;
    u32 month = (dos_date >> 5) & 0x0f;
    u32 year = 1980 + ((dos_date >> 9) & 0x7f);
    u32 second = (dos_time & 0x1f) * 2;
    u32 minute = (dos_time >> 5) & 0x3f;
    u32 hour = (dos_time >> 11) & 0x1f;
    if (month < 1 || month > 12 || day < 1)
        return 0;
    *out = ole_date_from_parts(year, month, day, hour, minute, second);
    return 1;
}

i32 MEW4GAPI GetActiveObject(const GUID* clsid, void* reserved, void** obj) {
    (void)clsid;
    (void)reserved;
    if (obj)
        *obj = nullptr;
    return MK_E_UNAVAILABLE_;
}

i32 MEW4GAPI SystemTimeToVariantTime(const SYSTEMTIME* st, double* out) {
    if (!st || !out)
        return 0;
    *out = ole_date_from_parts(st->wYear, st->wMonth, st->wDay, st->wHour, st->wMinute,
                               st->wSecond);
    return 1;
}

} // extern "C"

// ── Generic VARIANT conversions ────────────────────────────────────────

constexpr i32 DISP_E_TYPEMISMATCH_ = (i32)0x80020005u;
constexpr i32 DISP_E_UNKNOWNNAME_ = (i32)0x80020006u;
constexpr i32 TYPE_E_CANTLOADLIBRARY_ = (i32)0x80029C4Au;

struct Decimal_ {
    u16 wReserved;
    u8 scale;
    u8 sign;
    u32 Hi32;
    u64 Lo64;
};

static bool var_bstr_parse_double(const u16* s, double* out) {
    if (!s || !out)
        return false;
    char utf8[512];
    if (utf16_to_utf8(s, -1, utf8, sizeof(utf8)) < 0)
        return false;
    char* end = nullptr;
    double d = strtod(utf8, &end);
    if (end == utf8)
        return false;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')
        ++end;
    if (*end != 0 || !isfinite(d))
        return false;
    *out = d;
    return true;
}

static double var_bstr_to_double(const u16* s) {
    double d = 0.0;
    return var_bstr_parse_double(s, &d) ? d : 0.0;
}

// Rounding helpers using floor() (x87 frndint) instead of musl's C round()/
// nearbyint(): on i386 with FLT_EVAL_METHOD==2, musl's C helpers add/subtract
// 0x1p63L, which loses low bits when guest threads set x87 CW=0x027F (53-bit).
static double ole_round_half_away(double x) {
    return x >= 0.0 ? floor(x + 0.5) : -floor(-x + 0.5);
}

static double ole_round_half_even(double x) {
    double f = floor(x);
    double diff = x - f;
    if (diff > 0.5) return f + 1.0;
    if (diff < 0.5) return f;
    return fmod(f, 2.0) == 0.0 ? f : (f + 1.0);
}

static i32 decimal_store(Decimal_* out, double d) {
    if (!out) return E_INVALIDARG_;
    if (!isfinite(d) || fabs(d) >= 79228162514264337593543950336.0)
        return (i32)0x8002000au;
    memset(out, 0, sizeof(*out));
    double scaled = fabs(d);
    while (out->scale < 28 && scaled < 1.0e15 &&
           fabs(scaled - ole_round_half_away(scaled)) > 1.0e-9) {
        scaled *= 10.0;
        out->scale++;
    }
    scaled = ole_round_half_away(scaled);
    const double base = 18446744073709551616.0;
    out->Hi32 = (u32)floor(scaled / base);
    out->Lo64 = (u64)fmod(scaled, base);
    out->sign = d < 0 ? 0x80 : 0;
    return 0;
}

static double decimal_to_double(const Decimal_* d) {
    if (!d)
        return 0.0;
    double v = (double)d->Lo64;
    if (d->Hi32)
        v += (double)d->Hi32 * 18446744073709551616.0;
    for (u8 i = 0; i < d->scale && i < 28; i++)
        v /= 10.0;
    return d->sign & 0x80 ? -v : v;
}

static const void* var_deref_variant(const void* v) {
    if (!v)
        return nullptr;
    for (u32 depth = 0; depth < 32 && *(const u16*)v == (0x4000 | 12); ++depth) {
        v = *(const void* const*)((const u8*)v + 8);
        if (!v)
            return nullptr;
    }
    return v;
}

static double var_to_double(const void* v) {
    v = var_deref_variant(v);
    if (!v)
        return 0.0;
    u16 vt = *(const u16*)v;
    const u8* p = (const u8*)v;
    const u8* val = p + 8;
    if (vt & 0x4000) {
        val = *(const u8* const*)(p + 8);
        if (!val)
            return 0.0;
    }
    switch (vt & 0x0fff) {
    case 2: return (double)*(const i16*)val;
    case 3: case 22: return (double)*(const i32*)val;
    case 4: return (double)*(const float*)val;
    case 5: case 7: return *(const double*)val;
    case 6: return (double)*(const i64*)val / 10000.0;
    case 8: return var_bstr_to_double(*(const u16* const*)val);
    case 10: return (double)*(const i32*)val;
    case 11: return *(const i16*)val ? -1.0 : 0.0;
    case 14: return decimal_to_double((vt & 0x4000) ? (const Decimal_*)val : (const Decimal_*)p);
    case 16: return (double)*(const i8*)val;
    case 17: return (double)*(const u8*)val;
    case 18: return (double)*(const u16*)val;
    case 19: case 23: return (double)*(const u32*)val;
    case 20: return (double)*(const i64*)val;
    case 21: return (double)*(const u64*)val;
    default: return 0.0;
    }
}

static i64 var_double_to_i64(double d) {
    if (d >= 9.2e18 || d <= -9.2e18)
        return d < 0 ? (i64)(-9.2e18) : (i64)9.2e18;
    return (i64)d;
}

static u16* var_double_to_bstr(double d) {
    char text[64];
    snprintf(text, sizeof(text), "%.15g", d);
    u16 wide[128];
    i32 n = utf8_to_utf16(text, -1, wide, ARRAY_SIZE(wide));
    return bstr_alloc(wide, n > 0 ? (u32)n : 0);
}

static u16* var_text_to_bstr(const u16* text) {
    if (!text)
        return bstr_alloc(nullptr, 0);
    return bstr_alloc(text, bstr_len(text));
}

// VT_BOOL converts to the same "True"/"False" spellings that VarBoolFromStr
// accepts, not to the numeric -1/0 that the other integer types use.
static u16* var_bool_to_bstr(i16 value) {
    static const u16 kTrue[] = {'T', 'r', 'u', 'e'};
    static const u16 kFalse[] = {'F', 'a', 'l', 's', 'e'};
    return value ? bstr_alloc(kTrue, 4) : bstr_alloc(kFalse, 5);
}

static u16* var_bstr_from_source(const char* source, double d) {
    if (strcmp(source, "Bool") == 0)
        return var_bool_to_bstr(d != 0.0 ? (i16)-1 : (i16)0);
    return var_double_to_bstr(d);
}

// ── Exact 64-bit conversions ──────────────────────────────────────────
// A 53-bit double cannot carry every VT_I8/VT_UI8 value, so conversions
// between integer variant types are done in 64-bit arithmetic and only fall
// back to double for real targets and real sources.

static constexpr i32 kDispOverflow = (i32)0x8002000au;

static bool var_is_integer_type(u16 vt) {
    switch (vt & 0x0fff) {
    case 2: case 3: case 11: case 16: case 17: case 18: case 19: case 20:
    case 21: case 22:
        return true;
    default:
        return false;
    }
}

static bool var_read_integer(const void* var, i64* sv, u64* uv, bool* is_signed) {
    u16 vt = *(const u16*)var & 0x0fff;
    const u8* val = (const u8*)var + 8;
    switch (vt) {
    case 2: *sv = *(const i16*)val; *is_signed = true; return true;
    case 3: case 22: *sv = *(const i32*)val; *is_signed = true; return true;
    case 11: *sv = *(const i16*)val; *is_signed = true; return true;
    case 16: *sv = *(const i8*)val; *is_signed = true; return true;
    case 17: *uv = *(const u8*)val; *is_signed = false; return true;
    case 18: *uv = *(const u16*)val; *is_signed = false; return true;
    case 19: *uv = *(const u32*)val; *is_signed = false; return true;
    case 20: *sv = *(const i64*)val; *is_signed = true; return true;
    case 21: *uv = *(const u64*)val; *is_signed = false; return true;
    default: return false;
    }
}

static i32 var_exact_convert(u16 want, u8* dst, bool src_signed, i64 sv, u64 uv) {
    switch (want & 0x0fff) {
    case 2: case 3: case 16: case 20: {
        i64 v;
        if (src_signed)
            v = sv;
        else if (uv <= 0x7fffffffffffffffULL)
            v = (i64)uv;
        else
            return kDispOverflow;
        i64 lo = INT64_MIN, hi = INT64_MAX;
        switch (want & 0x0fff) {
        case 2: lo = -32768LL; hi = 32767LL; break;
        case 3: lo = -2147483648LL; hi = 2147483647LL; break;
        case 16: lo = -128LL; hi = 127LL; break;
        default: break;
        }
        if (v < lo || v > hi)
            return kDispOverflow;
        switch (want & 0x0fff) {
        case 2: *(i16*)dst = (i16)v; break;
        case 3: *(i32*)dst = (i32)v; break;
        case 16: *(i8*)dst = (i8)v; break;
        default: *(i64*)dst = v; break;
        }
        return 0;
    }
    case 17: case 18: case 19: case 21: {
        u64 v;
        if (src_signed) {
            if (sv < 0)
                return kDispOverflow;
            v = (u64)sv;
        } else {
            v = uv;
        }
        u64 hi = ~0ULL;
        switch (want & 0x0fff) {
        case 17: hi = 0xffULL; break;
        case 18: hi = 0xffffULL; break;
        case 19: hi = 0xffffffffULL; break;
        default: break;
        }
        if (v > hi)
            return kDispOverflow;
        switch (want & 0x0fff) {
        case 17: *(u8*)dst = (u8)v; break;
        case 18: *(u16*)dst = (u16)v; break;
        case 19: *(u32*)dst = (u32)v; break;
        default: *(u64*)dst = v; break;
        }
        return 0;
    }
    case 4:
        *(float*)dst = src_signed ? (float)sv : (float)uv;
        return 0;
    case 5: case 7:
        *(double*)dst = src_signed ? (double)sv : (double)uv;
        return 0;
    case 6: {
        i64 v;
        if (src_signed)
            v = sv;
        else if (uv <= 0x7fffffffffffffffULL)
            v = (i64)uv;
        else
            return kDispOverflow;
        constexpr i64 kCyMax = 9223372036854775807LL / 10000;
        constexpr i64 kCyMin = (-9223372036854775807LL - 1) / 10000;
        if (v > kCyMax || v < kCyMin)
            return kDispOverflow;
        *(i64*)dst = v * 10000;
        return 0;
    }
    case 11:
        *(i16*)dst = (src_signed ? sv != 0 : uv != 0) ? -1 : 0;
        return 0;
    case 14: {
        Decimal_* dec = (Decimal_*)dst;
        u64 mag;
        bool negative = false;
        if (src_signed) {
            negative = sv < 0;
            mag = negative ? (u64)(-(sv + 1)) + 1 : (u64)sv;
        } else {
            mag = uv;
        }
        memset(dec, 0, sizeof(*dec));
        dec->Lo64 = mag;
        dec->sign = negative ? 0x80 : 0;
        return 0;
    }
    default:
        return kDispOverflow;
    }
}

#define VAR_EXACT(TGT, VTCODE) constexpr u16 kVarVT_##TGT = VTCODE;

VAR_EXACT(I1, 16)
VAR_EXACT(I2, 2)
VAR_EXACT(I4, 3)
VAR_EXACT(R4, 4)
VAR_EXACT(R8, 5)
VAR_EXACT(Cy, 6)
VAR_EXACT(Date, 7)
VAR_EXACT(Bool, 11)
VAR_EXACT(UI1, 17)
VAR_EXACT(UI2, 18)
VAR_EXACT(UI4, 19)
VAR_EXACT(I8, 20)
VAR_EXACT(UI8, 21)
VAR_EXACT(Dec, 14)

static u16* var_i64_to_bstr(i64 value) {
    char text[32];
    snprintf(text, sizeof(text), "%lld", (long long)value);
    u16 wide[32];
    i32 n = utf8_to_utf16(text, -1, wide, ARRAY_SIZE(wide));
    return bstr_alloc(wide, n > 0 ? (u32)n : 0);
}

static u16* var_u64_to_bstr(u64 value) {
    char text[32];
    snprintf(text, sizeof(text), "%llu", (unsigned long long)value);
    u16 wide[32];
    i32 n = utf8_to_utf16(text, -1, wide, ARRAY_SIZE(wide));
    return bstr_alloc(wide, n > 0 ? (u32)n : 0);
}

static bool var_parse_integer_text(const u16* text, u16 want, i64* sv, u64* uv,
                                   bool* is_signed);

// These three templates keep the exact 64-bit path out of the generated
// non-template bodies: `if constexpr` only discards the unused branch while a
// template is being instantiated.
template <u16 VT, typename TTYPE, typename STYPE, typename F>
static i32 var_num_from_source(TTYPE* out, STYPE in, double d, F store_double) {
    if constexpr (std::is_same_v<STYPE, i64>)
        return var_exact_convert(VT, (u8*)out, true, (i64)in, (u64)in);
    else if constexpr (std::is_same_v<STYPE, u64>)
        return var_exact_convert(VT, (u8*)out, false, (i64)in, (u64)in);
    else {
        (void)d;
        return store_double();
    }
}

template <typename STYPE, typename F>
static u16* var_bstr_from_any(STYPE in, double d, F make_double) {
    if constexpr (std::is_same_v<STYPE, i64>)
        return var_i64_to_bstr((i64)in);
    else if constexpr (std::is_same_v<STYPE, u64>)
        return var_u64_to_bstr((u64)in);
    else {
        (void)d;
        return make_double();
    }
}

template <typename TTYPE, typename F>
static i32 var_from_str_any(const u16* in, TTYPE* out, F store_double) {
    if constexpr (std::is_same_v<TTYPE, i64>) {
        i64 v = 0;
        u64 u = 0;
        bool s = true;
        if (!var_parse_integer_text(in, 20, &v, &u, &s))
            return DISP_E_TYPEMISMATCH_;
        *out = v;
        return 0;
    } else if constexpr (std::is_same_v<TTYPE, u64>) {
        i64 v = 0;
        u64 u = 0;
        bool s = true;
        if (!var_parse_integer_text(in, 21, &v, &u, &s))
            return DISP_E_TYPEMISMATCH_;
        *out = u;
        return 0;
    } else {
        return store_double();
    }
}

static bool var_parse_integer_text(const u16* text, u16 want, i64* sv, u64* uv,
                                   bool* is_signed) {
    if (!text)
        return false;
    char utf8[512];
    if (utf16_to_utf8(text, -1, utf8, sizeof(utf8)) < 0)
        return false;
    char* start = utf8;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n')
        ++start;
    bool want_unsigned = want == 17 || want == 18 || want == 19 || want == 21;
    char* end = nullptr;
    errno = 0;
    if (want_unsigned) {
        unsigned long long v = strtoull(start, &end, 10);
        if (end == start)
            return false;
        while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')
            ++end;
        if (*end || errno == ERANGE)
            return false;
        *uv = (u64)v;
        *is_signed = false;
    } else {
        long long v = strtoll(start, &end, 10);
        if (end == start)
            return false;
        while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')
            ++end;
        if (*end || errno == ERANGE)
            return false;
        *sv = (i64)v;
        *is_signed = true;
    }
    return true;
}

template <typename T> static i32 var_store_integer(T* out, double d) {
    if (!isfinite(d))
        return (i32)0x8002000au; // DISP_E_OVERFLOW
    double rounded = ole_round_half_even(d);
    if constexpr (sizeof(T) == 8) {
        if constexpr (std::numeric_limits<T>::is_signed) {
            if (rounded < -9223372036854775808.0 || rounded >= 9223372036854775808.0)
                return (i32)0x8002000au;
        } else {
            if (rounded < 0.0 || rounded >= 18446744073709551616.0)
                return (i32)0x8002000au;
        }
    } else {
        if (rounded < (double)std::numeric_limits<T>::min() ||
            rounded > (double)std::numeric_limits<T>::max())
            return (i32)0x8002000au; // DISP_E_OVERFLOW
    }
    *out = (T)rounded;
    return 0;
}
#define ST_I1 do { i32 hr = var_store_integer(out, d); if (hr) return hr; } while (0)
#define ST_I2 ST_I1
#define ST_I4 ST_I1
#define ST_UI1 ST_I1
#define ST_UI2 ST_I1
#define ST_UI4 ST_I1
#define ST_I8 ST_I1
#define ST_UI8 ST_I1
#define ST_R4 (*out = (float)d)
#define ST_R8 (*out = d)
#define ST_CY (*out = (i64)(d * 10000.0 + (d < 0 ? -0.5 : 0.5)))
#define ST_DATE (*out = d)
#define ST_BOOL (*out = d != 0.0 ? (i16)-1 : (i16)0)
#define ST_DEC do { i32 hr = decimal_store(out, d); if (hr) return hr; } while (0)

#define VAR_SRC_LIST(M, T, TY, ST) \
    M(T, TY, ST, I1, i8, (double)in) \
    M(T, TY, ST, I2, i16, (double)in) \
    M(T, TY, ST, I4, i32, (double)in) \
    M(T, TY, ST, R4, float, (double)in) \
    M(T, TY, ST, R8, double, in) \
    M(T, TY, ST, Cy, i64, (double)in / 10000.0) \
    M(T, TY, ST, Date, double, in) \
    M(T, TY, ST, Bool, i16, in ? -1.0 : 0.0) \
    M(T, TY, ST, UI1, u8, (double)in) \
    M(T, TY, ST, UI2, u16, (double)in) \
    M(T, TY, ST, UI4, u32, (double)in) \
    M(T, TY, ST, I8, i64, (double)in) \
    M(T, TY, ST, UI8, u64, (double)in) \
    M(T, TY, ST, Dec, const Decimal_*, decimal_to_double(in))

#define GEN_NUM(TGT, TTYPE, STORE, SRC, STYPE, SEXPR) \
    i32 MEW4GAPI Var##TGT##From##SRC(STYPE in, TTYPE* out) { \
        if (!out) return E_INVALIDARG_; \
        double d = (SEXPR); \
        return var_num_from_source<kVarVT_##TGT>( \
            out, in, d, [&]() -> i32 { STORE; return 0; }); \
    }

#define GEN_EXPORT(TGT, TTYPE, STORE, SRC, STYPE, SEXPR) \
    {"Var" #TGT "From" #SRC, 0, (void*)(uptr)&Var##TGT##From##SRC, nullptr},

VAR_SRC_LIST(GEN_NUM, I1, i8, ST_I1)
VAR_SRC_LIST(GEN_NUM, I2, i16, ST_I2)
VAR_SRC_LIST(GEN_NUM, I4, i32, ST_I4)
VAR_SRC_LIST(GEN_NUM, UI1, u8, ST_UI1)
VAR_SRC_LIST(GEN_NUM, UI2, u16, ST_UI2)
VAR_SRC_LIST(GEN_NUM, UI4, u32, ST_UI4)
VAR_SRC_LIST(GEN_NUM, I8, i64, ST_I8)
VAR_SRC_LIST(GEN_NUM, UI8, u64, ST_UI8)
VAR_SRC_LIST(GEN_NUM, R4, float, ST_R4)
VAR_SRC_LIST(GEN_NUM, R8, double, ST_R8)
VAR_SRC_LIST(GEN_NUM, Cy, i64, ST_CY)
VAR_SRC_LIST(GEN_NUM, Date, double, ST_DATE)
VAR_SRC_LIST(GEN_NUM, Bool, i16, ST_BOOL)
VAR_SRC_LIST(GEN_NUM, Dec, Decimal_, ST_DEC)

#define VAR_TGT_NUM_LIST(M) \
    M(I1, i8, ST_I1) \
    M(I2, i16, ST_I2) \
    M(I4, i32, ST_I4) \
    M(UI1, u8, ST_UI1) \
    M(UI2, u16, ST_UI2) \
    M(UI4, u32, ST_UI4) \
    M(I8, i64, ST_I8) \
    M(UI8, u64, ST_UI8) \
    M(R4, float, ST_R4) \
    M(R8, double, ST_R8) \
    M(Cy, i64, ST_CY) \
    M(Date, double, ST_DATE) \
    M(Dec, Decimal_, ST_DEC)

#define VAR_TGT_LIST(M) \
    VAR_TGT_NUM_LIST(M) \
    M(Bool, i16, ST_BOOL)

#define GEN_FROM_STR(TGT, TTYPE, STORE) \
    i32 MEW4GAPI Var##TGT##FromStr(const u16* in, u32 lcid, u32 flags, TTYPE* out) { \
        (void)lcid; (void)flags; \
        if (!out) return E_INVALIDARG_; \
        return var_from_str_any(in, out, [&]() -> i32 { \
            double d = 0.0; \
            if (!var_bstr_parse_double(in, &d)) return DISP_E_TYPEMISMATCH_; \
            STORE; \
            return 0; \
        }); \
    }

i32 MEW4GAPI VarBoolFromStr(const u16* in, u32 lcid, u32 flags, i16* out) {
    (void)lcid; (void)flags;
    if (!out) return E_INVALIDARG_;
    if (!in) return DISP_E_TYPEMISMATCH_;
    char utf8[512];
    if (utf16_to_utf8(in, -1, utf8, sizeof(utf8)) < 0)
        return DISP_E_TYPEMISMATCH_;
    char* start = utf8;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n')
        ++start;
    char* end = start + strlen(start);
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n'))
        *--end = 0;
    if (strcasecmp(start, "true") == 0) {
        *out = (i16)-1;
        return 0;
    }
    if (strcasecmp(start, "false") == 0) {
        *out = 0;
        return 0;
    }
    double d = 0.0;
    if (!var_bstr_parse_double(in, &d))
        return DISP_E_TYPEMISMATCH_;
    *out = d != 0.0 ? (i16)-1 : (i16)0;
    return 0;
}

#define GEN_FROM_DISP(TGT, TTYPE, STORE) \
    i32 MEW4GAPI Var##TGT##FromDisp(void* in, u32 lcid, TTYPE* out) { \
        (void)in; (void)lcid; (void)out; \
        return DISP_E_TYPEMISMATCH_; \
    }

#define GEN_EXPORT_STR(TGT, TTYPE, STORE) \
    {"Var" #TGT "FromStr", 0, (void*)(uptr)&Var##TGT##FromStr, nullptr},
#define GEN_EXPORT_DISP(TGT, TTYPE, STORE) \
    {"Var" #TGT "FromDisp", 0, (void*)(uptr)&Var##TGT##FromDisp, nullptr},

VAR_TGT_NUM_LIST(GEN_FROM_STR)
VAR_TGT_LIST(GEN_FROM_DISP)

#define GEN_BSTR(TGT, TTYPE, STORE, SRC, STYPE, SEXPR) \
    i32 MEW4GAPI VarBstrFrom##SRC(STYPE in, u32 lcid, u32 flags, u16** out) { \
        (void)lcid; (void)flags; \
        if (!out) return E_INVALIDARG_; \
        double d = (SEXPR); \
        *out = var_bstr_from_any( \
            in, d, [&]() -> u16* { return var_bstr_from_source(#SRC, d); }); \
        return *out ? 0 : (i32)0x8007000Eu; \
    }

#define GEN_BSTR_EXPORT(TGT, TTYPE, STORE, SRC, STYPE, SEXPR) \
    {"VarBstrFrom" #SRC, 0, (void*)(uptr)&VarBstrFrom##SRC, nullptr},

VAR_SRC_LIST(GEN_BSTR, BSTR, u16*, ST_R8)

// ── VARIANT change-type and date conversion ───────────────────────────

i32 MEW4GAPI VariantTimeToSystemTime(double vtime, SYSTEMTIME* st) {
    if (!st)
        return 0;
    i64 year;
    u32 month, day, hour, minute, second;
    ole_date_to_parts(vtime, &year, &month, &day, &hour, &minute, &second);
    if (year < 1601 || year > 9999)
        return 0;
    memset(st, 0, sizeof(*st));
    st->wYear = (u16)year;
    st->wMonth = (u16)month;
    // OLE day 0 is 1899-12-30, a Saturday (6).
    i64 days = (i64)floor(vtime);
    st->wDayOfWeek = (u16)(((days + 6) % 7 + 7) % 7);
    st->wDay = (u16)day;
    st->wHour = (u16)hour;
    st->wMinute = (u16)minute;
    st->wSecond = (u16)second;
    return 1;
}

static i32 variant_change(void* dst, const void* src, u16 want) {
    if (!dst || !src)
        return E_INVALIDARG_;
    u32 source[4] = {};
    i32 hr = VariantCopyInd(source, src);
    if (hr < 0)
        return hr;
    u16 have;
    memcpy(&have, source, sizeof(have));
    if (have == want) {
        hr = VariantCopy(dst, source);
        VariantClear(source);
        return hr;
    }
    if (have == 1 || (have & 0xf000) || have == 9 || have == 13) {
        VariantClear(source);
        return DISP_E_TYPEMISMATCH_;
    }
    // Integer-to-integer (and integer-to-BSTR) conversion is exact; routing it
    // through a double would round VT_I8/VT_UI8 values above 2^53.
    bool want_int = var_is_integer_type(want);
    // VT_BOOL becomes the text "True"/"False", not 0/-1, so leave it to the
    // common path below that formats booleans.
    if (want_int || (want == VT_BSTR_ && have != 11)) {
        i64 sv = 0;
        u64 uv = 0;
        bool src_signed = true;
        bool got = var_read_integer(source, &sv, &uv, &src_signed);
        if (!got && have == VT_BSTR_ && want_int)
            got = var_parse_integer_text(*(u16* const*)((u8*)source + 8), want,
                                         &sv, &uv, &src_signed);
        if (got) {
            u32 exact[4] = {};
            u8* ep = (u8*)exact;
            *(u16*)ep = want;
            i32 ehr = 0;
            if (want == VT_BSTR_) {
                u16* b = src_signed ? var_i64_to_bstr(sv) : var_u64_to_bstr(uv);
                if (!b) {
                    VariantClear(source);
                    return (i32)0x8007000Eu;
                }
                *(u16**)(ep + 8) = b;
            } else {
                ehr = var_exact_convert(want, ep + 8, src_signed, sv, uv);
            }
            VariantClear(source);
            if (ehr)
                return ehr;
            hr = VariantClear(dst);
            if (hr < 0) {
                VariantClear(exact);
                return hr;
            }
            memcpy(dst, exact, sizeof(exact));
            return 0;
        }
    }
    double d = var_to_double(source);
    if (have == VT_BSTR_ && want != VT_EMPTY_) {
        const u16* text = *(u16* const*)((u8*)source + 8);
        char utf8[512];
        i32 len = text ? utf16_to_utf8(text, (i32)bstr_len(text), nullptr, 0) : 0;
        if (len <= 0 || len >= (i32)sizeof(utf8)) {
            VariantClear(source);
            return DISP_E_TYPEMISMATCH_;
        }
        utf16_to_utf8(text, (i32)bstr_len(text), utf8, sizeof(utf8));
        utf8[len] = 0;
        char* start = utf8;
        while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n') ++start;
        char* end = start + strlen(start);
        while (end > start && (end[-1] == ' ' || end[-1] == '\t' ||
                               end[-1] == '\r' || end[-1] == '\n'))
            *--end = 0;
        bool parsed = false;
        if (want == 11 && strcasecmp(start, "true") == 0) {
            d = -1.0;
            parsed = true;
        } else if (want == 11 && strcasecmp(start, "false") == 0) {
            d = 0.0;
            parsed = true;
        } else {
            end = nullptr;
            d = strtod(start, &end);
            parsed = end != start;
            while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
            parsed = parsed && *end == 0;
        }
        if (!parsed || !isfinite(d)) {
            VariantClear(source);
            return DISP_E_TYPEMISMATCH_;
        }
    }
    VariantClear(source);
    u32 result[4] = {};
    u8* p = (u8*)result;
    *(u16*)p = want;
    i32 conversion_hr = 0;
    switch (want) {
    case 0: break; // VT_EMPTY
    case 2: conversion_hr = var_store_integer((i16*)(p + 8), d); break;
    case 3: case 22: conversion_hr = var_store_integer((i32*)(p + 8), d); break;
    case 4: *(float*)(p + 8) = (float)d; break;
    case 5: case 7: *(double*)(p + 8) = d; break;
    case 6: *(i64*)(p + 8) = (i64)(d * 10000.0 + (d < 0 ? -0.5 : 0.5)); break;
    case 8: {
        u16* b = (have == VT_EMPTY_) ? bstr_alloc(nullptr, 0)
                 : (have == 11)
                       ? var_bool_to_bstr(d != 0.0 ? (i16)-1 : (i16)0)
                       : var_double_to_bstr(d);
        if (!b) return (i32)0x8007000Eu;
        *(u16**)(p + 8) = b;
        break;
    }
    case 10: conversion_hr = var_store_integer((i32*)(p + 8), d); break;
    case 11: *(i16*)(p + 8) = d != 0.0 ? (i16)-1 : (i16)0; break;
    case 14: conversion_hr = decimal_store((Decimal_*)p, d); *(u16*)p = want; break;
    case 16: conversion_hr = var_store_integer((i8*)(p + 8), d); break;
    case 17: conversion_hr = var_store_integer((u8*)(p + 8), d); break;
    case 18: conversion_hr = var_store_integer((u16*)(p + 8), d); break;
    case 19: case 23: conversion_hr = var_store_integer((u32*)(p + 8), d); break;
    case 20: conversion_hr = var_store_integer((i64*)(p + 8), d); break;
    case 21: conversion_hr = var_store_integer((u64*)(p + 8), d); break;
    default:
        return DISP_E_TYPEMISMATCH_;
    }
    if (conversion_hr)
        return conversion_hr;
    hr = VariantClear(dst);
    if (hr < 0) {
        VariantClear(result);
        return hr;
    }
    memcpy(dst, result, sizeof(result));
    return 0;
}

i32 MEW4GAPI VariantChangeType(void* dst, const void* src, u16 flags, u16 vt) {
    (void)flags;
    return variant_change(dst, src, vt);
}

i32 MEW4GAPI VariantChangeTypeEx(void* dst, const void* src, u32 lcid, u16 flags, u16 vt) {
    (void)lcid;
    (void)flags;
    return variant_change(dst, src, vt);
}

// ── SafeArray extras ───────────────────────────────────────────────────

i32 MEW4GAPI SafeArrayDestroyDescriptor(SafeArray_* psa) {
    if (!psa)
        return 0;
    if (psa->cLocks)
        return (i32)0x8002000du;
    // Data is a separate allocation and belongs to SafeArrayDestroyData.
    if (!(psa->fFeatures & 0x7)) safearray_free_descriptor(psa);
    return 0;
}

i32 MEW4GAPI SafeArrayAllocDescriptorEx(u16 vt, u32 cDims, SafeArray_** out) {
    if (!safearray_element_size(vt)) {
        if (out) *out = nullptr;
        return E_INVALIDARG_;
    }
    i32 hr = SafeArrayAllocDescriptor(cDims, out);
    if (hr < 0 || !out || !*out)
        return hr;
    (*out)->cbElements = safearray_element_size(vt);
    (*out)->fFeatures = FADF_HAVEVARTYPE_;
    switch (vt & 0x0fff) {
    case 8: (*out)->fFeatures |= FADF_BSTR_; break;
    case 9: (*out)->fFeatures |= FADF_DISPATCH_; break;
    case 12: (*out)->fFeatures |= FADF_VARIANT_; break;
    case 13: (*out)->fFeatures |= FADF_UNKNOWN_; break;
    default: break;
    }
    *safearray_vt_slot(*out) = vt;
    return 0;
}

i32 MEW4GAPI SafeArrayDestroyData(SafeArray_* psa) {
    if (!psa)
        return E_INVALIDARG_;
    if (psa->cLocks)
        return (i32)0x8002000du;
    if (psa->fFeatures & 0x20) return (i32)0x80004001u; // FADF_RECORD
    if (psa->pvData) {
        usize count;
        if (!safearray_count(psa, &count)) return E_INVALIDARG_;
        for (usize i = 0; i < count; ++i) {
            u8* element = (u8*)psa->pvData + i * psa->cbElements;
            if (psa->fFeatures & FADF_BSTR_) {
                bstr_free(*(u16**)element);
                *(u16**)element = nullptr;
            } else if (psa->fFeatures & (FADF_UNKNOWN_ | FADF_DISPATCH_)) {
                void* obj = *(void**)element;
                *(void**)element = nullptr;
                if (obj) {
                    GuestCallFp fp;
                    ((u32(MEW4GAPI*)(void*))(*(void***)obj)[2])(obj);
                }
            } else if (psa->fFeatures & FADF_VARIANT_) {
                i32 hr = VariantClear(element);
                if (hr < 0) return hr;
            }
        }
        if (!(psa->fFeatures & 0x7)) free(psa->pvData);
        psa->pvData = nullptr;
    }
    return 0;
}

u32 MEW4GAPI SafeArrayGetDim(SafeArray_* psa) {
    return psa ? psa->cDims : 0;
}

i32 MEW4GAPI SafeArrayGetElement(SafeArray_* psa, i32* indices, void* out) {
    if (!psa || !indices || !out)
        return E_INVALIDARG_;
    void* src = nullptr;
    i32 hr = SafeArrayPtrOfIndex(psa, indices, &src);
    if (hr < 0)
        return hr;
    if (psa->fFeatures & FADF_BSTR_) {
        u16* b = *(u16**)src;
        u16* copy = b ? SysAllocStringByteLen((const char*)b, SysStringByteLen(b)) : nullptr;
        if (b && !copy)
            return (i32)0x8007000eu;
        *(u16**)out = copy;
    } else if (psa->fFeatures & (FADF_UNKNOWN_ | FADF_DISPATCH_)) {
        void* obj = *(void**)src;
        if (obj) {
            GuestCallFp fp;
            ((u32(MEW4GAPI*)(void*))(*(void***)obj)[1])(obj);
        }
        *(void**)out = obj;
    } else if (psa->fFeatures & FADF_VARIANT_) {
        VariantInit(out);
        return VariantCopy(out, src);
    } else {
        memcpy(out, src, psa->cbElements);
    }
    return 0;
}

SafeArray_* MEW4GAPI SafeArrayCreateVector(u16 vt, i32 lbound, u32 count) {
    SafeArrayBound_ bound = {count, lbound};
    return SafeArrayCreate(vt, 1, &bound);
}

i32 MEW4GAPI VectorFromBstr(u16* str, SafeArray_** out) {
    if (!out)
        return E_INVALIDARG_;
    *out = nullptr;
    u32 len = SysStringByteLen(str);
    SafeArray_* psa = SafeArrayCreateVector(17 /*VT_UI1*/, 0, len);
    if (!psa)
        return (i32)0x8007000Eu;
    if (len)
        memcpy(psa->pvData, str, len);
    *out = psa;
    return 0;
}

i32 MEW4GAPI BstrFromVector(SafeArray_* psa, u16** out) {
    if (!out)
        return E_INVALIDARG_;
    *out = nullptr;
    if (!psa || psa->cDims != 1 || psa->cbElements != 1)
        return E_INVALIDARG_;
    usize count = 1;
    if (!safearray_count(psa, &count) || (count && !psa->pvData))
        return E_INVALIDARG_;
    *out = SysAllocStringByteLen((const char*)psa->pvData, (u32)count);
    return *out ? 0 : (i32)0x8007000Eu;
}

i32 MEW4GAPI VarBstrFromDisp(void* in, u32 lcid, u32 flags, u16** out) {
    (void)in; (void)lcid; (void)flags;
    if (!out)
        return E_INVALIDARG_;
    *out = nullptr;
    return DISP_E_TYPEMISMATCH_;
}

// ── VARIANT arithmetic ────────────────────────────────────────────────

static void variant_set_double(void* out, double d) {
    if (!out)
        return;
    VariantClear(out);
    u8* p = (u8*)out;
    *(u16*)p = 5; // VT_R8
    *(double*)(p + 8) = d;
}

static void variant_set_i4(void* out, i32 v) {
    if (!out)
        return;
    VariantClear(out);
    u8* p = (u8*)out;
    *(u16*)p = 3; // VT_I4
    *(i32*)(p + 8) = v;
}

i32 MEW4GAPI VarNeg(const void* in, void* out) {
    if (!in || !out)
        return E_INVALIDARG_;
    variant_set_double(out, -var_to_double(in));
    return 0;
}

i32 MEW4GAPI VarNot(const void* in, void* out) {
    if (!in || !out)
        return E_INVALIDARG_;
    variant_set_i4(out, ~(i32)var_double_to_i64(var_to_double(in)));
    return 0;
}

static bool var_extract_bstr(const void* v, const u16** out) {
    v = var_deref_variant(v);
    if (!v)
        return false;
    u16 vt = *(const u16*)v;
    if ((vt & 0x0fff) != VT_BSTR_)
        return false;
    if (vt & 0x4000) {
        const u16* const* pp = *(const u16* const* const*)((const u8*)v + 8);
        *out = pp ? *pp : nullptr;
    } else {
        *out = *(const u16* const*)((const u8*)v + 8);
    }
    return true;
}

i32 MEW4GAPI VarAdd(const void* left, const void* right, void* out) {
    if (!left || !right || !out)
        return E_INVALIDARG_;
    const u16 *ls = nullptr, *rs = nullptr;
    if (var_extract_bstr(left, &ls) && var_extract_bstr(right, &rs)) {
        u32 llen = bstr_len(ls);
        u32 rlen = bstr_len(rs);
        if (llen > (u32)-1 - rlen)
            return (i32)0x8007000Eu;
        u16* joined = bstr_alloc(nullptr, llen + rlen);
        if (!joined)
            return (i32)0x8007000Eu;
        if (ls && llen)
            memcpy(joined, ls, (usize)llen * 2);
        if (rs && rlen)
            memcpy(joined + llen, rs, (usize)rlen * 2);
        joined[llen + rlen] = 0;
        i32 hr = VariantClear(out);
        if (hr < 0) {
            bstr_free(joined);
            return hr;
        }
        *(u16*)out = VT_BSTR_;
        *(u16**)((u8*)out + 8) = joined;
        return 0;
    }
    double a = var_to_double(left);
    double b = var_to_double(right);
    variant_set_double(out, a + b);
    return 0;
}

#define VAR_BINOP(NAME, EXPR) \
    i32 MEW4GAPI NAME(const void* left, const void* right, void* out) { \
        if (!left || !right || !out) return E_INVALIDARG_; \
        double a = var_to_double(left); \
        double b = var_to_double(right); \
        variant_set_double(out, (EXPR)); \
        return 0; \
    }

VAR_BINOP(VarSub, a - b)
VAR_BINOP(VarMul, a * b)

static i32 var_div(const void* left, const void* right, void* out, bool integer) {
    if (!left || !right || !out)
        return E_INVALIDARG_;
    double b = var_to_double(right);
    if (b == 0.0)
        return (i32)0x80020012u; // DISP_E_DIVBYZERO
    double a = var_to_double(left);
    if (integer) {
        i32 numerator = 0, denominator = 0;
        i32 hr = var_store_integer(&numerator, a);
        if (hr < 0) return hr;
        hr = var_store_integer(&denominator, b);
        if (hr < 0) return hr;
        if (!denominator) return (i32)0x80020012u; // DISP_E_DIVBYZERO
        if (numerator == (-2147483647 - 1) && denominator == -1)
            return (i32)0x8002000au; // DISP_E_OVERFLOW
        variant_set_i4(out, numerator / denominator);
    } else {
        variant_set_double(out, a / b);
    }
    return 0;
}

i32 MEW4GAPI VarDiv(const void* left, const void* right, void* out) {
    return var_div(left, right, out, false);
}

i32 MEW4GAPI VarIdiv(const void* left, const void* right, void* out) {
    return var_div(left, right, out, true);
}

i32 MEW4GAPI VarMod(const void* left, const void* right, void* out) {
    if (!left || !right || !out)
        return E_INVALIDARG_;
    double b = var_to_double(right);
    if (b == 0.0)
        return (i32)0x80020012u;
    variant_set_double(out, fmod(var_to_double(left), b));
    return 0;
}

#define VAR_BITOP(NAME, OP) \
    i32 MEW4GAPI NAME(const void* left, const void* right, void* out) { \
        if (!left || !right || !out) return E_INVALIDARG_; \
        i64 a = var_double_to_i64(var_to_double(left)); \
        i64 b = var_double_to_i64(var_to_double(right)); \
        variant_set_i4(out, (i32)(a OP b)); \
        return 0; \
    }

VAR_BITOP(VarAnd, &)
VAR_BITOP(VarOr, |)
VAR_BITOP(VarXor, ^)

static u16 var_cmp_fold(u16 c) {
    if (c < 0x80)
        return (c >= 'A' && c <= 'Z') ? (u16)(c + ('a' - 'A')) : c;
    u16 folded = c;
    if (unicode::map(&c, 1, &folded, 1, unicode::kLower) < 1)
        return c;
    return folded;
}

i32 MEW4GAPI VarCmp(const void* left, const void* right, u32 lcid, u32 flags) {
    (void)lcid;
    if (!left || !right)
        return (i32)0x80020005u;
    const void* lv = var_deref_variant(left);
    const void* rv = var_deref_variant(right);
    if (lv && rv) {
        bool ln = (*(const u16*)lv & 0x0fff) == 1; // VT_NULL
        bool rn = (*(const u16*)rv & 0x0fff) == 1;
        if (ln || rn)
            return 3; // VARCMP_NULL
    }
    const u16 *a_str = nullptr, *b_str = nullptr;
    if (var_extract_bstr(left, &a_str) && var_extract_bstr(right, &b_str)) {
        u32 a_len = bstr_len(a_str);
        u32 b_len = bstr_len(b_str);
        u32 n = a_len < b_len ? a_len : b_len;
        bool fold = (flags & 0x00000001u) != 0; // NORM_IGNORECASE
        for (u32 i = 0; i < n; ++i) {
            u16 ca = a_str[i];
            u16 cb = b_str[i];
            if (fold) {
                ca = var_cmp_fold(ca);
                cb = var_cmp_fold(cb);
            }
            if (ca != cb)
                return ca < cb ? 0 : 2; // VARCMP_LT / VARCMP_GT
        }
        if (a_len == b_len) return 1; // VARCMP_EQ
        return a_len < b_len ? 0 : 2;
    }
    double a = var_to_double(left);
    double b = var_to_double(right);
    if (a < b) return 0; // VARCMP_LT
    if (a > b) return 2; // VARCMP_GT
    return 1; // VARCMP_EQ
}

// ── Error info and type libraries ─────────────────────────────────────

struct ErrorInfo_ {
    void** create_vtable;
    void** error_vtable;
    u32 refs;
    u32 help_context;
    GUID guid;
    u16* description;
    u16* help_file;
    u16* source;
};

extern void* ei_create_vtable[8];
extern void* ei_error_vtable[8];
static ErrorInfo_* ei_owner(void* self) {
    return *(void***)self == ei_error_vtable ? (ErrorInfo_*)((u8*)self - sizeof(void*))
                                              : (ErrorInfo_*)self;
}
static u32 MEW4GAPI ei_qi(void* self, const GUID* iid, void** out) {
    if (!out) return 0x80004003u;
    *out = nullptr;
    if (!iid) return 0x80004002u;
    static const GUID unknown = {0, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
    static const GUID create = {0x22f03340, 0x547d, 0x101b, {0x8e, 0x65, 0x08, 0x00, 0x2b, 0x2b, 0xd1, 0x19}};
    static const GUID error = {0x1cf2b120, 0x547d, 0x101b, {0x8e, 0x65, 0x08, 0x00, 0x2b, 0x2b, 0xd1, 0x19}};
    ErrorInfo_* e = ei_owner(self);
    if (!memcmp(iid, &error, sizeof(GUID))) *out = &e->error_vtable;
    else if (!memcmp(iid, &create, sizeof(GUID)) || !memcmp(iid, &unknown, sizeof(GUID))) *out = e;
    else return 0x80004002u;
    __atomic_add_fetch(&e->refs, 1, __ATOMIC_RELAXED);
    return 0;
}
static u32 MEW4GAPI ei_addref(void* self) {
    ErrorInfo_* e = ei_owner(self);
    return __atomic_add_fetch(&e->refs, 1, __ATOMIC_RELAXED);
}
static u32 MEW4GAPI ei_release(void* self) {
    ErrorInfo_* e = ei_owner(self);
    u32 n = __atomic_sub_fetch(&e->refs, 1, __ATOMIC_ACQ_REL);
    if (n)
        return n;
    bstr_free(e->description);
    bstr_free(e->help_file);
    bstr_free(e->source);
    free(e);
    return 0;
}
static u32 MEW4GAPI ei_set_desc(void* self, const u16* text) {
    ErrorInfo_* e = ei_owner(self);
    bstr_free(e->description);
    e->description = SysAllocString(text);
    return 0;
}
static u32 MEW4GAPI ei_set_guid(void* self, const GUID* guid) {
    ErrorInfo_* e = ei_owner(self);
    if (guid)
        e->guid = *guid;
    return 0;
}
static u32 MEW4GAPI ei_set_help(void* self, const u16* text) {
    ErrorInfo_* e = ei_owner(self);
    bstr_free(e->help_file);
    e->help_file = SysAllocString(text);
    return 0;
}
static u32 MEW4GAPI ei_set_context(void* self, u32 context) {
    ei_owner(self)->help_context = context;
    return 0;
}
static u32 MEW4GAPI ei_get_desc(void* self, u16** out) {
    if (!out) return 0x80004003u; // E_POINTER
    *out = var_text_to_bstr(ei_owner(self)->description);
    return *out ? 0 : 0x8007000eu; // E_OUTOFMEMORY
}
static u32 MEW4GAPI ei_get_guid(void* self, GUID* out) {
    if (!out) return 0x80004003u; // E_POINTER
    *out = ei_owner(self)->guid;
    return 0;
}
static u32 MEW4GAPI ei_get_help(void* self, u16** out) {
    if (!out) return 0x80004003u; // E_POINTER
    *out = var_text_to_bstr(ei_owner(self)->help_file);
    return *out ? 0 : 0x8007000eu; // E_OUTOFMEMORY
}
static u32 MEW4GAPI ei_get_context(void* self, u32* out) {
    if (!out) return 0x80004003u; // E_POINTER
    *out = ei_owner(self)->help_context;
    return 0;
}
static u32 MEW4GAPI ei_get_source(void* self, u16** out) {
    if (!out) return 0x80004003u; // E_POINTER
    *out = var_text_to_bstr(ei_owner(self)->source);
    return *out ? 0 : 0x8007000eu; // E_OUTOFMEMORY
}

static u32 MEW4GAPI ei_set_source(void* self, const u16* text) {
    ErrorInfo_* e = ei_owner(self);
    bstr_free(e->source);
    e->source = SysAllocString(text);
    return 0;
}
void* ei_create_vtable[8] = {
    (void*)(uptr)&ei_qi, (void*)(uptr)&ei_addref, (void*)(uptr)&ei_release,
    (void*)(uptr)&ei_set_guid, (void*)(uptr)&ei_set_source, (void*)(uptr)&ei_set_desc,
    (void*)(uptr)&ei_set_help, (void*)(uptr)&ei_set_context,
};
void* ei_error_vtable[8] = {
    (void*)(uptr)&ei_qi, (void*)(uptr)&ei_addref, (void*)(uptr)&ei_release,
    (void*)(uptr)&ei_get_guid, (void*)(uptr)&ei_get_source, (void*)(uptr)&ei_get_desc,
    (void*)(uptr)&ei_get_help, (void*)(uptr)&ei_get_context,
};

static __thread void* g_last_error_info;

i32 MEW4GAPI CreateErrorInfo(void** out) {
    if (!out)
        return E_INVALIDARG_;
    ErrorInfo_* e = (ErrorInfo_*)calloc(1, sizeof(ErrorInfo_));
    if (!e)
        return (i32)0x8007000Eu;
    e->create_vtable = ei_create_vtable;
    e->error_vtable = ei_error_vtable;
    e->refs = 1;
    *out = e;
    return 0;
}

i32 MEW4GAPI SetErrorInfo(u32 reserved, void* info) {
    (void)reserved;
    if (info) {
        GuestCallFp fp;
        ((u32(MEW4GAPI*)(void*))(*(void***)info)[1])(info);
    }
    void* old = g_last_error_info;
    g_last_error_info = info;
    if (old) {
        GuestCallFp fp;
        ((u32(MEW4GAPI*)(void*))(*(void***)old)[2])(old);
    }
    return 0;
}

i32 MEW4GAPI GetErrorInfo(u32 reserved, void** out) {
    (void)reserved;
    if (!out)
        return E_INVALIDARG_;
    *out = g_last_error_info;
    if (!g_last_error_info)
        return 1; // S_FALSE
    g_last_error_info = nullptr;
    return 0;
}

i32 MEW4GAPI DispGetIDsOfNames(void* tinfo, const u16** names, u32 count,
                               u32* ids) {
    (void)tinfo; (void)names; (void)count; (void)ids;
    return DISP_E_UNKNOWNNAME_;
}

u32 MEW4GAPI LHashValOfNameSys(u32 sys_kind, u32 lcid, const u16* name) {
    (void)sys_kind;
    (void)lcid;
    u32 hash = 0;
    if (name)
        for (; *name; name++)
            hash = (hash * 65599u) + (u32)*name;
    return hash;
}

i32 MEW4GAPI LoadTypeLib(const u16* name, void** out) {
    (void)name;
    if (out)
        *out = nullptr;
    return TYPE_E_CANTLOADLIBRARY_;
}

i32 MEW4GAPI LoadTypeLibEx(const u16* name, u32 kind, void** out) {
    (void)kind;
    return LoadTypeLib(name, out);
}

i32 MEW4GAPI LoadRegTypeLib(const GUID* libid, u16 major, u16 minor, u32 lcid, void** out) {
    (void)libid; (void)major; (void)minor; (void)lcid;
    if (out)
        *out = nullptr;
    return TYPE_E_CANTLOADLIBRARY_;
}

i32 MEW4GAPI UnRegisterTypeLib(const GUID* libid, u16 major, u16 minor, u32 lcid, u32 sys_kind) {
    (void)libid; (void)major; (void)minor; (void)lcid; (void)sys_kind;
    return TYPE_E_CANTLOADLIBRARY_;
}

i32 MEW4GAPI OleCreateFontIndirect(const void* desc, const GUID* iid, void** out) {
    (void)desc; (void)iid;
    if (out)
        *out = nullptr;
    return (i32)0x80004002u; // E_NOINTERFACE
}

static const ModuleExport g_oleaut_exports[] = {
    {"VariantTimeToSystemTime", 0, (void*)(uptr)&VariantTimeToSystemTime, nullptr},
    {"VariantChangeType", 0, (void*)(uptr)&VariantChangeType, nullptr},
    {"VariantChangeTypeEx", 0, (void*)(uptr)&VariantChangeTypeEx, nullptr},
    {"SafeArrayDestroyDescriptor", 0, (void*)(uptr)&SafeArrayDestroyDescriptor, nullptr},
    {"SafeArrayAllocDescriptorEx", 0, (void*)(uptr)&SafeArrayAllocDescriptorEx, nullptr},
    {"SafeArrayDestroyData", 0, (void*)(uptr)&SafeArrayDestroyData, nullptr},
    {"SafeArrayGetDim", 0, (void*)(uptr)&SafeArrayGetDim, nullptr},
    {"SafeArrayGetElement", 0, (void*)(uptr)&SafeArrayGetElement, nullptr},
    {"SafeArrayCreateVector", 0, (void*)(uptr)&SafeArrayCreateVector, nullptr},
    {"VectorFromBstr", 0, (void*)(uptr)&VectorFromBstr, nullptr},
    {"BstrFromVector", 0, (void*)(uptr)&BstrFromVector, nullptr},
    {"GetErrorInfo", 0, (void*)(uptr)&GetErrorInfo, nullptr},
    {"SetErrorInfo", 0, (void*)(uptr)&SetErrorInfo, nullptr},
    {"CreateErrorInfo", 0, (void*)(uptr)&CreateErrorInfo, nullptr},
    {"DispGetIDsOfNames", 0, (void*)(uptr)&DispGetIDsOfNames, nullptr},
    {"LoadTypeLib", 0, (void*)(uptr)&LoadTypeLib, nullptr},
    {"LoadRegTypeLib", 0, (void*)(uptr)&LoadRegTypeLib, nullptr},
    {"LHashValOfNameSys", 0, (void*)(uptr)&LHashValOfNameSys, nullptr},
    {"LoadTypeLibEx", 0, (void*)(uptr)&LoadTypeLibEx, nullptr},
    {"UnRegisterTypeLib", 0, (void*)(uptr)&UnRegisterTypeLib, nullptr},
    {"OleCreateFontIndirect", 0, (void*)(uptr)&OleCreateFontIndirect, nullptr},
    {"VarBstrFromDisp", 0, (void*)(uptr)&VarBstrFromDisp, nullptr},
    {"VarNeg", 0, (void*)(uptr)&VarNeg, nullptr},
    {"VarNot", 0, (void*)(uptr)&VarNot, nullptr},
    {"VarAdd", 0, (void*)(uptr)&VarAdd, nullptr},
    {"VarSub", 0, (void*)(uptr)&VarSub, nullptr},
    {"VarMul", 0, (void*)(uptr)&VarMul, nullptr},
    {"VarDiv", 0, (void*)(uptr)&VarDiv, nullptr},
    {"VarIdiv", 0, (void*)(uptr)&VarIdiv, nullptr},
    {"VarMod", 0, (void*)(uptr)&VarMod, nullptr},
    {"VarAnd", 0, (void*)(uptr)&VarAnd, nullptr},
    {"VarOr", 0, (void*)(uptr)&VarOr, nullptr},
    {"VarXor", 0, (void*)(uptr)&VarXor, nullptr},
    {"VarCmp", 0, (void*)(uptr)&VarCmp, nullptr},
    VAR_SRC_LIST(GEN_EXPORT, I1, i8, ST_I1)
    VAR_SRC_LIST(GEN_EXPORT, I2, i16, ST_I2)
    VAR_SRC_LIST(GEN_EXPORT, I4, i32, ST_I4)
    VAR_SRC_LIST(GEN_EXPORT, UI1, u8, ST_UI1)
    VAR_SRC_LIST(GEN_EXPORT, UI2, u16, ST_UI2)
    VAR_SRC_LIST(GEN_EXPORT, UI4, u32, ST_UI4)
    VAR_SRC_LIST(GEN_EXPORT, I8, i64, ST_I8)
    VAR_SRC_LIST(GEN_EXPORT, UI8, u64, ST_UI8)
    VAR_SRC_LIST(GEN_EXPORT, R4, float, ST_R4)
    VAR_SRC_LIST(GEN_EXPORT, R8, double, ST_R8)
    VAR_SRC_LIST(GEN_EXPORT, Cy, i64, ST_CY)
    VAR_SRC_LIST(GEN_EXPORT, Date, double, ST_DATE)
    VAR_SRC_LIST(GEN_EXPORT, Bool, i16, ST_BOOL)
    VAR_SRC_LIST(GEN_EXPORT, Dec, Decimal_, ST_DEC)
    VAR_TGT_LIST(GEN_EXPORT_STR)
    VAR_TGT_LIST(GEN_EXPORT_DISP)
    VAR_SRC_LIST(GEN_BSTR_EXPORT, BSTR, u16*, ST_R8)
    {"DosDateTimeToVariantTime", 0, (void*)(uptr)&DosDateTimeToVariantTime, nullptr},
    {"SafeArrayAllocDescriptor", 0, (void*)(uptr)&SafeArrayAllocDescriptor, nullptr},
    {"SafeArrayDestroy", 0, (void*)(uptr)&SafeArrayDestroy, nullptr},
    {"SafeArrayAllocData", 0, (void*)(uptr)&SafeArrayAllocData, nullptr},
    {"SafeArrayCreate", 0, (void*)(uptr)&SafeArrayCreate, nullptr},
    {"SafeArrayAccessData", 0, (void*)(uptr)&SafeArrayAccessData, nullptr},
    {"SafeArrayUnaccessData", 0, (void*)(uptr)&SafeArrayUnaccessData, nullptr},
    {"VariantTimeToDosDateTime", 0, (void*)(uptr)&VariantTimeToDosDateTime, nullptr},
    {"GetActiveObject", 0, (void*)(uptr)&GetActiveObject, nullptr},
    {"SafeArrayCopy", 0, (void*)(uptr)&SafeArrayCopy, nullptr},
    {"SafeArrayGetUBound", 0, (void*)(uptr)&SafeArrayGetUBound, nullptr},
    {"SafeArrayGetLBound", 0, (void*)(uptr)&SafeArrayGetLBound, nullptr},
    {"SafeArrayGetVartype", 0, (void*)(uptr)&SafeArrayGetVartype, nullptr},
    {"SafeArrayPtrOfIndex", 0, (void*)(uptr)&SafeArrayPtrOfIndex, nullptr},
    {"SafeArrayPutElement", 0, (void*)(uptr)&SafeArrayPutElement, nullptr},
    {"SystemTimeToVariantTime", 0, (void*)(uptr)&SystemTimeToVariantTime, nullptr},
    {"VariantCopyInd", 0, (void*)(uptr)&VariantCopyInd, nullptr},
    {"SysAllocString", 0, (void*)(uptr)&SysAllocString, nullptr},
    {"SysAllocStringLen", 0, (void*)(uptr)&SysAllocStringLen, nullptr},
    {"SysAllocStringByteLen", 0, (void*)(uptr)&SysAllocStringByteLen, nullptr},
    {"SysFreeString", 0, (void*)(uptr)&SysFreeString, nullptr},
    {"SysStringLen", 0, (void*)(uptr)&SysStringLen, nullptr},
    {"SysStringByteLen", 0, (void*)(uptr)&SysStringByteLen, nullptr},
    {"SysReAllocString", 0, (void*)(uptr)&SysReAllocString, nullptr},
    {"SysReAllocStringLen", 0, (void*)(uptr)&SysReAllocStringLen, nullptr},
    {"VariantInit", 0, (void*)(uptr)&VariantInit, nullptr},
    {"VariantClear", 0, (void*)(uptr)&VariantClear, nullptr},
    {"VariantCopy", 0, (void*)(uptr)&VariantCopy, nullptr},
};

// Real oleaut32.dll export ordinals (Wine oleaut32.spec). The generated
// manifest numbers exports sequentially, which does not match Windows; an
// ordinal import such as VariantTimeToDosDateTime(13) must not land on
// VariantInit.
static const ModuleOrdinal g_oleaut_ordinals[] = {
    {2, "SysAllocString"},
    {3, "SysReAllocString"},
    {4, "SysAllocStringLen"},
    {5, "SysReAllocStringLen"},
    {6, "SysFreeString"},
    {7, "SysStringLen"},
    {8, "VariantInit"},
    {9, "VariantClear"},
    {10, "VariantCopy"},
    {11, "VariantCopyInd"},
    {12, "VariantChangeType"},
    {13, "VariantTimeToDosDateTime"},
    {14, "DosDateTimeToVariantTime"},
    {15, "SafeArrayCreate"},
    {16, "SafeArrayDestroy"},
    {17, "SafeArrayGetDim"},
    {19, "SafeArrayGetUBound"},
    {20, "SafeArrayGetLBound"},
    {23, "SafeArrayAccessData"},
    {24, "SafeArrayUnaccessData"},
    {25, "SafeArrayGetElement"},
    {26, "SafeArrayPutElement"},
    {27, "SafeArrayCopy"},
    {29, "DispGetIDsOfNames"},
    {35, "GetActiveObject"},
    {36, "SafeArrayAllocDescriptor"},
    {37, "SafeArrayAllocData"},
    {38, "SafeArrayDestroyDescriptor"},
    {39, "SafeArrayDestroyData"},
    {41, "SafeArrayAllocDescriptorEx"},
    {48, "VarI2FromUI1"},
    {49, "VarI2FromI4"},
    {50, "VarI2FromR4"},
    {51, "VarI2FromR8"},
    {52, "VarI2FromCy"},
    {53, "VarI2FromDate"},
    {54, "VarI2FromStr"},
    {55, "VarI2FromDisp"},
    {56, "VarI2FromBool"},
    {58, "VarI4FromUI1"},
    {59, "VarI4FromI2"},
    {60, "VarI4FromR4"},
    {61, "VarI4FromR8"},
    {62, "VarI4FromCy"},
    {63, "VarI4FromDate"},
    {64, "VarI4FromStr"},
    {65, "VarI4FromDisp"},
    {66, "VarI4FromBool"},
    {68, "VarR4FromUI1"},
    {69, "VarR4FromI2"},
    {70, "VarR4FromI4"},
    {71, "VarR4FromR8"},
    {72, "VarR4FromCy"},
    {73, "VarR4FromDate"},
    {74, "VarR4FromStr"},
    {75, "VarR4FromDisp"},
    {76, "VarR4FromBool"},
    {77, "SafeArrayGetVartype"},
    {78, "VarR8FromUI1"},
    {79, "VarR8FromI2"},
    {80, "VarR8FromI4"},
    {81, "VarR8FromR4"},
    {82, "VarR8FromCy"},
    {83, "VarR8FromDate"},
    {84, "VarR8FromStr"},
    {85, "VarR8FromDisp"},
    {86, "VarR8FromBool"},
    {88, "VarDateFromUI1"},
    {89, "VarDateFromI2"},
    {90, "VarDateFromI4"},
    {91, "VarDateFromR4"},
    {92, "VarDateFromR8"},
    {93, "VarDateFromCy"},
    {94, "VarDateFromStr"},
    {95, "VarDateFromDisp"},
    {96, "VarDateFromBool"},
    {98, "VarCyFromUI1"},
    {99, "VarCyFromI2"},
    {100, "VarCyFromI4"},
    {101, "VarCyFromR4"},
    {102, "VarCyFromR8"},
    {103, "VarCyFromDate"},
    {104, "VarCyFromStr"},
    {105, "VarCyFromDisp"},
    {106, "VarCyFromBool"},
    {108, "VarBstrFromUI1"},
    {109, "VarBstrFromI2"},
    {110, "VarBstrFromI4"},
    {111, "VarBstrFromR4"},
    {112, "VarBstrFromR8"},
    {113, "VarBstrFromCy"},
    {114, "VarBstrFromDate"},
    {115, "VarBstrFromDisp"},
    {116, "VarBstrFromBool"},
    {118, "VarBoolFromUI1"},
    {119, "VarBoolFromI2"},
    {120, "VarBoolFromI4"},
    {121, "VarBoolFromR4"},
    {122, "VarBoolFromR8"},
    {123, "VarBoolFromDate"},
    {124, "VarBoolFromCy"},
    {125, "VarBoolFromStr"},
    {126, "VarBoolFromDisp"},
    {130, "VarUI1FromI2"},
    {131, "VarUI1FromI4"},
    {132, "VarUI1FromR4"},
    {133, "VarUI1FromR8"},
    {134, "VarUI1FromCy"},
    {135, "VarUI1FromDate"},
    {136, "VarUI1FromStr"},
    {137, "VarUI1FromDisp"},
    {138, "VarUI1FromBool"},
    {141, "VarAdd"},
    {142, "VarAnd"},
    {143, "VarDiv"},
    {147, "VariantChangeTypeEx"},
    {148, "SafeArrayPtrOfIndex"},
    {149, "SysStringByteLen"},
    {150, "SysAllocStringByteLen"},
    {153, "VarIdiv"},
    {155, "VarMod"},
    {156, "VarMul"},
    {157, "VarOr"},
    {159, "VarSub"},
    {161, "LoadTypeLib"},
    {162, "LoadRegTypeLib"},
    {165, "LHashValOfNameSys"},
    {167, "VarXor"},
    {173, "VarNeg"},
    {174, "VarNot"},
    {176, "VarCmp"},
    {183, "LoadTypeLibEx"},
    {184, "SystemTimeToVariantTime"},
    {185, "VariantTimeToSystemTime"},
    {186, "UnRegisterTypeLib"},
    {190, "VarDecFromUI1"},
    {191, "VarDecFromI2"},
    {192, "VarDecFromI4"},
    {193, "VarDecFromR4"},
    {194, "VarDecFromR8"},
    {195, "VarDecFromDate"},
    {196, "VarDecFromCy"},
    {197, "VarDecFromStr"},
    {198, "VarDecFromDisp"},
    {205, "VarI2FromI1"},
    {207, "VarI2FromUI4"},
    {208, "VarI2FromDec"},
    {209, "VarI4FromI1"},
    {210, "VarI4FromUI2"},
    {212, "VarI4FromDec"},
    {213, "VarR4FromI1"},
    {214, "VarR4FromUI2"},
    {215, "VarR4FromUI4"},
    {216, "VarR4FromDec"},
    {217, "VarR8FromI1"},
    {218, "VarR8FromUI2"},
    {219, "VarR8FromUI4"},
    {220, "VarR8FromDec"},
    {221, "VarDateFromI1"},
    {222, "VarDateFromUI2"},
    {223, "VarDateFromUI4"},
    {224, "VarDateFromDec"},
    {225, "VarCyFromI1"},
    {226, "VarCyFromUI2"},
    {227, "VarCyFromUI4"},
    {228, "VarCyFromDec"},
    {229, "VarBstrFromI1"},
    {230, "VarBstrFromUI2"},
    {231, "VarBstrFromUI4"},
    {232, "VarBstrFromDec"},
    {233, "VarBoolFromI1"},
    {234, "VarBoolFromUI2"},
    {235, "VarBoolFromUI4"},
    {236, "VarBoolFromDec"},
    {238, "VarUI1FromUI2"},
    {239, "VarUI1FromUI4"},
    {240, "VarUI1FromDec"},
    {241, "VarDecFromI1"},
    {242, "VarDecFromUI2"},
    {243, "VarDecFromUI4"},
    {245, "VarI1FromI2"},
    {246, "VarI1FromI4"},
    {247, "VarI1FromR4"},
    {248, "VarI1FromR8"},
    {249, "VarI1FromDate"},
    {250, "VarI1FromCy"},
    {251, "VarI1FromStr"},
    {252, "VarI1FromDisp"},
    {253, "VarI1FromBool"},
    {254, "VarI1FromUI2"},
    {255, "VarI1FromUI4"},
    {256, "VarI1FromDec"},
    {257, "VarUI2FromUI1"},
    {259, "VarUI2FromI4"},
    {260, "VarUI2FromR4"},
    {261, "VarUI2FromR8"},
    {262, "VarUI2FromDate"},
    {263, "VarUI2FromCy"},
    {264, "VarUI2FromStr"},
    {265, "VarUI2FromDisp"},
    {266, "VarUI2FromBool"},
    {267, "VarUI2FromI1"},
    {268, "VarUI2FromUI4"},
    {269, "VarUI2FromDec"},
    {270, "VarUI4FromUI1"},
    {271, "VarUI4FromI2"},
    {273, "VarUI4FromR4"},
    {274, "VarUI4FromR8"},
    {275, "VarUI4FromDate"},
    {276, "VarUI4FromCy"},
    {277, "VarUI4FromStr"},
    {278, "VarUI4FromDisp"},
    {279, "VarUI4FromBool"},
    {280, "VarUI4FromI1"},
    {281, "VarUI4FromUI2"},
    {282, "VarUI4FromDec"},
    {333, "VarI8FromUI1"},
    {334, "VarI8FromI2"},
    {335, "VarI8FromR4"},
    {336, "VarI8FromR8"},
    {337, "VarI8FromCy"},
    {338, "VarI8FromDate"},
    {339, "VarI8FromStr"},
    {340, "VarI8FromDisp"},
    {341, "VarI8FromBool"},
    {342, "VarI8FromI1"},
    {343, "VarI8FromUI2"},
    {344, "VarI8FromUI4"},
    {345, "VarI8FromDec"},
    {346, "VarI2FromI8"},
    {347, "VarI2FromUI8"},
    {348, "VarI4FromI8"},
    {349, "VarI4FromUI8"},
    {360, "VarR4FromI8"},
    {361, "VarR4FromUI8"},
    {362, "VarR8FromI8"},
    {363, "VarR8FromUI8"},
    {364, "VarDateFromI8"},
    {365, "VarDateFromUI8"},
    {366, "VarCyFromI8"},
    {367, "VarCyFromUI8"},
    {368, "VarBstrFromI8"},
    {369, "VarBstrFromUI8"},
    {370, "VarBoolFromI8"},
    {371, "VarBoolFromUI8"},
    {372, "VarUI1FromI8"},
    {373, "VarUI1FromUI8"},
    {374, "VarDecFromI8"},
    {375, "VarDecFromUI8"},
    {376, "VarI1FromI8"},
    {377, "VarI1FromUI8"},
    {411, "SafeArrayCreateVector"},
    {413, "VectorFromBstr"},
    {414, "BstrFromVector"},
    {420, "OleCreateFontIndirect"},
    {425, "VarUI4FromI8"},
    {426, "VarUI4FromUI8"},
    {429, "VarUI8FromUI1"},
    {430, "VarUI8FromI2"},
    {431, "VarUI8FromR4"},
    {432, "VarUI8FromR8"},
    {433, "VarUI8FromCy"},
    {434, "VarUI8FromDate"},
    {435, "VarUI8FromStr"},
    {436, "VarUI8FromDisp"},
    {437, "VarUI8FromBool"},
    {438, "VarUI8FromI1"},
    {439, "VarUI8FromUI2"},
    {440, "VarUI8FromUI4"},
    {441, "VarUI8FromDec"},
};

void oleaut32_init(void) {
    Module* m = module_find("oleaut32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < ARRAY_SIZE(g_oleaut_exports); i++)
        installed += module_set_export_fn(m, g_oleaut_exports[i].name,
                                          g_oleaut_exports[i].fn);
    if (module_add_export(m, "SysReAllocString", (void*)(uptr)&SysReAllocString))
        installed++;
    module_install_ordinals(m, g_oleaut_ordinals, (u32)ARRAY_SIZE(g_oleaut_ordinals));
    LOG_DEBUG("oleaut32: installed %u BSTR/VARIANT exports", installed);
}
