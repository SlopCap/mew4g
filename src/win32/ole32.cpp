#include "win32/ole32.h"
#include "win32/win32.h"
#include "core/fp_state.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/sync.h"
#include "module/module.h"
#include "pe/loader.h"
#include "bridge/gamepad.h"
#include "win32/dinput8.h"
#include "win32/mmdevice.h"
#include "win32/xact.h"
#include "win32/xaudio.h"

#include "win32/advapi_crypto.h"
#include <malloc.h>

constexpr i32 S_OK_ = 0;
constexpr i32 S_FALSE_ = 1;
constexpr i32 E_INVALIDARG_ = (i32)0x80070057u;
constexpr i32 E_NOTIMPL_ = (i32)0x80004001u;
constexpr i32 E_NOINTERFACE_ = (i32)0x80004002u;
constexpr i32 E_OUTOFMEMORY_ = (i32)0x8007000eu;
constexpr i32 E_FAIL_ = (i32)0x80004005u;
constexpr i32 CO_E_CLASSSTRING_ = (i32)0x800401f3u;

extern "C" void* MEW4GAPI CoTaskMemAlloc(u32 size);
extern "C" void MEW4GAPI CoTaskMemFree(void* ptr);
extern "C" u32 MEW4GAPI GlobalFree(void* mem);
extern "C" void* MEW4GAPI GlobalLock(void* mem);
extern "C" BOOL MEW4GAPI GlobalUnlock(void* mem);
extern "C" BOOL MEW4GAPI DeleteObject(u32 obj);
extern "C" BOOL MEW4GAPI DeleteFileW(const u16* name);
extern "C" i32 MEW4GAPI StringFromGUID2(const GUID* guid, u16* out, i32 cap);
extern "C" i32 MEW4GAPI CoInitialize(void* reserved);
extern "C" i32 MEW4GAPI CoCreateInstance(const GUID*, void*, u32, const GUID*, void**);
extern "C" i32 MEW4GAPI RegOpenKeyExA(u32, const char*, u32, u32, u32*);
extern "C" i32 MEW4GAPI RegQueryValueExA(u32, const char*, u32*, u32*, u8*, u32*);
extern "C" i32 MEW4GAPI RegCloseKey(u32);
extern "C" void MEW4GAPI CoUninitialize(void);
extern "C" i32 MEW4GAPI VariantCopy(void* dst, const void* src);
extern "C" i32 MEW4GAPI VariantClear(void* var);
extern "C" u16* MEW4GAPI SysAllocString(const u16* src);
extern "C" void MEW4GAPI GetSystemTimeAsFileTime(FILETIME* ft);
extern "C" BOOL MEW4GAPI FileTimeToDosDateTime(const FILETIME* ft, u16* date, u16* time);

struct MULTI_QI {
    const GUID* pIID;
    void* pItf;
    i32 hr;
};
constexpr i32 CLASS_E_NOAGGREGATION_ = (i32)0x80040110u;

#ifndef MEW4G_NO_DSOAL
extern "C" i32 MEW4GAPI DSOAL_DllGetClassObject(const GUID*, const GUID*, void**);
static const GUID CLSID_DirectSound8 = {0x3901cc3f, 0x84b5, 0x4fa4,
                                        {0xba, 0x35, 0xaa, 0x81, 0x72, 0xb8, 0xa0, 0x9b}};
static const GUID IID_IClassFactory_ = {0x00000001, 0x0000, 0x0000,
                                       {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
#endif

static const GUID CLSID_XACTEngine32 = {0xd3332f02, 0x3dd0, 0x4de9,
                                        {0x9a, 0xec, 0x20, 0xd8, 0x5c, 0x41, 0x11, 0xb6}};
static const GUID IID_ClassFactory = {0x00000001, 0x0000, 0x0000,
                                    {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

static const GUID CLSID_DirectInput8 = {0x25E609E4, 0xB259, 0x11CF,
                                        {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};

static int hex_digit(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// Accepts exactly the canonical 8-4-4-4-12 form, with or without braces;
// anything shorter, longer or followed by extra text is invalid.
static bool parse_guid_ascii(const char* s, GUID* g) {
    while (*s == ' ')
        s++;
    bool braced = (*s == '{');
    if (braced)
        s++;
    u8 raw[16];
    usize pos = 0;
    static const u8 groups[5] = {8, 4, 4, 4, 12};
    for (usize gi = 0; gi < 5; gi++) {
        if (gi && *s++ != '-')
            return false;
        for (u8 i = 0; i < groups[gi]; i += 2) {
            int hi = hex_digit(s[0]);
            int lo = hex_digit(s[1]);
            if (hi < 0 || lo < 0)
                return false;
            raw[pos++] = (u8)((hi << 4) | lo);
            s += 2;
        }
    }
    // Braces must pair: `{...}` or the bare form, never one of each.
    if (braced) {
        if (*s != '}')
            return false;
        s++;
    } else if (*s == '}') {
        return false;
    }
    while (*s == ' ')
        s++;
    if (*s)
        return false;
    g->Data1 = ((u32)raw[0] << 24) | ((u32)raw[1] << 16) | ((u32)raw[2] << 8) | raw[3];
    g->Data2 = (u16)((raw[4] << 8) | raw[5]);
    g->Data3 = (u16)((raw[6] << 8) | raw[7]);
    for (usize i = 0; i < 8; i++)
        g->Data4[i] = raw[8 + i];
    return true;
}

i32 MEW4GAPI CoInitializeSecurity(void* sec_desc, i32 auth_services, void* auth_info,
                                u32 auth_info_len, u32 auth_level, u32 imp_level,
                                void* auth_list, u32 capabilities, void* reserved) {
    (void)sec_desc; (void)auth_services; (void)auth_info; (void)auth_info_len;
    (void)auth_level; (void)imp_level; (void)auth_list; (void)capabilities; (void)reserved;
    return S_OK_;
}

u32 MEW4GAPI CoAddRefServerProcess(void) {
    return 1;
}

u32 MEW4GAPI CoReleaseServerProcess(void) {
    return 0;
}

void MEW4GAPI CoFreeUnusedLibraries(void) {
}

i32 MEW4GAPI CoCreateInstanceEx(const GUID* clsid, void* outer, u32 clsctx,
                              void* server_info, u32 count, MULTI_QI* results) {
    if (!clsid || !results || count == 0)
        return E_INVALIDARG_;
    for (u32 i = 0; i < count; i++) {
        results[i].pItf = nullptr;
        results[i].hr = E_NOINTERFACE_;
    }
    if (server_info) {
        for (u32 i = 0; i < count; i++) results[i].hr = E_NOTIMPL_;
        return E_NOTIMPL_;
    }
    // Build one object and query every requested interface on it, preserving
    // shared COM identity and independent ANSI/Unicode interface views.
    void* obj = nullptr;
    const GUID iid_unknown = {0, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
    i32 hr = CoCreateInstance(clsid, outer, clsctx, &iid_unknown, &obj);
    if (hr != S_OK_) {
        for (u32 i = 0; i < count; i++) results[i].hr = hr;
        return hr;
    }
    struct UnknownVtbl {
        i32(MEW4GAPI* QueryInterface)(void*, const GUID*, void**);
        u32(MEW4GAPI* AddRef)(void*);
        u32(MEW4GAPI* Release)(void*);
    };
    const UnknownVtbl* vtbl = *(const UnknownVtbl**)obj;
    u32 successes = 0;
    for (u32 i = 0; i < count; i++) {
        if (!results[i].pIID) results[i].hr = E_INVALIDARG_;
        else { GuestCallFp fp; results[i].hr = vtbl->QueryInterface(obj, results[i].pIID, &results[i].pItf); }
        if (results[i].hr == S_OK_)
            successes++;
    }
    { GuestCallFp fp; vtbl->Release(obj); }
    return successes == count ? S_OK_ : successes ? (i32)0x00080012u : E_NOINTERFACE_;
}

i32 MEW4GAPI CoSuspendClassObjects(void) {
    return S_OK_;
}

i32 MEW4GAPI CoResumeClassObjects(void) {
    return S_OK_;
}

i32 MEW4GAPI CoLockObjectExternal(void* unknown, BOOL lock, BOOL last_unlock) {
    (void)lock; (void)last_unlock;
    return unknown ? S_OK_ : E_INVALIDARG_;
}

i32 MEW4GAPI CoSetProxyBlanket(void* proxy, u32 authn_svc, u32 authz_svc,
                             u16* server_princ, u32 authn_level, u32 imp_level,
                             void* auth_info, u32 capabilities) {
    (void)proxy; (void)authn_svc; (void)authz_svc; (void)server_princ;
    (void)authn_level; (void)imp_level; (void)auth_info; (void)capabilities;
    return S_OK_;
}

i32 MEW4GAPI CoCreateFreeThreadedMarshaler(void* outer, void** marshaler) {
    (void)outer;
    if (marshaler)
        *marshaler = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI CoFileTimeNow(FILETIME* ft) {
    if (!ft)
        return E_INVALIDARG_;
    GetSystemTimeAsFileTime(ft);
    return S_OK_;
}

BOOL MEW4GAPI CoFileTimeToDosDateTime(const FILETIME* ft, u16* dos_date, u16* dos_time) {
    return FileTimeToDosDateTime(ft, dos_date, dos_time);
}

// These are also called from C code (the vendored dsoal sources), so they need
// C linkage to match the names in the Windows headers.
extern "C" i32 MEW4GAPI StringFromCLSID(const GUID* clsid, u16** out) {
    if (!clsid || !out)
        return E_INVALIDARG_;
    *out = nullptr;
    u16* buf = (u16*)CoTaskMemAlloc(64 * 2);
    if (!buf)
        return E_OUTOFMEMORY_;
    if (StringFromGUID2(clsid, buf, 64) <= 0) {
        CoTaskMemFree(buf);
        return E_INVALIDARG_;
    }
    *out = buf;
    return S_OK_;
}

i32 MEW4GAPI StringFromIID(const GUID* iid, u16** out) {
    return StringFromCLSID(iid, out);
}

BOOL MEW4GAPI IsEqualGUID(const GUID* a, const GUID* b) {
    return a && b && memcmp(a, b, sizeof(GUID)) == 0 ? TRUE_ : FALSE_;
}

i32 MEW4GAPI CLSIDFromProgID(const u16* progid, GUID* clsid) {
    (void)progid;
    (void)clsid;
    return E_NOTIMPL_;
}

i32 MEW4GAPI ProgIDFromCLSID(const GUID* clsid, u16** progid) {
    (void)clsid;
    if (progid)
        *progid = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI OleInitialize(void* reserved) {
    return CoInitialize(reserved);
}

void MEW4GAPI OleUninitialize(void) {
    CoUninitialize();
}

i32 MEW4GAPI OleGetClipboard(void** data) {
    if (data)
        *data = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI OleSetClipboard(void* data) {
    (void)data;
    return E_NOTIMPL_;
}

i32 MEW4GAPI OleIsCurrentClipboard(void* data) {
    (void)data;
    return S_FALSE_;
}

i32 MEW4GAPI OleFlushClipboard(void) {
    return S_OK_;
}

i32 MEW4GAPI OleDraw(void* unknown, u32 aspect, u32 hdc, const RECT* rect) {
    (void)unknown; (void)aspect; (void)hdc; (void)rect;
    return E_NOTIMPL_;
}

i32 MEW4GAPI OleRun(void* unknown) {
    (void)unknown;
    return E_NOTIMPL_;
}

i32 MEW4GAPI OleSetMenuDescriptor(void* desc, u32 frame, u32 active, void* frame_hook,
                                void* active_hook) {
    (void)desc; (void)frame; (void)active; (void)frame_hook; (void)active_hook;
    return E_NOTIMPL_;
}

i32 MEW4GAPI OleSetContainedObject(void* unknown, BOOL contained) {
    // Nothing in the runtime hosts embeddable objects, so there is no state
    // to update; report success like the real implementation does.
    (void)unknown; (void)contained;
    return S_OK_;
}

i32 MEW4GAPI RegisterDragDrop(u32 hwnd, void* drop_target) {
    (void)hwnd; (void)drop_target;
    return E_NOTIMPL_;
}

i32 MEW4GAPI RevokeDragDrop(u32 hwnd) {
    (void)hwnd;
    return E_NOTIMPL_;
}

i32 MEW4GAPI DoDragDrop(void* data, void* drop_source, u32 effects, u32* effect) {
    (void)data; (void)drop_source;
    if (effect)
        *effect = 0;
    return E_NOTIMPL_;
}

void MEW4GAPI ReleaseStgMedium(void* medium) {
    if (!medium) return;
    struct StorageMedium { u32 tymed; u32 value; void* release; };
    StorageMedium* m = (StorageMedium*)medium;
    if (m->release) {
        // pUnkForRelease owns the medium's data: releasing the object is the
        // whole cleanup, and the type-specific pointer must not also be freed.
        void* obj = m->release;
        m->release = nullptr;
        GuestCallFp fp;
        ((u32(MEW4GAPI*)(void*))(*(void***)obj)[2])(obj);
        m->tymed = 0;
        m->value = 0;
        return;
    }
    switch (m->tymed) {
    case 1: if (!m->release) GlobalFree((void*)(uptr)m->value); break;
    case 2: // TYMED_FILE
        if (m->value) DeleteFileW((const u16*)(uptr)m->value);
        CoTaskMemFree((void*)(uptr)m->value);
        break;
    case 4: case 8: { // IStream / IStorage
        void* obj = (void*)(uptr)m->value;
        if (obj) {
            GuestCallFp fp;
            ((u32(MEW4GAPI*)(void*))(*(void***)obj)[2])(obj);
        }
        break;
    }
    case 16: if (!m->release) DeleteObject(m->value); break;
    case 32: { // TYMED_MFPICT: delete the metafile and free its container
        if (m->release) break;
        struct MetaFilePict { i32 mapping, x, y; u32 metafile; };
        void* handle = (void*)(uptr)m->value;
        MetaFilePict* pict = (MetaFilePict*)GlobalLock(handle);
        if (pict) { DeleteObject(pict->metafile); GlobalUnlock(handle); }
        GlobalFree((void*)(uptr)m->value);
        break;
    }
    case 64: DeleteObject(m->value); break;
    default: break;
    }
    // The medium is released; Windows leaves no live pointers behind.
    m->tymed = 0;
    m->value = 0;
}

BOOL MEW4GAPI IsAccelerator(void* accel, i32 count, MSG* msg, u16* cmd) {
    (void)accel; (void)count; (void)msg;
    if (cmd)
        *cmd = 0;
    return FALSE_;
}

i32 MEW4GAPI CreateStreamOnHGlobal(void* hglobal, BOOL delete_on_release, void** stream) {
    (void)hglobal; (void)delete_on_release;
    if (stream)
        *stream = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI CreateItemMoniker(const u16* delim, const u16* item, void** moniker) {
    (void)delim; (void)item;
    if (moniker)
        *moniker = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI GetRunningObjectTable(u32 reserved, void** rot) {
    (void)reserved;
    if (rot)
        *rot = nullptr;
    return E_NOTIMPL_;
}

// PROPVARIANT's destination is uninitialized, unlike VariantCopy's. Only
// supported types may be copied or cleared: treating an unknown owning type
// as a scalar would silently leak or double-free its payload.
static bool propvariant_supported(u16 vt) {
    if (vt & 0x4000) {
        u16 base = (u16)(vt & ~0x4000);
        return !(vt & 0x9000) && (base == 12 || propvariant_supported(base));
    }
    if (vt & 0x2000) {
        u16 base = (u16)(vt & ~0x2000);
        return !(vt & 0xd000) && (base == 12 || propvariant_supported(base));
    }
    switch (vt) {
    case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 7:
    case 8: case 9: case 10: case 11: case 13: case 14: case 16: case 17:
    case 18: case 19: case 20: case 21: case 22: case 23: case 30: case 31:
    case 64: case 66: case 67: case 68: case 69: case 72: return true;
    default: return false;
    }
}

extern "C" i32 MEW4GAPI PropVariantCopy(void* dest, const void* src) {
    if (!dest || !src) return E_INVALIDARG_;
    if (dest == src) return S_OK_;
    u16 vt = *(const u16*)src;
    if (!propvariant_supported(vt)) return (i32)0x80030057u; // STG_E_INVALIDPARAMETER
    u32 tmp[4] = {};
    if (vt == 30 || vt == 31 || vt == 72) {
        const void* data = *(void* const*)((const u8*)src + 8);
        usize bytes = 0;
        if (data) {
            if (vt == 30) bytes = strlen((const char*)data) + 1;
            else if (vt == 31) {
                usize chars = (usize)string_len_w((const u16*)data);
                if (chars > ((usize)-1 / 2) - 1) return (i32)0x8007000eu;
                bytes = (chars + 1) * 2;
            } else bytes = sizeof(GUID);
        }
        memcpy(tmp, src, sizeof(tmp));
        void* copy = bytes ? CoTaskMemAlloc((u32)bytes) : nullptr;
        if (bytes && !copy) return (i32)0x8007000eu;
        if (copy) memcpy(copy, data, bytes);
        *(void**)((u8*)tmp + 8) = copy;
    } else if (vt >= 66 && vt <= 69) {
        memcpy(tmp, src, sizeof(tmp));
        void* obj = *(void**)((u8*)tmp + 8);
        if (obj) {
            GuestCallFp fp;
            ((u32(MEW4GAPI*)(void*))(*(void***)obj)[1])(obj);
        }
    } else {
        i32 hr = VariantCopy(tmp, src);
        if (hr < 0) return hr;
    }
    memcpy(dest, tmp, sizeof(tmp));
    return S_OK_;
}

extern "C" i32 MEW4GAPI PropVariantClear(void* var) {
    if (!var) return S_OK_;
    u16 vt = *(u16*)var;
    if (!propvariant_supported(vt)) return (i32)0x80030057u;
    if (vt == 72) {
        CoTaskMemFree(*(void**)((u8*)var + 8));
        memset(var, 0, 16);
        return S_OK_;
    }
    if (vt >= 66 && vt <= 69) {
        void* obj = *(void**)((u8*)var + 8);
        if (obj) {
            GuestCallFp fp;
            ((u32(MEW4GAPI*)(void*))(*(void***)obj)[2])(obj);
        }
        memset(var, 0, 16);
        return S_OK_;
    }
    return VariantClear(var);
}

i32 MEW4GAPI FreePropVariantArray(u32 count, void* vars) {
    if (count && !vars) return E_INVALIDARG_;
    for (u32 i = 0; i < count; i++) {
        i32 hr = PropVariantClear((u8*)vars + (usize)i * 16);
        if (hr < 0) return hr;
    }
    return S_OK_;
}

i32 MEW4GAPI CoRegisterClassObject(const GUID* clsid, void* unknown, u32 clsctx,
                                 u32 flags, u32* cookie) {
    (void)clsid; (void)unknown; (void)clsctx; (void)flags;
    if (cookie)
        *cookie = 0;
    return E_NOTIMPL_;
}

i32 MEW4GAPI CoRevokeClassObject(u32 cookie) {
    (void)cookie;
    return E_NOTIMPL_;
}

i32 MEW4GAPI MkParseDisplayName(void* bind_ctx, const u16* name, u32* eaten,
                              void** moniker) {
    (void)bind_ctx; (void)name;
    if (eaten)
        *eaten = 0;
    if (moniker)
        *moniker = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI CreateBindCtx(u32 reserved, void** ctx) {
    (void)reserved;
    if (ctx)
        *ctx = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI OleRegGetUserType(const GUID* clsid, u32 form, u16** user_type) {
    (void)clsid; (void)form;
    if (user_type)
        *user_type = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI CreateOleAdviseHolder(void** holder) {
    if (holder)
        *holder = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI CoMarshalInterThreadInterfaceInStream(const GUID* iid, void* unknown,
                                                 void** stream) {
    (void)iid; (void)unknown;
    if (stream)
        *stream = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI CoGetInterfaceAndReleaseStream(void* stream, const GUID* iid, void** out) {
    (void)stream; (void)iid;
    if (out)
        *out = nullptr;
    return E_NOTIMPL_;
}

i32 MEW4GAPI OleLockRunning(void* unknown, BOOL lock, BOOL last_unlock) {
    (void)unknown; (void)lock; (void)last_unlock;
    return S_OK_;
}

static mew4g_once_t g_com_tls_once = MEW4G_ONCE_INIT;
static mew4g_tls_key g_com_tls = MEW4G_TLS_KEY_INVALID;
static void init_com_tls() { mew4g_tls_create(&g_com_tls, nullptr); }

extern "C" {

i32 MEW4GAPI CoInitializeEx(void* reserved, u32 coinit) {
    if (reserved || (coinit & ~0x0eu)) return E_INVALIDARG_;
    if (mew4g_once(&g_com_tls_once, init_com_tls) || g_com_tls == MEW4G_TLS_KEY_INVALID)
        return (i32)0x8007000eu;
    uptr state = (uptr)mew4g_tls_get(g_com_tls);
    u32 model = (coinit & 2) ? 1 : 0;
    if (state && (state & 1) != model) return (i32)0x80010106u; // RPC_E_CHANGED_MODE
    if (state > (uptr)-3) return (i32)0x8000ffffu;
    if (mew4g_tls_set(g_com_tls, (void*)(state ? state + 2 : 2 + model)))
        return (i32)0x8007000eu;
    return state ? 1 : S_OK_;
}

i32 MEW4GAPI CoInitialize(void* reserved) {
    return CoInitializeEx(reserved, 2);
}

void MEW4GAPI CoUninitialize(void) {
    if (g_com_tls == MEW4G_TLS_KEY_INVALID) return;
    uptr state = (uptr)mew4g_tls_get(g_com_tls);
    if (state) mew4g_tls_set(g_com_tls, (void*)(state >= 4 ? state - 2 : 0));
}

void* MEW4GAPI CoTaskMemAlloc(u32 size) {
    return malloc(size ? size : 1);
}

void MEW4GAPI CoTaskMemFree(void* ptr) {
    free(ptr);
}

void* MEW4GAPI CoTaskMemRealloc(void* ptr, u32 size) {
    if (size == 0 && ptr) {
        free(ptr);
        return nullptr;
    }
    return realloc(ptr, size ? size : 1);
}

// IMalloc singleton. The task allocator is plain host malloc, so the vtable
// only needs to expose the same operations to the guest.
struct OleMallocVtbl {
    void* QueryInterface;
    void* AddRef;
    void* Release;
    void* Alloc;
    void* Realloc;
    void* Free;
    void* GetSize;
    void* DidAlloc;
    void* HeapMinimize;
};

static u32 MEW4GAPI ole_malloc_qi(void* self, const GUID* iid, void** out) {
    static const GUID unknown = {0, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
    static const GUID malloc_iid = {2, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
    if (!out) return (u32)0x80004003u; // E_POINTER
    *out = nullptr;
    if (iid && (!memcmp(iid, &unknown, sizeof(GUID)) ||
                !memcmp(iid, &malloc_iid, sizeof(GUID)))) {
        *out = self;
        return S_OK_;
    }
    return E_NOINTERFACE_;
}
static u32 MEW4GAPI ole_malloc_addref(void* self) {
    (void)self;
    return 2;
}
static u32 MEW4GAPI ole_malloc_release(void* self) {
    (void)self;
    return 1;
}
static void* MEW4GAPI ole_malloc_alloc(void* self, u32 size) {
    (void)self;
    return malloc(size ? size : 1);
}
static void* MEW4GAPI ole_malloc_realloc(void* self, void* ptr, u32 size) {
    (void)self;
    if (size == 0 && ptr) {
        free(ptr);
        return nullptr;
    }
    return realloc(ptr, size ? size : 1);
}
static void MEW4GAPI ole_malloc_free(void* self, void* ptr) {
    (void)self;
    free(ptr);
}
static u32 MEW4GAPI ole_malloc_size(void* self, void* ptr) {
    (void)self;
    if (!ptr)
        return (u32)-1;
    return (u32)malloc_usable_size(ptr);
}
static i32 MEW4GAPI ole_malloc_didalloc(void* self, void* ptr) {
    (void)self;
    return ptr ? 1 : -1;
}
static void MEW4GAPI ole_malloc_minimize(void* self) {
    (void)self;
}

static const OleMallocVtbl g_ole_malloc_vtbl = {
    (void*)&ole_malloc_qi,       (void*)&ole_malloc_addref,
    (void*)&ole_malloc_release,  (void*)&ole_malloc_alloc,
    (void*)&ole_malloc_realloc,  (void*)&ole_malloc_free,
    (void*)&ole_malloc_size,     (void*)&ole_malloc_didalloc,
    (void*)&ole_malloc_minimize,
};

struct OleMallocObj {
    const OleMallocVtbl* lpVtbl;
};

static OleMallocObj g_ole_malloc = {&g_ole_malloc_vtbl};

i32 MEW4GAPI CoGetMalloc(u32 context, void** out) {
    (void)context;
    if (!out)
        return E_INVALIDARG_;
    *out = &g_ole_malloc;
    return S_OK_;
}

i32 MEW4GAPI CoCreateGuid(GUID* guid) {
    if (!guid)
        return E_INVALIDARG_;
    if (!crypto_random_bytes(guid, sizeof(*guid))) {
        memset(guid, 0, sizeof(*guid));
        guid->Data4[0] = 0x40;
    }
    guid->Data3 = (u16)((guid->Data3 & 0x0fff) | 0x4000);
    guid->Data4[0] = (u8)((guid->Data4[0] & 0x3f) | 0x80);
    return S_OK_;
}

i32 MEW4GAPI StringFromGUID2(const GUID* guid, u16* out, i32 cap) {
    if (!guid || !out)
        return 0;
    char tmp[64];
    snprintf(tmp, sizeof(tmp),
             "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", guid->Data1,
             guid->Data2, guid->Data3, guid->Data4[0], guid->Data4[1], guid->Data4[2],
             guid->Data4[3], guid->Data4[4], guid->Data4[5], guid->Data4[6],
             guid->Data4[7]);
    i32 need = utf8_to_utf16(tmp, -1, nullptr, 0) + 1;
    if (cap < need)
        return 0;
    utf8_to_utf16(tmp, -1, out, cap);
    return need;
}

// Returns S_OK, 1 (bad class string) or a negative E_INVALIDARG for a NULL
// destination; CLSIDFromString and IIDFromString report the parse failure
// differently, as the Windows APIs do.
static i32 parse_guid_string(const u16* str, GUID* guid) {
    if (!guid)
        return E_INVALIDARG_;
    if (!str) {
        memset(guid, 0, sizeof(*guid));
        return S_OK_;
    }
    char ascii[128];
    if (utf16_to_utf8(str, -1, ascii, sizeof(ascii)) < 0 ||
        !parse_guid_ascii(ascii, guid))
        return 1;
    return S_OK_;
}

i32 MEW4GAPI CLSIDFromString(const u16* str, GUID* guid) {
    i32 r = parse_guid_string(str, guid);
    if (r == S_OK_ || r < 0)
        return r;
    return CO_E_CLASSSTRING_;
}

i32 MEW4GAPI IIDFromString(const u16* str, GUID* guid) {
    i32 r = parse_guid_string(str, guid);
    return r == S_OK_ ? S_OK_ : E_INVALIDARG_;
}

// Windows Games Explorer (gameux.dll). Just Cause 2 registers itself at
// startup and treats CoCreateInstance failure as a fatal out-of-memory error.
// Provide an inert IGameExplorer object instead.
static const GUID CLSID_GameExplorer = {0x9A5EA990, 0x3034, 0x4D6F,
                                        {0x91, 0x28, 0x01, 0xF3, 0xC6, 0x10, 0x22, 0xBC}};
static const GUID IID_IGameExplorer = {0xE7B2FB72, 0xD728, 0x49B3,
                                       {0xA5, 0xF2, 0x18, 0xEB, 0xF5, 0xF1, 0x34, 0x9E}};
static const GUID IID_IUnknown_ = {0x00000000, 0x0000, 0x0000,
                                   {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

struct GameExplorerVtbl {
    i32(MEW4GAPI* QueryInterface)(void*, const GUID*, void**);
    u32(MEW4GAPI* AddRef)(void*);
    u32(MEW4GAPI* Release)(void*);
    i32(MEW4GAPI* AddGame)(void*, const u16*, GUID*, GUID*, u32);
    i32(MEW4GAPI* RemoveGame)(void*, const GUID*);
    i32(MEW4GAPI* UpdateGame)(void*, const GUID*, u32);
    i32(MEW4GAPI* VerifyAccess)(void*, const u16*, u32*);
};

struct GameExplorerObj {
    const GameExplorerVtbl* vtbl;
};

i32 MEW4GAPI ge_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out)
        return E_INVALIDARG_;
    if (iid && (memcmp(iid, &IID_IUnknown_, sizeof(GUID)) == 0 ||
                memcmp(iid, &IID_IGameExplorer, sizeof(GUID)) == 0)) {
        *out = self;
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

u32 MEW4GAPI ge_AddRef(void* self) {
    (void)self;
    return 2;
}

u32 MEW4GAPI ge_Release(void* self) {
    (void)self;
    return 1;
}

i32 MEW4GAPI ge_AddGame(void* self, const u16* path, GUID* instance,
                        GUID* interface_guid, u32 flags) {
    (void)self; (void)path; (void)flags;
    if (instance) {
        crypto_random_bytes(instance, sizeof(*instance));
        instance->Data3 = (u16)((instance->Data3 & 0x0fff) | 0x4000);
        instance->Data4[0] = (u8)((instance->Data4[0] & 0x3f) | 0x80);
    }
    if (interface_guid) {
        crypto_random_bytes(interface_guid, sizeof(*interface_guid));
        interface_guid->Data3 = (u16)((interface_guid->Data3 & 0x0fff) | 0x4000);
        interface_guid->Data4[0] = (u8)((interface_guid->Data4[0] & 0x3f) | 0x80);
    }
    return S_OK_;
}

i32 MEW4GAPI ge_RemoveGame(void* self, const GUID* instance) {
    (void)self; (void)instance;
    return S_OK_;
}

i32 MEW4GAPI ge_UpdateGame(void* self, const GUID* instance, u32 flags) {
    (void)self; (void)instance; (void)flags;
    return S_OK_;
}

i32 MEW4GAPI ge_VerifyAccess(void* self, const u16* path, u32* has_access) {
    (void)self; (void)path;
    if (has_access)
        *has_access = 1;
    return S_OK_;
}

static const GameExplorerVtbl g_game_explorer_vtbl = {
    &ge_QueryInterface, &ge_AddRef, &ge_Release,
    &ge_AddGame, &ge_RemoveGame, &ge_UpdateGame, &ge_VerifyAccess,
};
static GameExplorerObj g_game_explorer = {&g_game_explorer_vtbl};

// Minimal WMI (wbemcli) provider supporting Win32_PNPEntity enumeration.
// Games using the DirectX SDK IsXInputDevice() pattern query Win32_PNPEntity
// for DeviceIDs containing "IG_" and match their VID/PID against DirectInput's
// guidProduct.Data1 so XInput controllers take the XInput path instead of
// DirectInput.
static const GUID CLSID_WbemLocator = {0x4590F811, 0x1D3A, 0x11D0,
                                       {0x89, 0x1F, 0x00, 0xAA, 0x00, 0x4B, 0x2E, 0x24}};
static const GUID IID_IWbemLocator = {0xDC12A687, 0x737F, 0x11CF,
                                      {0x88, 0x4D, 0x00, 0xAA, 0x00, 0x4B, 0x2E, 0x24}};
static const GUID IID_IWbemServices = {0x9556DC99, 0x828C, 0x11CF,
                                       {0xA3, 0x7E, 0x00, 0xAA, 0x00, 0x32, 0x40, 0xC7}};
static const GUID IID_IEnumWbemClassObject = {0x027947E1, 0xD731, 0x11CE,
                                              {0xA3, 0x57, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01}};
static const GUID IID_IWbemClassObject = {0xDC12A681, 0x737F, 0x11CF,
                                          {0x88, 0x4D, 0x00, 0xAA, 0x00, 0x4B, 0x2E, 0x24}};

constexpr i32 WBEM_E_NOT_FOUND_ = (i32)0x80041002u;

static bool wmi_wstr_ieq_ascii(const u16* w, const char* ascii) {
    if (!w || !ascii)
        return false;
    while (*w && *ascii) {
        u16 c = *w++;
        u8 a = (u8)*ascii++;
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
        if (c != a)
            return false;
    }
    return *w == 0 && *ascii == 0;
}

static bool wmi_wstr_icontains_ascii(const u16* w, const char* needle) {
    if (!w || !needle || !*needle)
        return false;
    for (const u16* p = w; *p; ++p) {
        const u16* a = p;
        const char* b = needle;
        while (*a && *b) {
            u16 ca = *a;
            u8 cb = (u8)*b;
            if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
            if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
            if (ca != cb)
                break;
            ++a;
            ++b;
        }
        if (!*b)
            return true;
    }
    return false;
}

static i32 MEW4GAPI wbem_notimpl_0(void*) { return E_NOTIMPL_; }

// --- IWbemClassObject ---
struct WbemClassObj {
    void** vtbl;
    u32 refs;
    u32 slot;
};

static u32 MEW4GAPI wbem_obj_AddRef(void* self) {
    return __atomic_add_fetch(&((WbemClassObj*)self)->refs, 1, __ATOMIC_RELAXED);
}

static u32 MEW4GAPI wbem_obj_Release(void* self) {
    WbemClassObj* o = (WbemClassObj*)self;
    u32 r = __atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL);
    if (r == 0)
        free(o);
    return r;
}

static i32 MEW4GAPI wbem_obj_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out) return E_INVALIDARG_;
    if (iid && (memcmp(iid, &IID_IUnknown_, sizeof(GUID)) == 0 ||
                memcmp(iid, &IID_IWbemClassObject, sizeof(GUID)) == 0)) {
        *out = self;
        wbem_obj_AddRef(self);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

static i32 MEW4GAPI wbem_obj_Get(void* self, const u16* name, i32 flags,
                                 void* val, i32* type, i32* flavor) {
    (void)flags;
    if (!name || !val)
        return E_INVALIDARG_;
    WbemClassObj* o = (WbemClassObj*)self;
    if (wmi_wstr_ieq_ascii(name, "DeviceID") || wmi_wstr_ieq_ascii(name, "PNPDeviceID")) {
        char ascii[64];
        snprintf(ascii, sizeof(ascii), "USB\\VID_045E&PID_028E&IG_%02u\\00000001", o->slot);
        u16 wide[64];
        utf8_to_utf16(ascii, -1, wide, (i32)ARRAY_SIZE(wide));
        u16* bstr = SysAllocString(wide);
        if (!bstr)
            return E_OUTOFMEMORY_;
        memset(val, 0, 16);
        *(u16*)val = 8; // VT_BSTR
        *(u16**)((u8*)val + 8) = bstr;
        if (type) *type = 8; // CIM_STRING
        if (flavor) *flavor = 0;
        return S_OK_;
    }
    return WBEM_E_NOT_FOUND_;
}

static void* g_wbem_obj_vtbl[26] = {
    (void*)&wbem_obj_QueryInterface,
    (void*)&wbem_obj_AddRef,
    (void*)&wbem_obj_Release,
    (void*)&wbem_notimpl_0, // GetQualifierSet
    (void*)&wbem_obj_Get,
    (void*)&wbem_notimpl_0, (void*)&wbem_notimpl_0, (void*)&wbem_notimpl_0,
    (void*)&wbem_notimpl_0, (void*)&wbem_notimpl_0, (void*)&wbem_notimpl_0,
    (void*)&wbem_notimpl_0, (void*)&wbem_notimpl_0, (void*)&wbem_notimpl_0,
    (void*)&wbem_notimpl_0, (void*)&wbem_notimpl_0, (void*)&wbem_notimpl_0,
    (void*)&wbem_notimpl_0, (void*)&wbem_notimpl_0, (void*)&wbem_notimpl_0,
    (void*)&wbem_notimpl_0, (void*)&wbem_notimpl_0, (void*)&wbem_notimpl_0,
    (void*)&wbem_notimpl_0, (void*)&wbem_notimpl_0, (void*)&wbem_notimpl_0,
};

// --- IEnumWbemClassObject ---
struct WbemEnumObj {
    void** vtbl;
    u32 refs;
    u32 count;
    u32 pos;
    u32 slots[kGamepadMaxSlots];
};

static u32 MEW4GAPI wbem_enum_AddRef(void* self) {
    return __atomic_add_fetch(&((WbemEnumObj*)self)->refs, 1, __ATOMIC_RELAXED);
}

static u32 MEW4GAPI wbem_enum_Release(void* self) {
    WbemEnumObj* e = (WbemEnumObj*)self;
    u32 r = __atomic_sub_fetch(&e->refs, 1, __ATOMIC_ACQ_REL);
    if (r == 0)
        free(e);
    return r;
}

static i32 MEW4GAPI wbem_enum_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out) return E_INVALIDARG_;
    if (iid && (memcmp(iid, &IID_IUnknown_, sizeof(GUID)) == 0 ||
                memcmp(iid, &IID_IEnumWbemClassObject, sizeof(GUID)) == 0)) {
        *out = self;
        wbem_enum_AddRef(self);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

static i32 MEW4GAPI wbem_enum_Reset(void* self) {
    ((WbemEnumObj*)self)->pos = 0;
    return S_OK_;
}

static i32 MEW4GAPI wbem_enum_Next(void* self, i32 timeout, u32 req,
                                   void** out, u32* returned) {
    (void)timeout;
    if (!returned || (req > 0 && !out))
        return E_INVALIDARG_;
    WbemEnumObj* e = (WbemEnumObj*)self;
    u32 n = 0;
    while (n < req && e->pos < e->count) {
        WbemClassObj* obj = (WbemClassObj*)calloc(1, sizeof(WbemClassObj));
        if (!obj) {
            for (u32 i = 0; i < n; ++i)
                wbem_obj_Release(out[i]);
            *returned = 0;
            return E_OUTOFMEMORY_;
        }
        obj->vtbl = g_wbem_obj_vtbl;
        obj->refs = 1;
        obj->slot = e->slots[e->pos++];
        out[n++] = obj;
    }
    *returned = n;
    return n == req ? S_OK_ : S_FALSE_;
}

static i32 MEW4GAPI wbem_enum_Skip(void* self, i32 timeout, u32 n) {
    (void)timeout;
    WbemEnumObj* e = (WbemEnumObj*)self;
    u32 rem = e->pos < e->count ? e->count - e->pos : 0;
    if (n <= rem) {
        e->pos += n;
        return S_OK_;
    }
    e->pos = e->count;
    return S_FALSE_;
}

static void* g_wbem_enum_vtbl[8] = {
    (void*)&wbem_enum_QueryInterface,
    (void*)&wbem_enum_AddRef,
    (void*)&wbem_enum_Release,
    (void*)&wbem_enum_Reset,
    (void*)&wbem_enum_Next,
    (void*)&wbem_notimpl_0, // NextAsync
    (void*)&wbem_notimpl_0, // Clone
    (void*)&wbem_enum_Skip,
};

static i32 wbem_create_pnp_enum(bool include_gamepads, void** out_enum) {
    if (!out_enum)
        return E_INVALIDARG_;
    *out_enum = nullptr;
    WbemEnumObj* e = (WbemEnumObj*)calloc(1, sizeof(WbemEnumObj));
    if (!e)
        return E_OUTOFMEMORY_;
    e->vtbl = g_wbem_enum_vtbl;
    e->refs = 1;
    if (include_gamepads) {
        for (u32 slot = 0; slot < kGamepadMaxSlots; ++slot) {
            GamepadSnapshot gp;
            if (gamepad_get_snapshot(slot, &gp))
                e->slots[e->count++] = slot;
        }
    }
    *out_enum = e;
    return S_OK_;
}

// --- IWbemServices ---
struct WbemServicesObj {
    void** vtbl;
    u32 refs;
};

static u32 MEW4GAPI wbem_svc_AddRef(void* self) {
    return __atomic_add_fetch(&((WbemServicesObj*)self)->refs, 1, __ATOMIC_RELAXED);
}

static u32 MEW4GAPI wbem_svc_Release(void* self) {
    WbemServicesObj* s = (WbemServicesObj*)self;
    u32 r = __atomic_sub_fetch(&s->refs, 1, __ATOMIC_ACQ_REL);
    if (r == 0)
        free(s);
    return r;
}

static i32 MEW4GAPI wbem_svc_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out) return E_INVALIDARG_;
    if (iid && (memcmp(iid, &IID_IUnknown_, sizeof(GUID)) == 0 ||
                memcmp(iid, &IID_IWbemServices, sizeof(GUID)) == 0)) {
        *out = self;
        wbem_svc_AddRef(self);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

static i32 MEW4GAPI wbem_svc_CreateInstanceEnum(void* self, const u16* filter, i32 flags,
                                                void* ctx, void** out_enum) {
    (void)self; (void)flags; (void)ctx;
    bool pnp = wmi_wstr_ieq_ascii(filter, "Win32_PNPEntity");
    return wbem_create_pnp_enum(pnp, out_enum);
}

static i32 MEW4GAPI wbem_svc_ExecQuery(void* self, const u16* lang, const u16* query,
                                       i32 flags, void* ctx, void** out_enum) {
    (void)self; (void)lang; (void)flags; (void)ctx;
    bool pnp = wmi_wstr_icontains_ascii(query, "Win32_PNPEntity");
    return wbem_create_pnp_enum(pnp, out_enum);
}

static void* g_wbem_svc_vtbl[26] = {
    (void*)&wbem_svc_QueryInterface,
    (void*)&wbem_svc_AddRef,
    (void*)&wbem_svc_Release,
    (void*)&wbem_notimpl_0, // OpenNamespace
    (void*)&wbem_notimpl_0, // CancelAsyncCall
    (void*)&wbem_notimpl_0, // QueryObjectSink
    (void*)&wbem_notimpl_0, // GetObject
    (void*)&wbem_notimpl_0, // GetObjectAsync
    (void*)&wbem_notimpl_0, // PutClass
    (void*)&wbem_notimpl_0, // PutClassAsync
    (void*)&wbem_notimpl_0, // DeleteClass
    (void*)&wbem_notimpl_0, // DeleteClassAsync
    (void*)&wbem_notimpl_0, // CreateClassEnum
    (void*)&wbem_notimpl_0, // CreateClassEnumAsync
    (void*)&wbem_notimpl_0, // PutInstance
    (void*)&wbem_notimpl_0, // PutInstanceAsync
    (void*)&wbem_notimpl_0, // DeleteInstance
    (void*)&wbem_notimpl_0, // DeleteInstanceAsync
    (void*)&wbem_svc_CreateInstanceEnum,
    (void*)&wbem_notimpl_0, // CreateInstanceEnumAsync
    (void*)&wbem_svc_ExecQuery,
    (void*)&wbem_notimpl_0, // ExecQueryAsync
    (void*)&wbem_notimpl_0, // ExecNotificationQuery
    (void*)&wbem_notimpl_0, // ExecNotificationQueryAsync
    (void*)&wbem_notimpl_0, // ExecMethod
    (void*)&wbem_notimpl_0, // ExecMethodAsync
};

// --- IWbemLocator ---
struct WbemLocatorObj {
    void** vtbl;
    u32 refs;
};

static u32 MEW4GAPI wbem_loc_AddRef(void* self) {
    return __atomic_add_fetch(&((WbemLocatorObj*)self)->refs, 1, __ATOMIC_RELAXED);
}

static u32 MEW4GAPI wbem_loc_Release(void* self) {
    WbemLocatorObj* l = (WbemLocatorObj*)self;
    u32 r = __atomic_sub_fetch(&l->refs, 1, __ATOMIC_ACQ_REL);
    if (r == 0)
        free(l);
    return r;
}

static i32 MEW4GAPI wbem_loc_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out) return E_INVALIDARG_;
    if (iid && (memcmp(iid, &IID_IUnknown_, sizeof(GUID)) == 0 ||
                memcmp(iid, &IID_IWbemLocator, sizeof(GUID)) == 0)) {
        *out = self;
        wbem_loc_AddRef(self);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

static i32 MEW4GAPI wbem_loc_ConnectServer(void* self, const u16* resource,
                                           const u16* user, const u16* pass,
                                           const u16* locale, i32 flags,
                                           const u16* authority, void* ctx,
                                           void** out_svc) {
    (void)self; (void)resource; (void)user; (void)pass;
    (void)locale; (void)flags; (void)authority; (void)ctx;
    if (!out_svc)
        return E_INVALIDARG_;
    WbemServicesObj* svc = (WbemServicesObj*)calloc(1, sizeof(WbemServicesObj));
    if (!svc) {
        *out_svc = nullptr;
        return E_OUTOFMEMORY_;
    }
    svc->vtbl = g_wbem_svc_vtbl;
    svc->refs = 1;
    *out_svc = svc;
    return S_OK_;
}

static void* g_wbem_loc_vtbl[4] = {
    (void*)&wbem_loc_QueryInterface,
    (void*)&wbem_loc_AddRef,
    (void*)&wbem_loc_Release,
    (void*)&wbem_loc_ConnectServer,
};

static i32 wbem_create_locator(const GUID* iid, void** out) {
    if (!out)
        return E_INVALIDARG_;
    if (iid && memcmp(iid, &IID_IWbemLocator, sizeof(GUID)) != 0 &&
        memcmp(iid, &IID_IUnknown_, sizeof(GUID)) != 0)
        return E_NOINTERFACE_;
    WbemLocatorObj* loc = (WbemLocatorObj*)calloc(1, sizeof(WbemLocatorObj));
    if (!loc)
        return E_OUTOFMEMORY_;
    loc->vtbl = g_wbem_loc_vtbl;
    loc->refs = 1;
    *out = loc;
    return S_OK_;
}

// Registry-backed in-process class factories use the guest PE loader. Keep a
// successful server loaded: callers own factory/object references and can keep
// their vtables after this function returns.
static i32 registered_class_object(const GUID* clsid, u32 clsctx, const GUID* iid, void** out) {
    if (!(clsctx & 1u)) return (i32)0x80040154u; // REGDB_E_CLASSNOTREG
    char key[128];
    snprintf(key, sizeof(key), "CLSID\\{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}\\InprocServer32",
             clsid->Data1, clsid->Data2, clsid->Data3, clsid->Data4[0], clsid->Data4[1],
             clsid->Data4[2], clsid->Data4[3], clsid->Data4[4], clsid->Data4[5],
             clsid->Data4[6], clsid->Data4[7]);
    u32 hkey = 0;
    if (RegOpenKeyExA(0x80000000u, key, 0, 0x20019u, &hkey))
        return (i32)0x80040154u;
    char path[1024] = {};
    u32 type = 0, size = sizeof(path);
    i32 result = RegQueryValueExA(hkey, nullptr, nullptr, &type, (u8*)path, &size);
    RegCloseKey(hkey);
    if (result || type != 1 || !size || size > sizeof(path) || path[size - 1] != 0 || !path[0])
        return (i32)0x80040154u;
    Module* module = loader_load_library(path);
    if (!module) return (i32)0x80040154u;
    typedef i32 (MEW4GAPI *GetClassFn)(const GUID*, const GUID*, void**);
    GetClassFn get_class = (GetClassFn)module_get_proc(module, "DllGetClassObject", 0);
    if (!get_class || module_is_placeholder((void*)get_class)) {
        loader_free_library(module);
        return (i32)0x80040154u;
    }
    i32 hr;
    { GuestCallFp fp; hr = get_class(clsid, iid, out); }
    if (hr >= 0 && *out) module_pin(module);
    loader_free_library(module);
    return hr;
}

i32 MEW4GAPI CoCreateInstance(const GUID* clsid, void* outer, u32 clsctx, const GUID* iid,
                            void** out) {
    if (!clsid || !out)
        return E_INVALIDARG_;
    *out = nullptr;
    if (xact_is_clsid(clsid)) {
        if (outer) return CLASS_E_NOAGGREGATION_;
        if (!iid) return E_INVALIDARG_;
        return xact_create(clsid, iid, out);
    }
    if (memcmp(clsid, &CLSID_XACTEngine32, sizeof(GUID)) == 0) {
        if (outer) return CLASS_E_NOAGGREGATION_;
        if (!iid) return E_INVALIDARG_;
        Module* module = loader_load_library("xactengine3_2.dll");
        if (!module) {
            LOG_WARN("ole32: XACT 3.2 requires xactengine3_2.dll in the DLL search path");
            return (i32)0x80040154u; // REGDB_E_CLASSNOTREG
        }
        typedef i32 (MEW4GAPI *GetClassObjectFn)(const GUID*, const GUID*, void**);
        typedef i32 (MEW4GAPI *CreateInstanceFn)(void*, void*, const GUID*, void**);
        typedef u32 (MEW4GAPI *ReleaseFn)(void*);
        GetClassObjectFn get_class = (GetClassObjectFn)module_get_proc(module, "DllGetClassObject", 0);
        if (!get_class || module_is_placeholder((void*)get_class)) {
            loader_free_library(module);
            return (i32)0x80040154u;
        }
        void* factory = nullptr;
        i32 hr;
        {
            GuestCallFp fp;
            hr = get_class(clsid, &IID_ClassFactory, &factory);
        }
        if (hr < 0 || !factory) {
            loader_free_library(module);
            return hr < 0 ? hr : E_FAIL_;
        }
        void** vtable = *(void***)factory;
        {
            GuestCallFp fp;
            hr = ((CreateInstanceFn)vtable[3])(factory, nullptr, iid, out);
            ((ReleaseFn)vtable[2])(factory);
        }
        // Keep the DLL loaded while the created object can still call into it.
        if (hr >= 0 && *out)
            module_pin(module);
        loader_free_library(module);
        LOG_DEBUG("ole32: XACT 3.2 creation returned %08x", (u32)hr);
        return hr;
    }
#ifndef MEW4G_NO_DSOAL
    if (memcmp(clsid, &CLSID_DirectSound8, sizeof(GUID)) == 0) {
        if (outer) return CLASS_E_NOAGGREGATION_;
        if (!iid) return E_INVALIDARG_;
        void* factory = nullptr;
        i32 hr = DSOAL_DllGetClassObject(clsid, &IID_IClassFactory_, &factory);
        if (hr < 0) return hr;
        void** vtable = *(void***)factory;
        typedef i32 (MEW4GAPI *CreateInstanceFn)(void*, void*, const GUID*, void**);
        typedef u32 (MEW4GAPI *ReleaseFn)(void*);
        hr = ((CreateInstanceFn)vtable[3])(factory, nullptr, iid, out);
        ((ReleaseFn)vtable[2])(factory);
        return hr;
    }
#endif
    if (memcmp(clsid, &CLSID_DirectInput8, sizeof(GUID)) == 0) {
        if (outer)
            return CLASS_E_NOAGGREGATION_;
        return dinput8_create_object(iid, out);
    }
    if (xaudio_is_apo_clsid(clsid)) {
        if (outer)
            return CLASS_E_NOAGGREGATION_;
        return xaudio_create_apo(clsid, out);
    }
    if (mmdevice_is_enumerator_clsid(clsid)) {
        if (outer)
            return CLASS_E_NOAGGREGATION_;
        return mmdevice_create_enumerator(iid, out);
    }
    if (xaudio_is_clsid(clsid)) {
        if (outer)
            return CLASS_E_NOAGGREGATION_;
        return xaudio_create(clsid, iid, out);
    }
    if (memcmp(clsid, &CLSID_GameExplorer, sizeof(GUID)) == 0) {
        if (outer)
            return CLASS_E_NOAGGREGATION_;
        if (iid && memcmp(iid, &IID_IGameExplorer, sizeof(GUID)) != 0 &&
            memcmp(iid, &IID_IUnknown_, sizeof(GUID)) != 0)
            return E_NOINTERFACE_;
        *out = &g_game_explorer;
        return S_OK_;
    }
    if (memcmp(clsid, &CLSID_WbemLocator, sizeof(GUID)) == 0) {
        if (outer)
            return CLASS_E_NOAGGREGATION_;
        return wbem_create_locator(iid, out);
    }
    if (!iid) return E_INVALIDARG_;
    void* factory = nullptr;
    i32 hr = registered_class_object(clsid, clsctx, &IID_ClassFactory, &factory);
    if (hr < 0) return hr;
    if (!factory) return (i32)0x80004005u;
    void** vtable = *(void***)factory;
    typedef i32 (MEW4GAPI *CreateFn)(void*, void*, const GUID*, void**);
    typedef u32 (MEW4GAPI *ReleaseFn)(void*);
    { GuestCallFp fp;
      hr = ((CreateFn)vtable[3])(factory, outer, iid, out);
      ((ReleaseFn)vtable[2])(factory);
    }
    return hr;
}

// ── Built-in class objects ────────────────────────────────────────────
// CoGetClassObject must also work for the classes CoCreateInstance provides
// itself (DirectSound, DirectInput, XACT, XAudio, MMDevice and GameExplorer),
// not just for registry-backed inproc servers.
static bool co_is_builtin_clsid(const GUID* clsid) {
    if (xact_is_clsid(clsid))
        return true;
    if (memcmp(clsid, &CLSID_XACTEngine32, sizeof(GUID)) == 0)
        return true;
#ifndef MEW4G_NO_DSOAL
    if (memcmp(clsid, &CLSID_DirectSound8, sizeof(GUID)) == 0)
        return true;
#endif
    if (memcmp(clsid, &CLSID_DirectInput8, sizeof(GUID)) == 0)
        return true;
    if (xaudio_is_apo_clsid(clsid) || mmdevice_is_enumerator_clsid(clsid) ||
        xaudio_is_clsid(clsid))
        return true;
    if (memcmp(clsid, &CLSID_GameExplorer, sizeof(GUID)) == 0)
        return true;
    if (memcmp(clsid, &CLSID_WbemLocator, sizeof(GUID)) == 0)
        return true;
    return false;
}

// Minimal IClassFactory that forwards CreateInstance to CoCreateInstance.
struct BuiltinFactoryVtbl {
    i32(MEW4GAPI* QueryInterface)(void*, const GUID*, void**);
    u32(MEW4GAPI* AddRef)(void*);
    u32(MEW4GAPI* Release)(void*);
    i32(MEW4GAPI* CreateInstance)(void*, void*, const GUID*, void**);
    i32(MEW4GAPI* LockServer)(void*, i32);
};

struct BuiltinFactory {
    const BuiltinFactoryVtbl* vtbl;
    GUID clsid;
    u32 refs;
};

static i32 MEW4GAPI bf_qi(void* self, const GUID* iid, void** out) {
    if (!out) return E_INVALIDARG_;
    *out = nullptr;
    if (iid && (memcmp(iid, &IID_ClassFactory, sizeof(GUID)) == 0 ||
                memcmp(iid, &IID_IUnknown_, sizeof(GUID)) == 0)) {
        *out = self;
        __atomic_add_fetch(&((BuiltinFactory*)self)->refs, 1, __ATOMIC_RELAXED);
        return S_OK_;
    }
    return E_NOINTERFACE_;
}
static u32 MEW4GAPI bf_addref(void* self) {
    return __atomic_add_fetch(&((BuiltinFactory*)self)->refs, 1, __ATOMIC_RELAXED);
}
static u32 MEW4GAPI bf_release(void* self) {
    BuiltinFactory* f = (BuiltinFactory*)self;
    u32 n = __atomic_sub_fetch(&f->refs, 1, __ATOMIC_ACQ_REL);
    if (!n)
        free(f);
    return n;
}
static i32 MEW4GAPI bf_create(void* self, void* outer, const GUID* iid, void** out) {
    BuiltinFactory* f = (BuiltinFactory*)self;
    return CoCreateInstance(&f->clsid, outer, 1 /* CLSCTX_INPROC_SERVER */, iid, out);
}
static i32 MEW4GAPI bf_lock(void*, i32) { return S_OK_; }

static const BuiltinFactoryVtbl g_builtin_factory_vtbl = {
    &bf_qi, &bf_addref, &bf_release, &bf_create, &bf_lock,
};

i32 MEW4GAPI CoGetClassObject(const GUID* clsid, u32 clsctx, void* server, const GUID* iid,
                            void** out) {
    if (!clsid || !iid || !out) return E_INVALIDARG_;
    *out = nullptr;
    if (server) return E_NOTIMPL_;
    if (co_is_builtin_clsid(clsid)) {
        BuiltinFactory* f = (BuiltinFactory*)calloc(1, sizeof(*f));
        if (!f) return E_OUTOFMEMORY_;
        f->vtbl = &g_builtin_factory_vtbl;
        f->clsid = *clsid;
        f->refs = 1;
        i32 hr = bf_qi(f, iid, out);
        if (hr < 0) {
            bf_release(f);
            return hr;
        }
        return S_OK_;
    }
    return registered_class_object(clsid, clsctx, iid, out);
}

} // extern "C"

static const ModuleExport g_ole_exports[] = {
    {"CoInitialize", 0, (void*)(uptr)&CoInitialize, nullptr},
    {"CoInitializeEx", 0, (void*)(uptr)&CoInitializeEx, nullptr},
    {"CoUninitialize", 0, (void*)(uptr)&CoUninitialize, nullptr},
    {"CoGetMalloc", 0, (void*)(uptr)&CoGetMalloc, nullptr},
    {"CoTaskMemAlloc", 0, (void*)(uptr)&CoTaskMemAlloc, nullptr},
    {"CoTaskMemFree", 0, (void*)(uptr)&CoTaskMemFree, nullptr},
    {"CoTaskMemRealloc", 0, (void*)(uptr)&CoTaskMemRealloc, nullptr},
    {"CoCreateGuid", 0, (void*)(uptr)&CoCreateGuid, nullptr},
    {"StringFromGUID2", 0, (void*)(uptr)&StringFromGUID2, nullptr},
    {"CLSIDFromString", 0, (void*)(uptr)&CLSIDFromString, nullptr},
    {"IIDFromString", 0, (void*)(uptr)&IIDFromString, nullptr},
    {"CoCreateInstance", 0, (void*)(uptr)&CoCreateInstance, nullptr},
    {"CoGetClassObject", 0, (void*)(uptr)&CoGetClassObject, nullptr},
    {"CoInitializeSecurity", 0, (void*)(uptr)&CoInitializeSecurity, nullptr},
    {"CoAddRefServerProcess", 0, (void*)(uptr)&CoAddRefServerProcess, nullptr},
    {"CoReleaseServerProcess", 0, (void*)(uptr)&CoReleaseServerProcess, nullptr},
    {"CoFreeUnusedLibraries", 0, (void*)(uptr)&CoFreeUnusedLibraries, nullptr},
    {"CoCreateInstanceEx", 0, (void*)(uptr)&CoCreateInstanceEx, nullptr},
    {"CoSuspendClassObjects", 0, (void*)(uptr)&CoSuspendClassObjects, nullptr},
    {"CoResumeClassObjects", 0, (void*)(uptr)&CoResumeClassObjects, nullptr},
    {"CoLockObjectExternal", 0, (void*)(uptr)&CoLockObjectExternal, nullptr},
    {"CoSetProxyBlanket", 0, (void*)(uptr)&CoSetProxyBlanket, nullptr},
    {"CoCreateFreeThreadedMarshaler", 0, (void*)(uptr)&CoCreateFreeThreadedMarshaler, nullptr},
    {"CoFileTimeNow", 0, (void*)(uptr)&CoFileTimeNow, nullptr},
    {"CoFileTimeToDosDateTime", 0, (void*)(uptr)&CoFileTimeToDosDateTime, nullptr},
    {"StringFromCLSID", 0, (void*)(uptr)&StringFromCLSID, nullptr},
    {"StringFromIID", 0, (void*)(uptr)&StringFromIID, nullptr},
    {"IsEqualGUID", 0, (void*)(uptr)&IsEqualGUID, nullptr},
    {"CLSIDFromProgID", 0, (void*)(uptr)&CLSIDFromProgID, nullptr},
    {"ProgIDFromCLSID", 0, (void*)(uptr)&ProgIDFromCLSID, nullptr},
    {"OleInitialize", 0, (void*)(uptr)&OleInitialize, nullptr},
    {"OleUninitialize", 0, (void*)(uptr)&OleUninitialize, nullptr},
    {"OleGetClipboard", 0, (void*)(uptr)&OleGetClipboard, nullptr},
    {"OleSetClipboard", 0, (void*)(uptr)&OleSetClipboard, nullptr},
    {"OleIsCurrentClipboard", 0, (void*)(uptr)&OleIsCurrentClipboard, nullptr},
    {"OleFlushClipboard", 0, (void*)(uptr)&OleFlushClipboard, nullptr},
    {"OleDraw", 0, (void*)(uptr)&OleDraw, nullptr},
    {"OleRun", 0, (void*)(uptr)&OleRun, nullptr},
    {"OleSetMenuDescriptor", 0, (void*)(uptr)&OleSetMenuDescriptor, nullptr},
    {"OleSetContainedObject", 0, (void*)(uptr)&OleSetContainedObject, nullptr},
    {"RegisterDragDrop", 0, (void*)(uptr)&RegisterDragDrop, nullptr},
    {"RevokeDragDrop", 0, (void*)(uptr)&RevokeDragDrop, nullptr},
    {"DoDragDrop", 0, (void*)(uptr)&DoDragDrop, nullptr},
    {"ReleaseStgMedium", 0, (void*)(uptr)&ReleaseStgMedium, nullptr},
    {"IsAccelerator", 0, (void*)(uptr)&IsAccelerator, nullptr},
    {"CreateStreamOnHGlobal", 0, (void*)(uptr)&CreateStreamOnHGlobal, nullptr},
    {"CreateItemMoniker", 0, (void*)(uptr)&CreateItemMoniker, nullptr},
    {"GetRunningObjectTable", 0, (void*)(uptr)&GetRunningObjectTable, nullptr},
    {"PropVariantCopy", 0, (void*)(uptr)&PropVariantCopy, nullptr},
    {"PropVariantClear", 0, (void*)(uptr)&PropVariantClear, nullptr},
    {"FreePropVariantArray", 0, (void*)(uptr)&FreePropVariantArray, nullptr},
    {"CoRegisterClassObject", 0, (void*)(uptr)&CoRegisterClassObject, nullptr},
    {"CoRevokeClassObject", 0, (void*)(uptr)&CoRevokeClassObject, nullptr},
    {"MkParseDisplayName", 0, (void*)(uptr)&MkParseDisplayName, nullptr},
    {"CreateBindCtx", 0, (void*)(uptr)&CreateBindCtx, nullptr},
    {"OleRegGetUserType", 0, (void*)(uptr)&OleRegGetUserType, nullptr},
    {"CreateOleAdviseHolder", 0, (void*)(uptr)&CreateOleAdviseHolder, nullptr},
    {"CoMarshalInterThreadInterfaceInStream", 0,
     (void*)(uptr)&CoMarshalInterThreadInterfaceInStream, nullptr},
    {"CoGetInterfaceAndReleaseStream", 0,
     (void*)(uptr)&CoGetInterfaceAndReleaseStream, nullptr},
    {"OleLockRunning", 0, (void*)(uptr)&OleLockRunning, nullptr},
};

void ole32_init(void) {
    Module* m = module_find("ole32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < ARRAY_SIZE(g_ole_exports); i++) {
        if (module_set_export_fn(m, g_ole_exports[i].name, g_ole_exports[i].fn) ||
            module_add_export(m, g_ole_exports[i].name, g_ole_exports[i].fn))
            installed++;
    }
    LOG_DEBUG("ole32: installed %u COM exports", installed);
}
