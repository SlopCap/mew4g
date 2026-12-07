#include "win32/mmdevice.h"
#include "win32/wasapi.h"
#include "win32/win32.h"
#include "core/log.h"
#include "core/strings.h"

namespace {

constexpr i32 S_OK_ = 0;
constexpr i32 S_FALSE_ = 1;
constexpr i32 E_NOINTERFACE_ = (i32)0x80004002u;
constexpr i32 E_NOTIMPL_ = (i32)0x80004001u;
constexpr i32 E_INVALIDARG_ = (i32)0x80070057u;
constexpr i32 E_POINTER_ = (i32)0x80004003u;
constexpr i32 E_NOTFOUND_ = (i32)0x80070490u;

const GUID IID_IUnknown_ = {0x00000000, 0x0000, 0x0000,
                            {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
const GUID CLSID_MMDeviceEnumerator_ = {0xBCDE0395, 0xE52F, 0x467C,
                                        {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
const GUID IID_IMMDeviceEnumerator_ = {0xA95664D2, 0x9614, 0x4F35,
                                       {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
const GUID IID_IMMDeviceCollection_ = {0x0BD7A1BE, 0x7A1A, 0x44DB,
                                       {0x83, 0x97, 0xCC, 0x53, 0x92, 0x38, 0x7B, 0x5E}};
const GUID IID_IMMDevice_ = {0xD666063F, 0x1587, 0x4E43,
                             {0x81, 0xF1, 0xB9, 0x48, 0xE8, 0x07, 0x36, 0x3F}};
const GUID IID_IMMEndpoint_ = {0x1BE09788, 0x6894, 0x4089,
                               {0x85, 0x86, 0x9A, 0x2A, 0x6C, 0x26, 0x5A, 0xC5}};
const GUID IID_IPropertyStore_ = {0x886D8EEB, 0x8CF2, 0x4446,
                                  {0x8D, 0x02, 0xCD, 0xBA, 0x1D, 0xBD, 0xCF, 0x99}};

// The default render endpoint advertised to guests.
const GUID kEndpointId = {0x9B2E2F10, 0x8C3A, 0x4D0E,
                          {0x9F, 0x6A, 0x1A, 0x2B, 0x3C, 0x4D, 0x5E, 0x6F}};

const GUID PKEY_FMTID_AudioEndpoint_ = {0x1da5d803, 0xd492, 0x4edd,
                                        {0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e}};
const GUID DEVPKEY_FMTID_Device_ = {0xa45c254e, 0xdf1c, 0x4efd,
                                    {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}};
const GUID DEVPKEY_FMTID_DeviceInterface_ = {0x026e516e, 0xb814, 0x414b,
                                             {0x83, 0xcd, 0x85, 0x6d, 0x6f, 0xef, 0x48, 0x22}};

struct PROPERTYKEY_ {
    GUID fmtid;
    u32 pid;
};

constexpr u32 VT_UI4_ = 19;
constexpr u32 VT_LPWSTR_ = 31;

bool guid_eq(const GUID* a, const GUID* b) {
    return a && b && memcmp(a, b, sizeof(GUID)) == 0;
}

u16* guid_to_string(const GUID* g) {
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", g->Data1,
             g->Data2, g->Data3, g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4],
             g->Data4[5], g->Data4[6], g->Data4[7]);
    i32 len = utf8_to_utf16(tmp, -1, nullptr, 0);
    if (len < 0)
        return nullptr;
    u16* out = (u16*)malloc((usize)(len + 1) * sizeof(u16));
    if (!out)
        return nullptr;
    utf8_to_utf16(tmp, -1, out, len + 1);
    return out;
}

const char kFriendlyName[] = "audiobackend";

// --- IPropertyStore --------------------------------------------------------

struct PropertyStore;

struct PropertyStoreVtblF {
    i32(MEW4GAPI* QueryInterface)(void*, const GUID*, void**);
    u32(MEW4GAPI* AddRef)(void*);
    u32(MEW4GAPI* Release)(void*);
    i32(MEW4GAPI* GetCount)(void*, u32*);
    i32(MEW4GAPI* GetAt)(void*, u32, void*);
    i32(MEW4GAPI* GetValue)(void*, const PROPERTYKEY_*, void*);
    i32(MEW4GAPI* SetValue)(void*, const PROPERTYKEY_*, const void*);
    i32(MEW4GAPI* Commit)(void*);
};

struct PropertyStore {
    const PropertyStoreVtblF* vtbl;
    u32 refs;
};

u32 MEW4GAPI ps_AddRef(void* self) {
    return __atomic_add_fetch(&((PropertyStore*)self)->refs, 1, __ATOMIC_RELAXED);
}

u32 MEW4GAPI ps_Release(void* self) {
    PropertyStore* p = (PropertyStore*)self;
    u32 n = __atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL);
    if (n == 0)
        free(p);
    return n;
}

i32 MEW4GAPI ps_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IPropertyStore_)) {
        *out = self;
        ps_AddRef(self);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

i32 MEW4GAPI ps_GetCount(void* self, u32* count) {
    (void)self;
    if (!count)
        return E_INVALIDARG_;
    *count = 5;
    return S_OK_;
}

static const PROPERTYKEY_ kStoreKeys[] = {
    {PKEY_FMTID_AudioEndpoint_, 0},
    {PKEY_FMTID_AudioEndpoint_, 3},
    {PKEY_FMTID_AudioEndpoint_, 4},
    {DEVPKEY_FMTID_Device_, 2},
    {DEVPKEY_FMTID_Device_, 14},
};

i32 MEW4GAPI ps_GetAt(void* self, u32 index, void* key) {
    (void)self;
    if (!key)
        return E_INVALIDARG_;
    if (index >= sizeof(kStoreKeys) / sizeof(kStoreKeys[0]))
        return E_INVALIDARG_;
    memcpy(key, &kStoreKeys[index], sizeof(PROPERTYKEY_));
    return S_OK_;
}

bool key_is(const PROPERTYKEY_* key, const GUID* fmtid, u32 pid) {
    return key && guid_eq(&key->fmtid, fmtid) && key->pid == pid;
}

void prop_set_u32(void* out, u32 value) {
    u8* p = (u8*)out;
    memset(p, 0, 16);
    *(u16*)(p + 0) = (u16)VT_UI4_;
    *(u32*)(p + 8) = value;
}

i32 prop_set_str(void* out, const char* value) {
    u8* p = (u8*)out;
    i32 len = utf8_to_utf16(value, -1, nullptr, 0);
    if (len < 0)
        return (i32)0x8007000Eu;
    u16* copy = (u16*)malloc((usize)(len + 1) * sizeof(u16));
    if (!copy)
        return (i32)0x8007000Eu;
    utf8_to_utf16(value, -1, copy, len + 1);
    if (!copy)
        return (i32)0x8007000Eu;
    memset(p, 0, 16);
    *(u16*)(p + 0) = (u16)VT_LPWSTR_;
    *(void**)(p + 8) = copy;
    return S_OK_;
}

i32 MEW4GAPI ps_GetValue(void* self, const PROPERTYKEY_* key, void* value) {
    (void)self;
    if (!key || !value)
        return E_INVALIDARG_;
    if (key_is(key, &PKEY_FMTID_AudioEndpoint_, 4)) {
        u16* id = guid_to_string(&kEndpointId);
        if (!id)
            return (i32)0x8007000Eu;
        u8* p = (u8*)value;
        memset(p, 0, 16);
        *(u16*)(p + 0) = (u16)VT_LPWSTR_;
        *(void**)(p + 8) = id;
        return S_OK_;
    }
    if (key_is(key, &PKEY_FMTID_AudioEndpoint_, 3)) {
        prop_set_u32(value, 0x3); // KSAUDIO_SPEAKER_STEREO
        return S_OK_;
    }
    if (key_is(key, &PKEY_FMTID_AudioEndpoint_, 0)) {
        prop_set_u32(value, 1); // Speakers
        return S_OK_;
    }
    if (key_is(key, &DEVPKEY_FMTID_Device_, 14) || key_is(key, &DEVPKEY_FMTID_Device_, 2))
        return prop_set_str(value, kFriendlyName);
    if (key_is(key, &DEVPKEY_FMTID_DeviceInterface_, 2))
        return prop_set_str(value, kFriendlyName);
    memset(value, 0, 16); // VT_EMPTY (0) per IPropertyStore::GetValue spec
    return S_OK_;
}

i32 MEW4GAPI ps_SetValue(void* self, const PROPERTYKEY_* key, const void* value) {
    (void)self;
    (void)key;
    (void)value;
    return E_NOTIMPL_;
}

i32 MEW4GAPI ps_Commit(void* self) {
    (void)self;
    return S_OK_;
}

const PropertyStoreVtblF g_property_store_vtbl = {
    &ps_QueryInterface, &ps_AddRef,          &ps_Release, &ps_GetCount,
    &ps_GetAt,          &ps_GetValue,        &ps_SetValue, &ps_Commit,
};

PropertyStore* property_store_create() {
    PropertyStore* ps = (PropertyStore*)calloc(1, sizeof(PropertyStore));
    if (!ps)
        return nullptr;
    ps->vtbl = &g_property_store_vtbl;
    ps->refs = 1;
    return ps;
}

// --- IMMDevice / IMMEndpoint ----------------------------------------------

struct Device;

struct DeviceVtblF {
    i32(MEW4GAPI* QueryInterface)(void*, const GUID*, void**);
    u32(MEW4GAPI* AddRef)(void*);
    u32(MEW4GAPI* Release)(void*);
    i32(MEW4GAPI* Activate)(void*, const GUID*, u32, void*, void**);
    i32(MEW4GAPI* OpenPropertyStore)(void*, u32, void**);
    i32(MEW4GAPI* GetId)(void*, u16**);
    i32(MEW4GAPI* GetState)(void*, u32*);
};

struct EndpointVtblF {
    i32(MEW4GAPI* QueryInterface)(void*, const GUID*, void**);
    u32(MEW4GAPI* AddRef)(void*);
    u32(MEW4GAPI* Release)(void*);
    i32(MEW4GAPI* GetDataFlow)(void*, u32*);
};

struct Device {
    const DeviceVtblF* vtbl;
    const EndpointVtblF* endpoint_vtbl;
    u32 refs;
};

u32 MEW4GAPI dev_AddRef(void* self) {
    return __atomic_add_fetch(&((Device*)self)->refs, 1, __ATOMIC_RELAXED);
}

u32 MEW4GAPI dev_Release(void* self) {
    Device* d = (Device*)self;
    u32 n = __atomic_sub_fetch(&d->refs, 1, __ATOMIC_ACQ_REL);
    if (n == 0)
        free(d);
    return n;
}

i32 MEW4GAPI dev_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    Device* d = (Device*)self;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IMMDevice_)) {
        *out = d;
        dev_AddRef(d);
        return S_OK_;
    }
    if (guid_eq(iid, &IID_IMMEndpoint_)) {
        *out = &d->endpoint_vtbl;
        dev_AddRef(d);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

Device* device_from_endpoint(void* self) {
    return (Device*)((u8*)self - offsetof(Device, endpoint_vtbl));
}

i32 MEW4GAPI ep_QueryInterface(void* self, const GUID* iid, void** out) {
    return dev_QueryInterface(device_from_endpoint(self), iid, out);
}

u32 MEW4GAPI ep_AddRef(void* self) {
    return dev_AddRef(device_from_endpoint(self));
}

u32 MEW4GAPI ep_Release(void* self) {
    return dev_Release(device_from_endpoint(self));
}

i32 MEW4GAPI ep_GetDataFlow(void* self, u32* flow) {
    (void)self;
    if (!flow)
        return E_POINTER_;
    *flow = 0; // eRender
    return S_OK_;
}

const EndpointVtblF g_endpoint_vtbl = {
    &ep_QueryInterface,
    &ep_AddRef,
    &ep_Release,
    &ep_GetDataFlow,
};

i32 MEW4GAPI dev_Activate(void* self, const GUID* iid, u32 clsctx, void* params, void** out) {
    (void)self;
    (void)clsctx;
    (void)params;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    LOG_DEBUG("mmdevice: IMMDevice::Activate iid=%08x%08x", iid ? iid->Data1 : 0,
              iid ? iid->Data4[4] : 0);
    i32 hr = wasapi_create_audio_client(iid, out);
    LOG_DEBUG("mmdevice: Activate -> %08x obj=%p", (u32)hr, *out);
    return hr;
}

i32 MEW4GAPI dev_OpenPropertyStore(void* self, u32 access, void** out) {
    (void)self;
    (void)access;
    if (!out)
        return E_POINTER_;
    PropertyStore* ps = property_store_create();
    if (!ps)
        return (i32)0x8007000Eu;
    *out = ps;
    return S_OK_;
}

i32 MEW4GAPI dev_GetId(void* self, u16** id) {
    (void)self;
    if (!id)
        return E_POINTER_;
    *id = guid_to_string(&kEndpointId);
    return *id ? S_OK_ : (i32)0x8007000Eu;
}

i32 MEW4GAPI dev_GetState(void* self, u32* state) {
    (void)self;
    if (!state)
        return E_INVALIDARG_;
    *state = 1; // DEVICE_STATE_ACTIVE
    return S_OK_;
}

const DeviceVtblF g_device_vtbl = {
    &dev_QueryInterface, &dev_AddRef, &dev_Release,        &dev_Activate,
    &dev_OpenPropertyStore, &dev_GetId, &dev_GetState,
};

Device* device_create() {
    Device* d = (Device*)calloc(1, sizeof(Device));
    if (!d)
        return nullptr;
    d->vtbl = &g_device_vtbl;
    d->endpoint_vtbl = &g_endpoint_vtbl;
    d->refs = 1;
    return d;
}

// --- IMMDeviceCollection --------------------------------------------------

struct Collection;

struct CollectionVtblF {
    i32(MEW4GAPI* QueryInterface)(void*, const GUID*, void**);
    u32(MEW4GAPI* AddRef)(void*);
    u32(MEW4GAPI* Release)(void*);
    i32(MEW4GAPI* GetCount)(void*, u32*);
    i32(MEW4GAPI* Item)(void*, u32, void**);
};

struct Collection {
    const CollectionVtblF* vtbl;
    u32 refs;
    u32 count;
};

u32 MEW4GAPI coll_AddRef(void* self) {
    return __atomic_add_fetch(&((Collection*)self)->refs, 1, __ATOMIC_RELAXED);
}

u32 MEW4GAPI coll_Release(void* self) {
    Collection* c = (Collection*)self;
    u32 n = __atomic_sub_fetch(&c->refs, 1, __ATOMIC_ACQ_REL);
    if (n == 0)
        free(c);
    return n;
}

i32 MEW4GAPI coll_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IMMDeviceCollection_)) {
        *out = self;
        coll_AddRef(self);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

i32 MEW4GAPI coll_GetCount(void* self, u32* count) {
    if (!count)
        return E_INVALIDARG_;
    *count = ((Collection*)self)->count;
    return S_OK_;
}

i32 MEW4GAPI coll_Item(void* self, u32 index, void** out) {
    Collection* c = (Collection*)self;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    if (index >= c->count)
        return E_INVALIDARG_;
    Device* d = device_create();
    if (!d)
        return (i32)0x8007000Eu;
    *out = d;
    return S_OK_;
}

const CollectionVtblF g_collection_vtbl = {
    &coll_QueryInterface, &coll_AddRef, &coll_Release, &coll_GetCount, &coll_Item,
};

Collection* collection_create(u32 count) {
    Collection* c = (Collection*)calloc(1, sizeof(Collection));
    if (!c)
        return nullptr;
    c->vtbl = &g_collection_vtbl;
    c->refs = 1;
    c->count = count;
    return c;
}

// --- IMMDeviceEnumerator --------------------------------------------------

struct Enumerator;

struct EnumeratorVtblF {
    i32(MEW4GAPI* QueryInterface)(void*, const GUID*, void**);
    u32(MEW4GAPI* AddRef)(void*);
    u32(MEW4GAPI* Release)(void*);
    i32(MEW4GAPI* EnumAudioEndpoints)(void*, i32, u32, void**);
    i32(MEW4GAPI* GetDefaultAudioEndpoint)(void*, i32, i32, void**);
    i32(MEW4GAPI* GetDevice)(void*, const u16*, void**);
    i32(MEW4GAPI* RegisterEndpointNotificationCallback)(void*, void*);
    i32(MEW4GAPI* UnregisterEndpointNotificationCallback)(void*, void*);
};

struct Enumerator {
    const EnumeratorVtblF* vtbl;
    u32 refs;
};

u32 MEW4GAPI enum_AddRef(void* self) {
    return __atomic_add_fetch(&((Enumerator*)self)->refs, 1, __ATOMIC_RELAXED);
}

u32 MEW4GAPI enum_Release(void* self) {
    Enumerator* e = (Enumerator*)self;
    u32 n = __atomic_sub_fetch(&e->refs, 1, __ATOMIC_ACQ_REL);
    if (n == 0)
        free(e);
    return n;
}

i32 MEW4GAPI enum_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IMMDeviceEnumerator_)) {
        *out = self;
        enum_AddRef(self);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

i32 MEW4GAPI enum_EnumAudioEndpoints(void* self, i32 flow, u32 state_mask, void** out) {
    (void)self;
    if (!out)
        return E_POINTER_;
    // One active render endpoint (eRender = 0, eAll = 2), no capture endpoints.
    constexpr u32 kDeviceStateActive = 1;
    u32 count = ((flow == 0 || flow == 2) && (state_mask & kDeviceStateActive)) ? 1u : 0u;
    Collection* c = collection_create(count);
    if (!c)
        return (i32)0x8007000Eu;
    *out = c;
    return S_OK_;
}

i32 MEW4GAPI enum_GetDefaultAudioEndpoint(void* self, i32 flow, i32 role, void** out) {
    (void)self;
    LOG_DEBUG("mmdevice: GetDefaultAudioEndpoint flow=%d role=%d", flow, role);
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    if (flow != 0)
        return E_NOTFOUND_;
    Device* d = device_create();
    if (!d)
        return (i32)0x8007000Eu;
    *out = d;
    return S_OK_;
}

i32 MEW4GAPI enum_GetDevice(void* self, const u16* id, void** out) {
    (void)self;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    if (!id)
        return E_INVALIDARG_;
    u16* expected = guid_to_string(&kEndpointId);
    if (!expected)
        return (i32)0x8007000Eu;
    bool match = true;
    for (usize i = 0;; i++) {
        if (id[i] != expected[i] || (id[i] == 0 && expected[i] == 0)) {
            match = id[i] == expected[i];
            break;
        }
    }
    free(expected);
    if (!match)
        return E_NOTFOUND_;
    Device* d = device_create();
    if (!d)
        return (i32)0x8007000Eu;
    *out = d;
    return S_OK_;
}

i32 MEW4GAPI enum_RegisterEndpointNotificationCallback(void* self, void* client) {
    (void)self;
    (void)client;
    return S_OK_;
}

i32 MEW4GAPI enum_UnregisterEndpointNotificationCallback(void* self, void* client) {
    (void)self;
    (void)client;
    return S_OK_;
}

const EnumeratorVtblF g_enumerator_vtbl = {
    &enum_QueryInterface,
    &enum_AddRef,
    &enum_Release,
    &enum_EnumAudioEndpoints,
    &enum_GetDefaultAudioEndpoint,
    &enum_GetDevice,
    &enum_RegisterEndpointNotificationCallback,
    &enum_UnregisterEndpointNotificationCallback,
};

Enumerator* enumerator_create() {
    Enumerator* e = (Enumerator*)calloc(1, sizeof(Enumerator));
    if (!e)
        return nullptr;
    e->vtbl = &g_enumerator_vtbl;
    e->refs = 1;
    return e;
}

} // namespace

bool mmdevice_is_enumerator_clsid(const GUID* clsid) {
    return guid_eq(clsid, &CLSID_MMDeviceEnumerator_);
}

i32 mmdevice_create_enumerator(const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    Enumerator* e = enumerator_create();
    if (!e)
        return (i32)0x8007000Eu;
    i32 hr = enum_QueryInterface(e, iid ? iid : &IID_IMMDeviceEnumerator_, out);
    enum_Release(e);
    return hr;
}

void mmdevice_init(void) {
    LOG_DEBUG("mmdevice: virtual default endpoint ready");
}
