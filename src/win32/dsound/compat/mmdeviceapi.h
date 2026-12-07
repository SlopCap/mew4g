#pragma once

#include "win_compat.h"

// Minimal MMDevice API surface (enough for dsoal's endpoint enumeration).

typedef enum _EDataFlow {
    eRender = 0,
    eCapture = 1,
    eAll = 2,
    EDataFlow_enum_count = 3
} EDataFlow;

typedef enum _ERole {
    eConsole = 0,
    eMultimedia = 1,
    eCommunications = 2,
    ERole_enum_count = 3
} ERole;

typedef enum _EndpointFormFactor {
    RemoteNetworkDevice = 0,
    Speakers = 1,
    LineLevel = 2,
    Headphones = 3,
    Microphone = 4,
    Headset = 5,
    Handset = 6,
    UnknownDigitalPassthrough = 7,
    SPDIF = 8,
    DigitalAudioDisplayDevice = 9,
    UnknownFormFactor = 10,
    EndpointFormFactor_enum_count = 11
} EndpointFormFactor;

#define DEVICE_STATE_ACTIVE 0x00000001
#define DEVICE_STATE_DISABLED 0x00000002
#define DEVICE_STATE_NOTPRESENT 0x00000004
#define DEVICE_STATE_UNPLUGGED 0x00000008
#define DEVICE_STATEMASK_ALL 0x0000000F

DEFINE_GUID(CLSID_MMDeviceEnumerator, 0xBCDE0395, 0xE52F, 0x467C, 0x8E, 0x3D, 0xC4, 0x57, 0x92,
            0x91, 0x69, 0x2E);
DEFINE_GUID(IID_IMMDeviceEnumerator, 0xA95664D2, 0x9614, 0x4F35, 0xA7, 0x46, 0xDE, 0x8D, 0xB6,
            0x36, 0x17, 0xE6);
DEFINE_GUID(IID_IMMDeviceCollection, 0x0BD7A1BE, 0x7A1A, 0x44DB, 0x83, 0x97, 0xCC, 0x53, 0x92,
            0x38, 0x7B, 0x5E);
DEFINE_GUID(IID_IMMDevice, 0xD666063F, 0x1587, 0x4E43, 0x81, 0xF1, 0xB9, 0x48, 0xE8, 0x07, 0x36,
            0x3F);
DEFINE_GUID(IID_IMMEndpoint, 0x1BE09788, 0x6894, 0x4089, 0x85, 0x86, 0x9A, 0x2A, 0x6C, 0x26, 0x5A,
            0xC5);
DEFINE_GUID(IID_IPropertyStore, 0x886D8EEB, 0x8CF2, 0x4446, 0x8D, 0x02, 0xCD, 0xBA, 0x1D, 0xBD,
            0xCF, 0x99);

typedef struct IMMNotificationClient IMMNotificationClient;
typedef struct IMMNotificationClientVtbl IMMNotificationClientVtbl;
typedef struct IMMDeviceCollection IMMDeviceCollection;
typedef struct IMMDeviceCollectionVtbl IMMDeviceCollectionVtbl;
typedef struct IMMDevice IMMDevice;
typedef struct IMMDeviceVtbl IMMDeviceVtbl;
typedef struct IMMEndpoint IMMEndpoint;
typedef struct IMMEndpointVtbl IMMEndpointVtbl;
typedef struct IMMDeviceEnumerator IMMDeviceEnumerator;
typedef struct IMMDeviceEnumeratorVtbl IMMDeviceEnumeratorVtbl;
typedef struct IPropertyStore IPropertyStore;
typedef struct IPropertyStoreVtbl IPropertyStoreVtbl;

// Audio endpoint property keys.
DEFINE_PROPERTYKEY(PKEY_AudioEndpoint_FormFactor, 0x1da5d803, 0xd492, 0x4edd, 0x8c, 0x23, 0xe0,
                   0xc0, 0xff, 0xee, 0x7f, 0x0e, 0);
DEFINE_PROPERTYKEY(PKEY_AudioEndpoint_PhysicalSpeakers, 0x1da5d803, 0xd492, 0x4edd, 0x8c, 0x23,
                   0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e, 3);
DEFINE_PROPERTYKEY(PKEY_AudioEndpoint_GUID, 0x1da5d803, 0xd492, 0x4edd, 0x8c, 0x23, 0xe0, 0xc0,
                   0xff, 0xee, 0x7f, 0x0e, 4);

#define DECL_METHOD(name) HRESULT(STDMETHODCALLTYPE *name)

struct IMMNotificationClientVtbl {
    DECL_METHOD(QueryInterface)(IMMNotificationClient *This, REFIID riid, void **ppv);
    ULONG(STDMETHODCALLTYPE *AddRef)(IMMNotificationClient *This);
    ULONG(STDMETHODCALLTYPE *Release)(IMMNotificationClient *This);
    DECL_METHOD(OnDeviceStateChanged)(IMMNotificationClient *This, LPCWSTR device_id, DWORD state);
    DECL_METHOD(OnDeviceAdded)(IMMNotificationClient *This, LPCWSTR device_id);
    DECL_METHOD(OnDeviceRemoved)(IMMNotificationClient *This, LPCWSTR device_id);
    DECL_METHOD(OnDefaultDeviceChanged)
    (IMMNotificationClient *This, EDataFlow flow, ERole role, LPCWSTR device_id);
    DECL_METHOD(OnPropertyValueChanged)
    (IMMNotificationClient *This, LPCWSTR device_id, const PROPERTYKEY key);
};
struct IMMNotificationClient {
    IMMNotificationClientVtbl *lpVtbl;
};

struct IPropertyStoreVtbl {
    DECL_METHOD(QueryInterface)(IPropertyStore *This, REFIID riid, void **ppv);
    ULONG(STDMETHODCALLTYPE *AddRef)(IPropertyStore *This);
    ULONG(STDMETHODCALLTYPE *Release)(IPropertyStore *This);
    DECL_METHOD(GetCount)(IPropertyStore *This, DWORD *count);
    DECL_METHOD(GetAt)(IPropertyStore *This, DWORD index, PROPERTYKEY *key);
    DECL_METHOD(GetValue)(IPropertyStore *This, REFPROPERTYKEY key, PROPVARIANT *value);
    DECL_METHOD(SetValue)(IPropertyStore *This, REFPROPERTYKEY key, REFPROPVARIANT value);
    DECL_METHOD(Commit)(IPropertyStore *This);
};
struct IPropertyStore {
    IPropertyStoreVtbl *lpVtbl;
};

struct IMMDeviceVtbl {
    DECL_METHOD(QueryInterface)(IMMDevice *This, REFIID riid, void **ppv);
    ULONG(STDMETHODCALLTYPE *AddRef)(IMMDevice *This);
    ULONG(STDMETHODCALLTYPE *Release)(IMMDevice *This);
    DECL_METHOD(Activate)
    (IMMDevice *This, REFIID iid, DWORD clsctx, PROPVARIANT *params, void **out);
    DECL_METHOD(OpenPropertyStore)(IMMDevice *This, DWORD access, IPropertyStore **store);
    DECL_METHOD(GetId)(IMMDevice *This, LPWSTR *id);
    DECL_METHOD(GetState)(IMMDevice *This, DWORD *state);
};
struct IMMDevice {
    IMMDeviceVtbl *lpVtbl;
};

struct IMMDeviceCollectionVtbl {
    DECL_METHOD(QueryInterface)(IMMDeviceCollection *This, REFIID riid, void **ppv);
    ULONG(STDMETHODCALLTYPE *AddRef)(IMMDeviceCollection *This);
    ULONG(STDMETHODCALLTYPE *Release)(IMMDeviceCollection *This);
    DECL_METHOD(GetCount)(IMMDeviceCollection *This, UINT *count);
    DECL_METHOD(Item)(IMMDeviceCollection *This, UINT index, IMMDevice **device);
};
struct IMMDeviceCollection {
    IMMDeviceCollectionVtbl *lpVtbl;
};

struct IMMDeviceEnumeratorVtbl {
    DECL_METHOD(QueryInterface)(IMMDeviceEnumerator *This, REFIID riid, void **ppv);
    ULONG(STDMETHODCALLTYPE *AddRef)(IMMDeviceEnumerator *This);
    ULONG(STDMETHODCALLTYPE *Release)(IMMDeviceEnumerator *This);
    DECL_METHOD(EnumAudioEndpoints)
    (IMMDeviceEnumerator *This, EDataFlow flow, DWORD state_mask, IMMDeviceCollection **collection);
    DECL_METHOD(GetDefaultAudioEndpoint)
    (IMMDeviceEnumerator *This, EDataFlow flow, ERole role, IMMDevice **device);
    DECL_METHOD(GetDevice)(IMMDeviceEnumerator *This, LPCWSTR id, IMMDevice **device);
    DECL_METHOD(RegisterEndpointNotificationCallback)
    (IMMDeviceEnumerator *This, IMMNotificationClient *client);
    DECL_METHOD(UnregisterEndpointNotificationCallback)
    (IMMDeviceEnumerator *This, IMMNotificationClient *client);
};
struct IMMDeviceEnumerator {
    IMMDeviceEnumeratorVtbl *lpVtbl;
};

struct IMMEndpointVtbl {
    DECL_METHOD(QueryInterface)(IMMEndpoint *This, REFIID riid, void **ppv);
    ULONG(STDMETHODCALLTYPE *AddRef)(IMMEndpoint *This);
    ULONG(STDMETHODCALLTYPE *Release)(IMMEndpoint *This);
    DECL_METHOD(GetDataFlow)(IMMEndpoint *This, EDataFlow *flow);
};
struct IMMEndpoint {
    IMMEndpointVtbl *lpVtbl;
};

#define IMMDeviceEnumerator_QueryInterface(p, a, b) ((p)->lpVtbl->QueryInterface(p, a, b))
#define IMMDeviceEnumerator_AddRef(p) ((p)->lpVtbl->AddRef(p))
#define IMMDeviceEnumerator_Release(p) ((p)->lpVtbl->Release(p))
#define IMMDeviceEnumerator_EnumAudioEndpoints(p, a, b, c) \
    ((p)->lpVtbl->EnumAudioEndpoints(p, a, b, c))
#define IMMDeviceEnumerator_GetDefaultAudioEndpoint(p, a, b, c) \
    ((p)->lpVtbl->GetDefaultAudioEndpoint(p, a, b, c))
#define IMMDeviceEnumerator_GetDevice(p, a, b) ((p)->lpVtbl->GetDevice(p, a, b))
#define IMMDeviceEnumerator_RegisterEndpointNotificationCallback(p, a) \
    ((p)->lpVtbl->RegisterEndpointNotificationCallback(p, a))
#define IMMDeviceEnumerator_UnregisterEndpointNotificationCallback(p, a) \
    ((p)->lpVtbl->UnregisterEndpointNotificationCallback(p, a))

#define IMMDeviceCollection_QueryInterface(p, a, b) ((p)->lpVtbl->QueryInterface(p, a, b))
#define IMMDeviceCollection_AddRef(p) ((p)->lpVtbl->AddRef(p))
#define IMMDeviceCollection_Release(p) ((p)->lpVtbl->Release(p))
#define IMMDeviceCollection_GetCount(p, a) ((p)->lpVtbl->GetCount(p, a))
#define IMMDeviceCollection_Item(p, a, b) ((p)->lpVtbl->Item(p, a, b))

#define IMMDevice_QueryInterface(p, a, b) ((p)->lpVtbl->QueryInterface(p, a, b))
#define IMMDevice_AddRef(p) ((p)->lpVtbl->AddRef(p))
#define IMMDevice_Release(p) ((p)->lpVtbl->Release(p))
#define IMMDevice_Activate(p, a, b, c, d) ((p)->lpVtbl->Activate(p, a, b, c, d))
#define IMMDevice_OpenPropertyStore(p, a, b) ((p)->lpVtbl->OpenPropertyStore(p, a, b))
#define IMMDevice_GetId(p, a) ((p)->lpVtbl->GetId(p, a))
#define IMMDevice_GetState(p, a) ((p)->lpVtbl->GetState(p, a))

#define IPropertyStore_QueryInterface(p, a, b) ((p)->lpVtbl->QueryInterface(p, a, b))
#define IPropertyStore_AddRef(p) ((p)->lpVtbl->AddRef(p))
#define IPropertyStore_Release(p) ((p)->lpVtbl->Release(p))
#define IPropertyStore_GetCount(p, a) ((p)->lpVtbl->GetCount(p, a))
#define IPropertyStore_GetAt(p, a, b) ((p)->lpVtbl->GetAt(p, a, b))
#define IPropertyStore_GetValue(p, a, b) ((p)->lpVtbl->GetValue(p, a, b))
#define IPropertyStore_SetValue(p, a, b) ((p)->lpVtbl->SetValue(p, a, b))
#define IPropertyStore_Commit(p) ((p)->lpVtbl->Commit(p))
