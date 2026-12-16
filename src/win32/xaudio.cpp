#include "win32/xaudio.h"
#include "core/sync.h"
#include "config.h"

#ifdef MEW4G_NO_FAUDIO

// FAudio is disabled at build time (MEW4G_ENABLE_FAUDIO=OFF): do not register
// the built-in XAudio2/3DAudio/FX modules.
void xaudio_init(void) {}

// ole32 routes XAudio2/XAPO class objects through these, so they must exist
// even when the implementation is compiled out. Reporting "not ours" lets
// CoCreateInstance/CoGetClassObject fall through to the normal error path.
bool xaudio_is_clsid(const GUID* clsid) {
    (void)clsid;
    return false;
}

bool xaudio_is_apo_clsid(const GUID* clsid) {
    (void)clsid;
    return false;
}

i32 xaudio_create(const GUID* clsid, const GUID* iid, void** out) {
    (void)clsid;
    (void)iid;
    if (out)
        *out = nullptr;
    return (i32)0x80004002u; // E_NOINTERFACE
}

i32 xaudio_create_apo(const GUID* clsid, void** out) {
    (void)clsid;
    if (out)
        *out = nullptr;
    return (i32)0x80004002u; // E_NOINTERFACE
}

void* xaudio_unwrap_engine(void* com) {
    (void)com;
    return nullptr;
}

void* xaudio_unwrap_voice(void* com) {
    (void)com;
    return nullptr;
}

#else // !MEW4G_NO_FAUDIO

#include "bridge/host_thread.h"
#include "core/fp_state.h"
#include "core/log.h"
#include "module/module.h"

#include <sys/mman.h>

#include <FAudio.h>
#include <FAudioFX.h>
#include <FAPOFX.h>
#include <F3DAudio.h>

namespace {

extern "C" void MEW4GAPI CoTaskMemFree(void* ptr);

constexpr i32 S_OK_ = 0;
constexpr i32 E_NOINTERFACE_ = (i32)0x80004002u;
constexpr i32 E_POINTER_ = (i32)0x80004003u;
constexpr i32 E_INVALIDARG_ = (i32)0x80070057u;
constexpr i32 XAUDIO2_E_INVALID_CALL_ = (i32)0x88960001u;

const GUID IID_IUnknown_ = {0x00000000, 0x0000, 0x0000,
                            {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
const GUID IID_IXAudio2_ = {0x8BCF1F58, 0x9FE7, 0x4583,
                            {0x8A, 0xC6, 0xE2, 0xAD, 0xC4, 0x65, 0xC8, 0xBB}};
const GUID IID_IXAudio28_ = {0x60D8DAC8, 0x5AA1, 0x4E8E,
                             {0xB5, 0x97, 0x2F, 0x5E, 0x28, 0x83, 0xD4, 0x84}};
const GUID IID_IXAudio29_ = {0x2B02E3CF, 0x2E0B, 0x4EC3,
                             {0xBE, 0x45, 0x1B, 0x2A, 0x3F, 0xE7, 0x21, 0x0D}};
const GUID KSDATAFORMAT_SUBTYPE_IEEE_FLOAT_ = {
    0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
const GUID CLSID_XAudio22_ = {0xB802058A, 0x464A, 0x42DB,
                              {0xBC, 0x10, 0xB6, 0x50, 0xD6, 0xF2, 0x58, 0x6A}};
const GUID CLSID_XAudio23_ = {0x4C5E637A, 0x16C7, 0x4DE3,
                              {0x9C, 0x46, 0x5E, 0xD2, 0x21, 0x81, 0x96, 0x2D}};
const GUID CLSID_XAudio23Debug_ = {0xEF0AA05D, 0x8075, 0x4E5D,
                                   {0xBE, 0xAD, 0x45, 0xBE, 0x0C, 0x3C, 0xCB, 0xB3}};
const GUID CLSID_XAudio2_ = {0x5A508685, 0xA254, 0x4FBA,
                             {0x9B, 0x82, 0x9A, 0x24, 0xB0, 0x03, 0x06, 0xAF}};
const GUID CLSID_XAudio2Debug_ = {0xDB05EA35, 0x0329, 0x4D4B,
                                  {0xA5, 0x3A, 0x6D, 0xEA, 0xDD, 0x0A, 0x54, 0x02}};

struct XAudio2Obj;
static const FAudioEffectChain* normalize_effect_chain(const void* chain);
static const FAudioVoiceSends* normalize_sends(const void* sends, bool old);
static bool chain_supported(const void* chain);
static void effect_chain_done(void);
struct VoiceObj {
    void** vtbl;
    FAudioVoice* voice;
    XAudio2Obj* owner;
    void* callback_adapter;
    u32 effect_count;
};

struct EngineCallbackAdapter {
    FAudioEngineCallback cb; // must remain first: FAudio casts it back
    void* com;
    EngineCallbackAdapter* next;
};

struct XAudio2Obj {
    void** vtbl;
    FAudio* audio;
    u32 refs;
    bool legacy;
    bool old;
    bool performance22;
    EngineCallbackAdapter* engine_callbacks;
};

// XAudio2 hands us COM callback interfaces (a vtable pointer in the first
// word), while FAudio expects plain structs holding the callback function
// pointers in a different order. Passing the COM object through unchanged made
// FAudio treat instance data as a function pointer and call it: Rayman Origins
// crashed in OnBufferStart, which read object+4. The adapters below bridge the
// two layouts and vtable orders.

template <typename T>
static void** com_vtbl(T* object) {
    return object ? *(void***)object : nullptr;
}

typedef void (MEW4GAPI * GuestPassStart)(void* self, u32 bytes);
typedef void (MEW4GAPI * GuestPassEnd)(void* self);
typedef void (MEW4GAPI * GuestStreamEnd)(void* self);
typedef void (MEW4GAPI * GuestBufferCtx)(void* self, void* context);
typedef void (MEW4GAPI * GuestVoiceError)(void* self, void* context, u32 error);
typedef void (MEW4GAPI * GuestEngineError)(void* self, u32 error);

// FAudio mixes on its own host thread. Attach it to the runtime for the
// duration of each guest callback so %fs TEB, SEH and TLS work there. Guest
// threads are already attached and pay only a flag check.
struct HostCallbackScope {
    bool attached = false;
    HostCallbackScope() {
        if (!mew4g_host_thread_attached()) {
            mew4g_host_thread_enter();
            attached = true;
        }
    }
    ~HostCallbackScope() {
        if (attached)
            mew4g_host_thread_leave();
    }
};

// --- IXAudio2VoiceCallback -> FAudioVoiceCallback --------------------------

struct VoiceCallbackAdapter {
    FAudioVoiceCallback cb; // must remain first: FAudio casts it back
    void* com;
};

static VoiceCallbackAdapter* voice_adapter(FAudioVoiceCallback* cb) {
    return (VoiceCallbackAdapter*)cb;
}

static void FAUDIOCALL vc_on_buffer_end(FAudioVoiceCallback* cb, void* context) {
    HostCallbackScope scope;
    VoiceCallbackAdapter* a = voice_adapter(cb);
    void** vtbl = com_vtbl((void*)a->com);
    if (vtbl && vtbl[4]) {
        GuestCallFp fp;
        ((GuestBufferCtx)vtbl[4])(a->com, context);
    }
}

static void FAUDIOCALL vc_on_buffer_start(FAudioVoiceCallback* cb, void* context) {
    HostCallbackScope scope;
    VoiceCallbackAdapter* a = voice_adapter(cb);
    void** vtbl = com_vtbl((void*)a->com);
    if (vtbl && vtbl[3]) {
        GuestCallFp fp;
        ((GuestBufferCtx)vtbl[3])(a->com, context);
    }
}

static void FAUDIOCALL vc_on_loop_end(FAudioVoiceCallback* cb, void* context) {
    HostCallbackScope scope;
    VoiceCallbackAdapter* a = voice_adapter(cb);
    void** vtbl = com_vtbl((void*)a->com);
    if (vtbl && vtbl[5]) {
        GuestCallFp fp;
        ((GuestBufferCtx)vtbl[5])(a->com, context);
    }
}

static void FAUDIOCALL vc_on_stream_end(FAudioVoiceCallback* cb) {
    HostCallbackScope scope;
    VoiceCallbackAdapter* a = voice_adapter(cb);
    void** vtbl = com_vtbl((void*)a->com);
    if (vtbl && vtbl[2]) {
        GuestCallFp fp;
        ((GuestStreamEnd)vtbl[2])(a->com);
    }
}

static void FAUDIOCALL vc_on_error(FAudioVoiceCallback* cb, void* buffer,
                                   u32 error) {
    HostCallbackScope scope;
    VoiceCallbackAdapter* a = (VoiceCallbackAdapter*)cb;
    void** vtbl = com_vtbl((void*)a->com);
    if (vtbl && vtbl[6]) {
        GuestCallFp fp;
        ((GuestVoiceError)vtbl[6])(a->com, buffer, error);
    }
}

static void FAUDIOCALL vc_on_processing_pass_end(FAudioVoiceCallback* cb) {
    HostCallbackScope scope;
    VoiceCallbackAdapter* a = (VoiceCallbackAdapter*)cb;
    void** vtbl = com_vtbl((void*)a->com);
    if (vtbl && vtbl[1]) {
        GuestCallFp fp;
        ((GuestPassEnd)vtbl[1])(a->com);
    }
}

static void FAUDIOCALL vc_on_processing_pass_start(FAudioVoiceCallback* cb,
                                                   u32 bytes) {
    HostCallbackScope scope;
    VoiceCallbackAdapter* a = (VoiceCallbackAdapter*)cb;
    void** vtbl = com_vtbl((void*)a->com);
    if (vtbl && vtbl[0]) {
        GuestCallFp fp;
        ((GuestPassStart)vtbl[0])(a->com, bytes);
    }
}

static FAudioVoiceCallback* wrap_voice_callback(void* com) {
    if (!com)
        return nullptr;
    VoiceCallbackAdapter* a = (VoiceCallbackAdapter*)calloc(1, sizeof(*a));
    if (!a)
        return nullptr;
    a->cb.OnBufferEnd = vc_on_buffer_end;
    a->cb.OnBufferStart = vc_on_buffer_start;
    a->cb.OnLoopEnd = vc_on_loop_end;
    a->cb.OnStreamEnd = vc_on_stream_end;
    a->cb.OnVoiceError = vc_on_error;
    a->cb.OnVoiceProcessingPassEnd = vc_on_processing_pass_end;
    a->cb.OnVoiceProcessingPassStart = vc_on_processing_pass_start;
    a->com = com;
    return &a->cb;
}

// --- IXAudio2EngineCallback -> FAudioEngineCallback ------------------------

static void FAUDIOCALL ec_on_critical_error(FAudioEngineCallback* cb, u32 error) {
    HostCallbackScope scope;
    EngineCallbackAdapter* a = (EngineCallbackAdapter*)cb;
    void** vtbl = com_vtbl((void*)a->com);
    if (vtbl && vtbl[2]) {
        GuestCallFp fp;
        ((GuestEngineError)vtbl[2])(a->com, error);
    }
}

static void FAUDIOCALL ec_on_processing_pass_end(FAudioEngineCallback* cb) {
    HostCallbackScope scope;
    EngineCallbackAdapter* a = (EngineCallbackAdapter*)cb;
    void** vtbl = com_vtbl((void*)a->com);
    if (vtbl && vtbl[1]) {
        GuestCallFp fp;
        ((GuestPassEnd)vtbl[1])(a->com);
    }
}

static void FAUDIOCALL ec_on_processing_pass_start(FAudioEngineCallback* cb) {
    HostCallbackScope scope;
    EngineCallbackAdapter* a = (EngineCallbackAdapter*)cb;
    void** vtbl = com_vtbl((void*)a->com);
    if (vtbl && vtbl[0]) {
        GuestCallFp fp;
        ((GuestPassEnd)vtbl[0])(a->com);
    }
}

bool guid_eq(const GUID* a, const GUID* b) {
    return a && b && memcmp(a, b, sizeof(GUID)) == 0;
}

// --- XAPO COM wrapper ------------------------------------------------------
//
// CoCreateInstance/CreateFX return COM IXAPO pointers to the game, but FAudio
// effect chains take its struct-of-function-pointers FAPO. Handing the game a
// bare FAPO made its Release() read the first FAPO function pointer as a
// vtable and jump into data (Call of Juarez: Gunslinger). Wrap every FAPO we
// export and unwrap it when a chain is passed back to FAudio.

const GUID IID_IXAPO_ = {0xA410B984, 0x9839, 0x4819,
                         {0xA0, 0xBE, 0x28, 0x56, 0xAE, 0x6B, 0x3A, 0xDB}};
const GUID IID_IXAPO27_ = {0xA90BC001, 0xE897, 0xE897,
                           {0x55, 0xE4, 0x9E, 0x47, 0x00, 0x00, 0x00, 0x00}};
const GUID IID_IXAPOParameters_ = {0x26D95C66, 0x80F2, 0x499A,
                                   {0xAD, 0x54, 0x5A, 0xE7, 0xF0, 0x1C, 0x6D, 0x98}};
const GUID IID_IXAPOParameters27_ = {0xA90BC001, 0xE897, 0xE897,
                                     {0x55, 0xE4, 0x9E, 0x47, 0x00, 0x00, 0x00, 0x01}};

constexpr u32 kApoMagic = 0x4F504157u; // "WAPO"

struct ApoWrapper {
    void** vtbl;
    void** params_vtbl;
    FAPO* fapo;
    u32 refs;
    u32 magic;
};

u32 MEW4GAPI apo_AddRef(void* self) {
    return __atomic_add_fetch(&((ApoWrapper*)self)->refs, 1, __ATOMIC_RELAXED);
}

u32 MEW4GAPI apo_Release(void* self) {
    ApoWrapper* w = (ApoWrapper*)self;
    u32 refs = __atomic_sub_fetch(&w->refs, 1, __ATOMIC_ACQ_REL);
    if (refs == 0) {
        w->magic = 0;
        if (w->fapo)
            w->fapo->Release(w->fapo);
        free(w);
    }
    return refs;
}

i32 MEW4GAPI apo_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    ApoWrapper* w = (ApoWrapper*)self;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IXAPO_) ||
        guid_eq(iid, &IID_IXAPO27_)) {
        *out = w;
        apo_AddRef(w);
        return S_OK_;
    }
    if (guid_eq(iid, &IID_IXAPOParameters_) || guid_eq(iid, &IID_IXAPOParameters27_)) {
        *out = &w->params_vtbl;
        apo_AddRef(w);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

i32 MEW4GAPI apo_GetRegistrationProperties(void* self, void** props) {
    ApoWrapper* w = (ApoWrapper*)self;
    return (i32)w->fapo->GetRegistrationProperties(w->fapo,
                                                   (FAPORegistrationProperties**)props);
}

i32 MEW4GAPI apo_IsInputFormatSupported(void* self, const void* output,
                                       const void* input, void** supported) {
    ApoWrapper* w = (ApoWrapper*)self;
    return (i32)w->fapo->IsInputFormatSupported(
        w->fapo, (const FAudioWaveFormatEx*)output,
        (const FAudioWaveFormatEx*)input, (FAudioWaveFormatEx**)supported);
}

i32 MEW4GAPI apo_IsOutputFormatSupported(void* self, const void* input,
                                        const void* output, void** supported) {
    ApoWrapper* w = (ApoWrapper*)self;
    return (i32)w->fapo->IsOutputFormatSupported(
        w->fapo, (const FAudioWaveFormatEx*)input,
        (const FAudioWaveFormatEx*)output, (FAudioWaveFormatEx**)supported);
}

i32 MEW4GAPI apo_Initialize(void* self, const void* data, u32 size) {
    ApoWrapper* w = (ApoWrapper*)self;
    return (i32)w->fapo->Initialize(w->fapo, data, size);
}

void MEW4GAPI apo_Reset(void* self) {
    ApoWrapper* w = (ApoWrapper*)self;
    w->fapo->Reset(w->fapo);
}

i32 MEW4GAPI apo_LockForProcess(void* self, u32 in_count, const void* in,
                                u32 out_count, const void* out) {
    ApoWrapper* w = (ApoWrapper*)self;
    return (i32)w->fapo->LockForProcess(
        w->fapo, in_count, (const FAPOLockForProcessBufferParameters*)in,
        out_count, (const FAPOLockForProcessBufferParameters*)out);
}

void MEW4GAPI apo_UnlockForProcess(void* self) {
    ApoWrapper* w = (ApoWrapper*)self;
    w->fapo->UnlockForProcess(w->fapo);
}

void MEW4GAPI apo_Process(void* self, u32 in_count, const void* in, u32 out_count,
                          void* out, i32 enabled) {
    ApoWrapper* w = (ApoWrapper*)self;
    w->fapo->Process(w->fapo, in_count, (const FAPOProcessBufferParameters*)in,
                     out_count, (FAPOProcessBufferParameters*)out, enabled);
}

u32 MEW4GAPI apo_CalcInputFrames(void* self, u32 out_frames) {
    ApoWrapper* w = (ApoWrapper*)self;
    return w->fapo->CalcInputFrames(w->fapo, out_frames);
}

u32 MEW4GAPI apo_CalcOutputFrames(void* self, u32 in_frames) {
    ApoWrapper* w = (ApoWrapper*)self;
    return w->fapo->CalcOutputFrames(w->fapo, in_frames);
}

ApoWrapper* apo_from_params(void* self) {
    return (ApoWrapper*)((u8*)self - offsetof(ApoWrapper, params_vtbl));
}

i32 MEW4GAPI apo_params_QueryInterface(void* self, const GUID* iid, void** out) {
    return apo_QueryInterface(apo_from_params(self), iid, out);
}

u32 MEW4GAPI apo_params_AddRef(void* self) {
    return apo_AddRef(apo_from_params(self));
}

u32 MEW4GAPI apo_params_Release(void* self) {
    return apo_Release(apo_from_params(self));
}

void MEW4GAPI apo_params_SetParameters(void* self, const void* params, u32 size) {
    ApoWrapper* w = apo_from_params(self);
    w->fapo->SetParameters(w->fapo, params, size);
}

void MEW4GAPI apo_params_GetParameters(void* self, void* params, u32 size) {
    ApoWrapper* w = apo_from_params(self);
    w->fapo->GetParameters(w->fapo, params, size);
}

void* g_apo_vtbl[] = {
    (void*)&apo_QueryInterface, (void*)&apo_AddRef, (void*)&apo_Release,
    (void*)&apo_GetRegistrationProperties, (void*)&apo_IsInputFormatSupported,
    (void*)&apo_IsOutputFormatSupported, (void*)&apo_Initialize, (void*)&apo_Reset,
    (void*)&apo_LockForProcess, (void*)&apo_UnlockForProcess, (void*)&apo_Process,
    (void*)&apo_CalcInputFrames, (void*)&apo_CalcOutputFrames,
};

void* g_apo_params_vtbl[] = {
    (void*)&apo_params_QueryInterface, (void*)&apo_params_AddRef, (void*)&apo_params_Release,
    (void*)&apo_params_SetParameters, (void*)&apo_params_GetParameters,
};

void* apo_wrap(FAPO* fapo) {
    if (!fapo)
        return nullptr;
    ApoWrapper* w = (ApoWrapper*)calloc(1, sizeof(ApoWrapper));
    if (!w) {
        fapo->Release(fapo);
        return nullptr;
    }
    w->vtbl = g_apo_vtbl;
    w->params_vtbl = g_apo_params_vtbl;
    w->fapo = fapo;
    w->refs = 1;
    w->magic = kApoMagic;
    return w;
}

FAPO* apo_unwrap(void* p) {
    if (!p)
        return nullptr;
    ApoWrapper* w = (ApoWrapper*)p;
    if (w->magic == kApoMagic)
        return w->fapo;
    return (FAPO*)p;
}

// --- guest IXAPO -> FAPO adapter -------------------------------------------
//
// Effects implemented by the game itself (Chrome Engine ships a custom reverb
// APO) arrive as COM IXAPO objects. FAudio effect chains call the FAPO struct
// ABI instead, so translate every method back to the guest COM vtable.

constexpr u32 kGuestApoMagic = 0x4F504147u; // "GAPO"

struct GuestApoAdapter {
    FAPO fapo;
    void* com;
    void* params; // IXAPOParameters, or null
    u32 external_refs;
    u32 magic;
};

typedef i32(MEW4GAPI* GA_QueryInterface)(void*, const GUID*, void**);
typedef u32(MEW4GAPI* GA_AddRef)(void*);
typedef u32(MEW4GAPI* GA_Release)(void*);
typedef i32(MEW4GAPI* GA_GetRegistrationProperties)(void*, void**);
typedef i32(MEW4GAPI* GA_IsFormatSupported)(void*, const void*, const void*, void**);
typedef i32(MEW4GAPI* GA_Initialize)(void*, const void*, u32);
typedef void(MEW4GAPI* GA_Reset)(void*);
typedef i32(MEW4GAPI* GA_LockForProcess)(void*, u32, const void*, u32, const void*);
typedef void(MEW4GAPI* GA_UnlockForProcess)(void*);
typedef void(MEW4GAPI* GA_Process)(void*, u32, const void*, u32, void*, i32);
typedef u32(MEW4GAPI* GA_CalcFrames)(void*, u32);
typedef void(MEW4GAPI* GA_Params)(void*, const void*, u32);

static void** guest_vt(void* com) {
    return com ? *(void***)com : nullptr;
}

static GuestApoAdapter* guest_adapter(void* self) {
    return (GuestApoAdapter*)self;
}

static void guest_adapter_free(GuestApoAdapter* a) {
    if (!a)
        return;
    if (a->params) {
        void** pvt = guest_vt(a->params);
        if (pvt && pvt[2]) {
            GuestCallFp fp;
            ((GA_Release)pvt[2])(a->params);
        }
    }
    a->magic = 0;
    free(a);
}

static i32 FAPOCALL ga_AddRef(void* self) {
    HostCallbackScope scope;
    GuestApoAdapter* a = guest_adapter(self);
    void** vt = guest_vt(a->com);
    __atomic_add_fetch(&a->external_refs, 1, __ATOMIC_RELAXED);
    if (vt && vt[1]) {
        GuestCallFp fp;
        return (i32)((GA_AddRef)vt[1])(a->com);
    }
    return 1;
}

static i32 FAPOCALL ga_Release(void* self) {
    HostCallbackScope scope;
    GuestApoAdapter* a = guest_adapter(self);
    void** vt = guest_vt(a->com);
    u32 result = 0;
    if (vt && vt[2]) {
        GuestCallFp fp;
        result = ((GA_Release)vt[2])(a->com);
    }
    u32 old = __atomic_load_n(&a->external_refs, __ATOMIC_RELAXED);
    while (old > 0 && !__atomic_compare_exchange_n(&a->external_refs, &old, old - 1,
                                                   false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {}
    if (old == 1)
        guest_adapter_free(a);
    return (i32)result;
}

static u32 FAPOCALL ga_GetRegistrationProperties(void* self,
                                                 FAPORegistrationProperties** props) {
    HostCallbackScope scope;
    GuestApoAdapter* a = guest_adapter(self);
    void** vt = guest_vt(a->com);
    if (!vt || !vt[3])
        return 0x80004005u;
    void* guest_props = nullptr;
    u32 hr;
    {
        GuestCallFp fp;
        hr = (u32)((GA_GetRegistrationProperties)vt[3])(a->com, &guest_props);
    }
    if (hr != 0 || !guest_props) {
        if (props)
            *props = nullptr;
        return hr;
    }
    // FAudio is built against SDL3 and frees this block with its own allocator,
    // while CoTaskMemAlloc uses the runtime allocator. Copy and release the
    // guest allocation separately.
    if (props) {
        FAPORegistrationProperties* copy =
            (FAPORegistrationProperties*)malloc(sizeof(FAPORegistrationProperties));
        if (copy) {
            memcpy(copy, guest_props, sizeof(*copy));
            *props = copy;
        } else {
            *props = nullptr;
        }
    }
    CoTaskMemFree(guest_props);
    return props && !*props ? 0x8007000Eu : 0;
}

static u32 FAPOCALL ga_IsInputFormatSupported(void* self, const FAudioWaveFormatEx* out,
                                              const FAudioWaveFormatEx* in,
                                              FAudioWaveFormatEx** supported) {
    HostCallbackScope scope;
    GuestApoAdapter* a = guest_adapter(self);
    void** vt = guest_vt(a->com);
    if (!vt || !vt[4])
        return 0x80004005u;
    GuestCallFp fp;
    return (u32)((GA_IsFormatSupported)vt[4])(a->com, out, in, (void**)supported);
}

static u32 FAPOCALL ga_IsOutputFormatSupported(void* self, const FAudioWaveFormatEx* in,
                                               const FAudioWaveFormatEx* out,
                                               FAudioWaveFormatEx** supported) {
    HostCallbackScope scope;
    GuestApoAdapter* a = guest_adapter(self);
    void** vt = guest_vt(a->com);
    if (!vt || !vt[5])
        return 0x80004005u;
    GuestCallFp fp;
    return (u32)((GA_IsFormatSupported)vt[5])(a->com, in, out, (void**)supported);
}

static u32 FAPOCALL ga_Initialize(void* self, const void* data, u32 size) {
    HostCallbackScope scope;
    GuestApoAdapter* a = guest_adapter(self);
    void** vt = guest_vt(a->com);
    if (!vt || !vt[6])
        return 0x80004005u;
    GuestCallFp fp;
    return (u32)((GA_Initialize)vt[6])(a->com, data, size);
}

static void FAPOCALL ga_Reset(void* self) {
    HostCallbackScope scope;
    GuestApoAdapter* a = guest_adapter(self);
    void** vt = guest_vt(a->com);
    if (vt && vt[7]) {
        GuestCallFp fp;
        ((GA_Reset)vt[7])(a->com);
    }
}

static u32 FAPOCALL ga_LockForProcess(void* self, u32 in_count, const void* in,
                                      u32 out_count, const void* out) {
    HostCallbackScope scope;
    GuestApoAdapter* a = guest_adapter(self);
    void** vt = guest_vt(a->com);
    if (!vt || !vt[8])
        return 0x80004005u;
    GuestCallFp fp;
    return (u32)((GA_LockForProcess)vt[8])(a->com, in_count, in, out_count, out);
}

static void FAPOCALL ga_UnlockForProcess(void* self) {
    HostCallbackScope scope;
    GuestApoAdapter* a = guest_adapter(self);
    void** vt = guest_vt(a->com);
    if (vt && vt[9]) {
        GuestCallFp fp;
        ((GA_UnlockForProcess)vt[9])(a->com);
    }
}

static void FAPOCALL ga_Process(void* self, u32 in_count, const void* in,
                                u32 out_count, void* out, i32 enabled) {
    HostCallbackScope scope;
    GuestApoAdapter* a = guest_adapter(self);
    void** vt = guest_vt(a->com);
    if (vt && vt[10]) {
        GuestCallFp fp;
        ((GA_Process)vt[10])(a->com, in_count, in, out_count, out, enabled);
    }
}

static u32 FAPOCALL ga_CalcInputFrames(void* self, u32 out_frames) {
    HostCallbackScope scope;
    GuestApoAdapter* a = guest_adapter(self);
    void** vt = guest_vt(a->com);
    if (vt && vt[11]) {
        GuestCallFp fp;
        return ((GA_CalcFrames)vt[11])(a->com, out_frames);
    }
    return out_frames;
}

static u32 FAPOCALL ga_CalcOutputFrames(void* self, u32 in_frames) {
    HostCallbackScope scope;
    GuestApoAdapter* a = guest_adapter(self);
    void** vt = guest_vt(a->com);
    if (vt && vt[12]) {
        GuestCallFp fp;
        return ((GA_CalcFrames)vt[12])(a->com, in_frames);
    }
    return in_frames;
}

static void FAPOCALL ga_SetParameters(void* self, const void* data, u32 size) {
    HostCallbackScope scope;
    GuestApoAdapter* a = guest_adapter(self);
    void** vt = guest_vt(a->params);
    if (vt && vt[3]) {
        GuestCallFp fp;
        ((GA_Params)vt[3])(a->params, data, size);
    }
}

static void FAPOCALL ga_GetParameters(void* self, void* data, u32 size) {
    HostCallbackScope scope;
    GuestApoAdapter* a = guest_adapter(self);
    void** vt = guest_vt(a->params);
    if (vt && vt[4]) {
        GuestCallFp fp;
        ((GA_Params)vt[4])(a->params, data, size);
    }
}

static FAPO* guest_apo_wrap(void* com) {
    if (!com || (uptr)com < 0x10000)
        return nullptr;
    void** vt = guest_vt(com);
    if (!vt || (uptr)vt < 0x10000)
        return nullptr;

    GuestApoAdapter* a = (GuestApoAdapter*)calloc(1, sizeof(GuestApoAdapter));
    if (!a)
        return nullptr;
    a->fapo.AddRef = &ga_AddRef;
    a->fapo.Release = &ga_Release;
    a->fapo.GetRegistrationProperties = &ga_GetRegistrationProperties;
    a->fapo.IsInputFormatSupported = &ga_IsInputFormatSupported;
    a->fapo.IsOutputFormatSupported = &ga_IsOutputFormatSupported;
    a->fapo.Initialize = &ga_Initialize;
    a->fapo.Reset = &ga_Reset;
    a->fapo.LockForProcess = (LockForProcessFunc)&ga_LockForProcess;
    a->fapo.UnlockForProcess = &ga_UnlockForProcess;
    a->fapo.Process = (ProcessFunc)&ga_Process;
    a->fapo.CalcInputFrames = &ga_CalcInputFrames;
    a->fapo.CalcOutputFrames = &ga_CalcOutputFrames;
    a->fapo.SetParameters = &ga_SetParameters;
    a->fapo.GetParameters = &ga_GetParameters;
    a->com = com;
    a->external_refs = 0;
    a->magic = kGuestApoMagic;
    if (vt[0]) {
        void* params = nullptr;
        GuestCallFp fp;
        if (((GA_QueryInterface)vt[0])(com, &IID_IXAPOParameters_, &params) == 0 ||
            ((GA_QueryInterface)vt[0])(com, &IID_IXAPOParameters27_, &params) == 0)
            a->params = params;
    }
    return &a->fapo;
}

static FAPO* effect_to_fapo(void* p) {
    if (!p)
        return nullptr;
    ApoWrapper* w = (ApoWrapper*)p;
    if (w->magic == kApoMagic)
        return w->fapo;
    return guest_apo_wrap(p);
}

static FAudioVoice* unwrap_voice(void* voice) {
    return voice ? ((VoiceObj*)voice)->voice : nullptr;
}

// IXAudio2 common methods
u32 MEW4GAPI xa2_AddRef(void* self) {
    return __atomic_add_fetch(&((XAudio2Obj*)self)->refs, 1, __ATOMIC_RELAXED);
}

static mew4g_mutex_t g_xa2_cb_lock = MEW4G_MUTEX_INITIALIZER;

i32 MEW4GAPI xa2_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    XAudio2Obj* obj = (XAudio2Obj*)self;
    bool match = guid_eq(iid, &IID_IUnknown_) ||
                 (obj->legacy ? guid_eq(iid, &IID_IXAudio2_)
                              : (guid_eq(iid, &IID_IXAudio28_) || guid_eq(iid, &IID_IXAudio29_)));
    if (match) {
        *out = self;
        xa2_AddRef(self);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

u32 MEW4GAPI xa2_Release(void* self) {
    XAudio2Obj* obj = (XAudio2Obj*)self;
    u32 refs = __atomic_sub_fetch(&obj->refs, 1, __ATOMIC_ACQ_REL);
    if (refs == 0) {
        mew4g_mutex_lock(&g_xa2_cb_lock);
        EngineCallbackAdapter* list = obj->engine_callbacks;
        obj->engine_callbacks = nullptr;
        mew4g_mutex_unlock(&g_xa2_cb_lock);
        while (list) {
            EngineCallbackAdapter* adapter = list;
            list = adapter->next;
            if (obj->audio)
                FAudio_UnregisterForCallbacks(obj->audio, &adapter->cb);
            free(adapter);
        }
        if (obj->audio)
            FAudio_Release(obj->audio);
        free(obj);
    }
    return refs;
}

i32 MEW4GAPI xa2_RegisterForCallbacks(void* self, void* callback) {
    XAudio2Obj* obj = (XAudio2Obj*)self;
    if (!callback)
        return E_POINTER_;
    EngineCallbackAdapter* adapter = (EngineCallbackAdapter*)calloc(1, sizeof(*adapter));
    if (!adapter)
        return (i32)0x8007000Eu;
    adapter->cb.OnCriticalError = ec_on_critical_error;
    adapter->cb.OnProcessingPassEnd = ec_on_processing_pass_end;
    adapter->cb.OnProcessingPassStart = ec_on_processing_pass_start;
    adapter->com = callback;
    mew4g_mutex_lock(&g_xa2_cb_lock);
    u32 hr = FAudio_RegisterForCallbacks(obj->audio, &adapter->cb);
    if (hr != 0) {
        mew4g_mutex_unlock(&g_xa2_cb_lock);
        free(adapter);
        return (i32)hr;
    }
    adapter->next = obj->engine_callbacks;
    obj->engine_callbacks = adapter;
    mew4g_mutex_unlock(&g_xa2_cb_lock);
    return S_OK_;
}

void MEW4GAPI xa2_UnregisterForCallbacks(void* self, void* callback) {
    XAudio2Obj* obj = (XAudio2Obj*)self;
    EngineCallbackAdapter* removed = nullptr;
    mew4g_mutex_lock(&g_xa2_cb_lock);
    EngineCallbackAdapter** link = &obj->engine_callbacks;
    while (*link) {
        EngineCallbackAdapter* adapter = *link;
        if (adapter->com == callback) {
            *link = adapter->next;
            removed = adapter;
            break;
        }
        link = &adapter->next;
    }
    mew4g_mutex_unlock(&g_xa2_cb_lock);
    if (removed) {
        if (obj->audio)
            FAudio_UnregisterForCallbacks(obj->audio, &removed->cb);
        free(removed);
    }
}

void* voice_create(FAudioVoice* voice, XAudio2Obj* owner, void** vtbl,
                   void* callback_adapter) {
    VoiceObj* obj = (VoiceObj*)calloc(1, sizeof(VoiceObj));
    if (!obj) {
        FAudioVoice_DestroyVoice(voice);
        free(callback_adapter);
        return nullptr;
    }
    obj->vtbl = vtbl;
    obj->voice = voice;
    obj->owner = owner;
    obj->callback_adapter = callback_adapter;
    // Keep the engine alive for as long as the guest holds this voice. Without
    // this, releasing XAudio2 first makes FAudio destroy its voices internally
    // (FAudio_Release at refcount 0), leaving obj->voice dangling.
    if (owner)
        xa2_AddRef(owner);
    return obj;
}

i32 MEW4GAPI xa2_CreateSourceVoice(void* self, void** out, const void* format,
                                 u32 flags, float max_ratio, void* callback,
                                 const void* sends, const void* effect_chain) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    FAudioVoiceCallback* wrapped = wrap_voice_callback(callback);
    if (callback && !wrapped)
        return (i32)0x8007000Eu;
    FAudioSourceVoice* voice = nullptr;
    if (!chain_supported(effect_chain))
        effect_chain = nullptr;
    u32 hr = FAudio_CreateSourceVoice(((XAudio2Obj*)self)->audio, &voice,
                                      (const FAudioWaveFormatEx*)format, flags,
                                      max_ratio, wrapped,
                                      normalize_sends(sends, ((XAudio2Obj*)self)->old),
                                      normalize_effect_chain(effect_chain));
    effect_chain_done();
    if (hr != 0) {
        free(wrapped);
        return (i32)hr;
    }
    extern void* g_source_vtbl[];
    extern void* g_source27_vtbl[];
    extern void* g_source22_vtbl[];
    XAudio2Obj* owner = (XAudio2Obj*)self;
    *out = voice_create((FAudioVoice*)voice, owner,
                        owner->old ? g_source22_vtbl : owner->legacy ? g_source27_vtbl : g_source_vtbl,
                        wrapped);
    if (!*out)
        return (i32)0x8007000Eu;
    if (effect_chain)
        ((VoiceObj*)*out)->effect_count = ((const FAudioEffectChain*)effect_chain)->EffectCount;
    return S_OK_;
}

i32 MEW4GAPI xa2_CreateSubmixVoice(void* self, void** out, u32 channels, u32 rate,
                                 u32 flags, u32 stage, const void* sends,
                                 const void* effect_chain) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    FAudioSubmixVoice* voice = nullptr;
    if (!chain_supported(effect_chain))
        effect_chain = nullptr;
    u32 hr = FAudio_CreateSubmixVoice(((XAudio2Obj*)self)->audio, &voice, channels,
                                      rate, flags, stage, normalize_sends(sends, ((XAudio2Obj*)self)->old),
                                      normalize_effect_chain(effect_chain));
    effect_chain_done();
    if (hr != 0)
        return (i32)hr;
    extern void* g_submix_vtbl[];
    extern void* g_voice22_vtbl[];
    *out = voice_create((FAudioVoice*)voice, (XAudio2Obj*)self,
                        ((XAudio2Obj*)self)->old ? g_voice22_vtbl : g_submix_vtbl, nullptr);
    if (!*out)
        return (i32)0x8007000Eu;
    if (effect_chain)
        ((VoiceObj*)*out)->effect_count = ((const FAudioEffectChain*)effect_chain)->EffectCount;
    return S_OK_;
}

i32 MEW4GAPI xa2_CreateMasteringVoice(void* self, void** out, u32 channels, u32 rate,
                                    u32 flags, const u16* device_id,
                                    const void* effect_chain, u32 category) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    FAudioMasteringVoice* voice = nullptr;
    if (!chain_supported(effect_chain))
        effect_chain = nullptr;
    u32 hr = FAudio_CreateMasteringVoice8(((XAudio2Obj*)self)->audio, &voice, channels,
                                          rate, flags, (u16*)device_id,
                                          normalize_effect_chain(effect_chain),
                                          (FAudioStreamCategory)category);
    effect_chain_done();
    if (hr != 0)
        return (i32)hr;
    extern void* g_master_vtbl[];
    extern void* g_voice22_vtbl[];
    *out = voice_create((FAudioVoice*)voice, (XAudio2Obj*)self,
                        ((XAudio2Obj*)self)->old ? g_voice22_vtbl : g_master_vtbl, nullptr);
    if (!*out)
        return (i32)0x8007000Eu;
    if (effect_chain)
        ((VoiceObj*)*out)->effect_count = ((const FAudioEffectChain*)effect_chain)->EffectCount;
    return S_OK_;
}

i32 MEW4GAPI xa27_CreateMasteringVoice(void* self, void** out, u32 channels, u32 rate,
                                     u32 flags, u32 device_index, const void* effect_chain) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    FAudioMasteringVoice* voice = nullptr;
    if (!chain_supported(effect_chain))
        effect_chain = nullptr;
    u32 hr = FAudio_CreateMasteringVoice(((XAudio2Obj*)self)->audio, &voice, channels,
                                         rate, flags, device_index,
                                         normalize_effect_chain(effect_chain));
    effect_chain_done();
    if (hr != 0)
        return (i32)hr;
    extern void* g_master_vtbl[];
    extern void* g_voice22_vtbl[];
    *out = voice_create((FAudioVoice*)voice, (XAudio2Obj*)self,
                        ((XAudio2Obj*)self)->old ? g_voice22_vtbl : g_master_vtbl, nullptr);
    if (!*out)
        return (i32)0x8007000Eu;
    if (effect_chain)
        ((VoiceObj*)*out)->effect_count = ((const FAudioEffectChain*)effect_chain)->EffectCount;
    return S_OK_;
}

i32 MEW4GAPI xa2_StartEngine(void* self) {
    HostCallFp fp;
    return (i32)FAudio_StartEngine(((XAudio2Obj*)self)->audio);
}

void MEW4GAPI xa2_StopEngine(void* self) {
    HostCallFp fp;
    FAudio_StopEngine(((XAudio2Obj*)self)->audio);
}

i32 MEW4GAPI xa2_CommitChanges(void* self, u32 operation_set) {
    HostCallFp fp;
    // IXAudio2::CommitChanges takes an operation set. FAudio's deprecated
    // FAudio_CommitChanges prints a "your program is about to break" warning
    // on every call; FAudio_CommitOperationSet is the supported entry point.
    // XAUDIO2_COMMIT_ALL and XAUDIO2_COMMIT_NOW are both 0, matching
    // FAUDIO_COMMIT_ALL.
    return (i32)FAudio_CommitOperationSet(((XAudio2Obj*)self)->audio, operation_set);
}

void MEW4GAPI xa2_GetPerformanceData(void* self, void* data) {
    HostCallFp fp;
    FAudioPerformanceData temp = {};
    FAudio_GetPerformanceData(((XAudio2Obj*)self)->audio, &temp);
    if (((XAudio2Obj*)self)->performance22) {
        // 2.2 has TotalSubmixVoiceCount instead of the resampler/matrix counts.
        u32* out = (u32*)data;
        memcpy(out, &temp, 12 * sizeof(u32));
        out[12] = temp.ActiveSubmixVoiceCount;
        out[13] = temp.ActiveXmaSourceVoices;
        out[14] = temp.ActiveXmaStreams;
    } else {
        memcpy(data, &temp, sizeof(temp));
    }
}

void MEW4GAPI xa2_SetDebugConfiguration(void* self, const void* config, void* reserved) {
    FAudio_SetDebugConfiguration(((XAudio2Obj*)self)->audio,
                                 (FAudioDebugConfiguration*)config, reserved);
}

i32 MEW4GAPI xa27_GetDeviceCount(void* self, u32* count) {
    HostCallFp fp;
    if (!count)
        return E_POINTER_;
    return (i32)FAudio_GetDeviceCount(((XAudio2Obj*)self)->audio, count);
}

i32 MEW4GAPI xa27_GetDeviceDetails(void* self, u32 index, void* details) {
    HostCallFp fp;
    if (!details)
        return E_POINTER_;
    return (i32)FAudio_GetDeviceDetails(((XAudio2Obj*)self)->audio, index,
                                        (FAudioDeviceDetails*)details);
}

i32 MEW4GAPI xa27_Initialize(void* self, u32 flags, u32 processor) {
    HostCallFp fp;
    return (i32)FAudio_Initialize(((XAudio2Obj*)self)->audio, flags, processor);
}

// IXAudio2Voice methods
void MEW4GAPI voice_GetVoiceDetails(void* self, void* details) {
    VoiceObj* v = (VoiceObj*)self;
    FAudioVoiceDetails temp = {};
    FAudioVoice_GetVoiceDetails(v->voice, &temp);
    u32* out = (u32*)details;
    if (v->owner && !v->owner->legacy) {
        // XAudio 2.8/2.9 XAUDIO2_VOICE_DETAILS has ActiveFlags at offset 4.
        out[0] = temp.CreationFlags;
        out[1] = temp.ActiveFlags;
        out[2] = temp.InputChannels;
        out[3] = temp.InputSampleRate;
    } else {
        out[0] = temp.CreationFlags;
        out[1] = temp.InputChannels;
        out[2] = temp.InputSampleRate;
    }
}

i32 MEW4GAPI voice_SetOutputVoices(void* self, const void* sends) {
    HostCallFp fp;
    VoiceObj* v = (VoiceObj*)self;
    if (!v)
        return E_POINTER_;
    bool old = v->owner && v->owner->old;
    return (i32)FAudioVoice_SetOutputVoices(v->voice, normalize_sends(sends, old));
}

// XAudio2 accepts an empty chain as "no effects". FAudio computes the last
// descriptor as EffectCount-1 without checking zero, so an empty chain made it
// read pEffectDescriptors-4 and fault. An empty chain is equivalent to NULL
// (no effects, output channels equal input channels).
//
// Chain descriptors also have to be rebuilt: the game holds COM IXAPO
// wrappers, FAudio needs the underlying FAPO pointers.
struct ConvertedChain {
    FAudioEffectChain chain;
    FAudioEffectDescriptor desc[64];
    FAPO* temporary[64];
    u32 temporary_count;
};

struct ConvertedSends {
    FAudioVoiceSends sends;
    FAudioSendDescriptor desc[64];
};

static thread_local ConvertedChain g_converted_chain;
static thread_local ConvertedSends g_converted_sends;

// XAudio2 send descriptors reference IXAudio2Voice interface wrappers; FAudio
// needs its own FAudioVoice pointers. Passing the wrappers through made FAudio
// read voice fields at the wrong offsets and allocate garbage matrices.
static const FAudioVoiceSends* normalize_sends(const void* sends, bool old) {
    const FAudioVoiceSends* s = (const FAudioVoiceSends*)sends;
    if (!s)
        return nullptr;
    u32 n = s->SendCount > 64 ? 64 : s->SendCount;
    if (n > 0 && !s->pSends)
        n = 0;
    g_converted_sends.sends.SendCount = n;
    g_converted_sends.sends.pSends = g_converted_sends.desc;
    for (u32 i = 0; i < n; i++) {
        VoiceObj* v;
        if (old) {
            v = ((VoiceObj* const*)s->pSends)[i];
            g_converted_sends.desc[i].Flags = 0;
        } else {
            g_converted_sends.desc[i] = s->pSends[i];
            v = (VoiceObj*)s->pSends[i].pOutputVoice;
        }
        g_converted_sends.desc[i].pOutputVoice = v ? v->voice : nullptr;
    }
    return &g_converted_sends.sends;
}

bool guest_range_mapped(const void* p, u32 len);

// An effect the game implements itself (a guest IXAPO) is passed to FAudio as
// the COM object itself, so its vtable has to be readable before it is wrapped.
static bool guest_apo_ok(const void* p) {
    if (!p || !guest_range_mapped(p, sizeof(void*)))
        return false;
    void** vt = *(void***)p;
    if (!vt || (uptr)vt < 0x10000 || !guest_range_mapped(vt, 3 * sizeof(void*)))
        return false;
    for (u32 i = 0; i < 3; i++) {
        if (!vt[i])
            return false;
    }
    return true;
}

static bool chain_supported(const void* chain) {
    const FAudioEffectChain* c = (const FAudioEffectChain*)chain;
    if (!c)
        return true;
    if (c->EffectCount > 64)
        return false;
    if (c->EffectCount && !c->pEffectDescriptors)
        return false;
    for (u32 i = 0; i < c->EffectCount; i++) {
        void* pe = (void*)c->pEffectDescriptors[i].pEffect;
        // FAudio dereferences every descriptor's pEffect while locking the
        // chain. A null or unmapped entry must not be treated as a supported FAPO.
        if (!pe || (uptr)pe < 0x10000)
            return false;
        // A pointer that came from CoCreateInstance/CreateFX is one of our
        // wrappers; anything else is a guest IXAPO, which the chain accepts
        // too now that guest_apo_wrap bridges it.
        if (guest_range_mapped(pe, sizeof(ApoWrapper)) &&
            ((ApoWrapper*)pe)->magic == kApoMagic) {
            if (!((ApoWrapper*)pe)->fapo)
                return false;
            continue;
        }
        if (!guest_apo_ok(pe))
            return false;
    }
    return true;
}

static const FAudioEffectChain* normalize_effect_chain(const void* chain) {
    const FAudioEffectChain* c = (const FAudioEffectChain*)chain;
    g_converted_chain.temporary_count = 0;
    if (!c || c->EffectCount == 0 || c->EffectCount > 64 || !c->pEffectDescriptors)
        return nullptr;
    u32 n = c->EffectCount;
    g_converted_chain.chain.EffectCount = n;
    g_converted_chain.chain.pEffectDescriptors = g_converted_chain.desc;
    for (u32 i = 0; i < n; i++) {
        g_converted_chain.desc[i] = c->pEffectDescriptors[i];
        void* pe = (void*)c->pEffectDescriptors[i].pEffect;
        if (guest_range_mapped(pe, sizeof(ApoWrapper)) &&
            ((ApoWrapper*)pe)->magic == kApoMagic) {
            g_converted_chain.desc[i].pEffect = ((ApoWrapper*)pe)->fapo;
            continue;
        }
        FAPO* fapo = effect_to_fapo(pe);
        if (!fapo)
            return nullptr;
        // Record the adapter so effect_chain_done can discard it when FAudio
        // rejected the chain before retaining it.
        if (g_converted_chain.temporary_count <
            (u32)ARRAY_SIZE(g_converted_chain.temporary))
            g_converted_chain.temporary[g_converted_chain.temporary_count++] = fapo;
        g_converted_chain.desc[i].pEffect = fapo;
    }
    return &g_converted_chain.chain;
}

// FAudio AddRefs every effect while copying the chain, so the temporary guest
// adapters can be released as soon as the call returns.
static void effect_chain_done(void) {
    // Adapters that FAudio did not retain (validation failed before AddRef)
    // have no external references and can be discarded. Retained adapters free
    // themselves when the voice releases the chain.
    for (u32 i = 0; i < g_converted_chain.temporary_count; i++) {
        GuestApoAdapter* a = (GuestApoAdapter*)g_converted_chain.temporary[i];
        if (__atomic_load_n(&a->external_refs, __ATOMIC_ACQUIRE) == 0)
            guest_adapter_free(a);
    }
    g_converted_chain.temporary_count = 0;
}

i32 MEW4GAPI voice_SetEffectChain(void* self, const void* chain) {
    HostCallFp fp;
    if (!self)
        return E_POINTER_;
    const FAudioEffectChain* c = (const FAudioEffectChain*)chain;
    // A chain must contain at least one effect; XAudio2 rejects an empty
    // chain with E_INVALIDARG. FAudio would index descriptor[-1].
    if (c && c->EffectCount == 0)
        return E_INVALIDARG_;
    if (c && !chain_supported(chain))
        return E_INVALIDARG_;
    i32 hr = (i32)FAudioVoice_SetEffectChain(((VoiceObj*)self)->voice,
                                             normalize_effect_chain(chain));
    effect_chain_done();
    if (hr == 0)
        __atomic_store_n(&((VoiceObj*)self)->effect_count, c ? c->EffectCount : 0,
                         __ATOMIC_RELEASE);
    return hr;
}

i32 MEW4GAPI voice_EnableEffect(void* self, u32 index, u32 operation_set) {
    HostCallFp fp;
    if (!self || index >= __atomic_load_n(&((VoiceObj*)self)->effect_count, __ATOMIC_ACQUIRE))
        return XAUDIO2_E_INVALID_CALL_;
    return (i32)FAudioVoice_EnableEffect(((VoiceObj*)self)->voice, index, operation_set);
}

i32 MEW4GAPI voice_DisableEffect(void* self, u32 index, u32 operation_set) {
    HostCallFp fp;
    if (!self || index >= __atomic_load_n(&((VoiceObj*)self)->effect_count, __ATOMIC_ACQUIRE))
        return XAUDIO2_E_INVALID_CALL_;
    return (i32)FAudioVoice_DisableEffect(((VoiceObj*)self)->voice, index, operation_set);
}

void MEW4GAPI voice_GetEffectState(void* self, u32 index, i32* enabled) {
    if (enabled)
        *enabled = 0;
    if (!self || index >= __atomic_load_n(&((VoiceObj*)self)->effect_count, __ATOMIC_ACQUIRE))
        return;
    FAudioVoice_GetEffectState(((VoiceObj*)self)->voice, index, enabled);
}

i32 MEW4GAPI voice_SetEffectParameters(void* self, u32 index, const void* params,
                                     u32 size, u32 operation_set) {
    HostCallFp fp;
    if (!self || index >= __atomic_load_n(&((VoiceObj*)self)->effect_count, __ATOMIC_ACQUIRE))
        return XAUDIO2_E_INVALID_CALL_;
    return (i32)FAudioVoice_SetEffectParameters(((VoiceObj*)self)->voice, index,
                                                params, size, operation_set);
}

i32 MEW4GAPI voice_GetEffectParameters(void* self, u32 index, void* params, u32 size) {
    HostCallFp fp;
    if (!self || index >= __atomic_load_n(&((VoiceObj*)self)->effect_count, __ATOMIC_ACQUIRE))
        return XAUDIO2_E_INVALID_CALL_;
    return (i32)FAudioVoice_GetEffectParameters(((VoiceObj*)self)->voice, index,
                                                params, size);
}

i32 MEW4GAPI voice_SetFilterParameters(void* self, const void* params, u32 operation_set) {
    HostCallFp fp;
    return (i32)FAudioVoice_SetFilterParameters(((VoiceObj*)self)->voice,
                                                (const FAudioFilterParameters*)params,
                                                operation_set);
}

void MEW4GAPI voice_GetFilterParameters(void* self, void* params) {
    FAudioVoice_GetFilterParameters(((VoiceObj*)self)->voice,
                                    (FAudioFilterParameters*)params);
}

i32 MEW4GAPI voice_SetOutputFilterParameters(void* self, void* destination,
                                           const void* params, u32 operation_set) {
    HostCallFp fp;
    return (i32)FAudioVoice_SetOutputFilterParameters(((VoiceObj*)self)->voice,
        unwrap_voice(destination), (const FAudioFilterParameters*)params, operation_set);
}

void MEW4GAPI voice_GetOutputFilterParameters(void* self, void* destination, void* params) {
    FAudioVoice_GetOutputFilterParameters(((VoiceObj*)self)->voice,
        unwrap_voice(destination), (FAudioFilterParameters*)params);
}

i32 MEW4GAPI voice_SetVolume(void* self, float volume, u32 operation_set) {
    HostCallFp fp;
    return (i32)FAudioVoice_SetVolume(((VoiceObj*)self)->voice, volume, operation_set);
}

void MEW4GAPI voice_GetVolume(void* self, float* volume) {
    FAudioVoice_GetVolume(((VoiceObj*)self)->voice, volume);
}

i32 MEW4GAPI voice_SetChannelVolumes(void* self, u32 channels, const float* volumes,
                                   u32 operation_set) {
    HostCallFp fp;
    return (i32)FAudioVoice_SetChannelVolumes(((VoiceObj*)self)->voice, channels,
                                              volumes, operation_set);
}

void MEW4GAPI voice_GetChannelVolumes(void* self, u32 channels, float* volumes) {
    FAudioVoice_GetChannelVolumes(((VoiceObj*)self)->voice, channels, volumes);
}

i32 MEW4GAPI voice_SetOutputMatrix(void* self, void* destination, u32 source_channels,
                                 u32 dest_channels, const float* matrix, u32 operation_set) {
    HostCallFp fp;
    return (i32)FAudioVoice_SetOutputMatrix(((VoiceObj*)self)->voice,
        unwrap_voice(destination), source_channels, dest_channels, matrix, operation_set);
}

void MEW4GAPI voice_GetOutputMatrix(void* self, void* destination, u32 source_channels,
                                  u32 dest_channels, float* matrix) {
    FAudioVoice_GetOutputMatrix(((VoiceObj*)self)->voice, unwrap_voice(destination),
                                source_channels, dest_channels, matrix);
}

void MEW4GAPI voice_DestroyVoice(void* self) {
    HostCallFp fp;
    VoiceObj* obj = (VoiceObj*)self;
    if (!obj)
        return;
    FAudioVoice_DestroyVoice(obj->voice);
    XAudio2Obj* owner = obj->owner;
    free(obj->callback_adapter);
    free(obj);
    if (owner)
        xa2_Release(owner);
}

// IXAudio2SourceVoice methods
i32 MEW4GAPI src_Start(void* self, u32 flags, u32 operation_set) {
    HostCallFp fp;
    return (i32)FAudioSourceVoice_Start(((VoiceObj*)self)->voice, flags, operation_set);
}

i32 MEW4GAPI src_Stop(void* self, u32 flags, u32 operation_set) {
    HostCallFp fp;
    return (i32)FAudioSourceVoice_Stop(((VoiceObj*)self)->voice, flags, operation_set);
}

// XAudio2 makes the client own a submitted buffer's memory until OnBufferEnd,
// and this mixer runs on the SDL audio thread, walking that memory in the
// sample-format conversion. A client that submits a pointer it does not own, or
// a length past the end of its allocation, therefore faults inside FAudio's
// conversion instead of anywhere that names the caller. Check that every page
// of the range is mapped before it reaches the voice: an unmapped page is
// exactly what the mixer would read.
bool guest_range_mapped(const void* p, u32 len) {
    if (!p || !len)
        return false;
    uptr addr = (uptr)p;
    if (addr + (uptr)(len - 1) < addr)
        return false;
    constexpr uptr PAGE = 0x1000;
    const uptr first = addr & ~(PAGE - 1);
    const uptr last = (addr + (uptr)(len - 1)) & ~(PAGE - 1);
    uptr pages = (last - first) / PAGE + 1;
    // Large buffers only need their ends and a sample of the middle: a bogus
    // pointer fails on the first page, an overrun fails on the last.
    uptr step = pages > 8 ? (pages - 1) / 8 : 1;
    for (uptr i = 0; i < pages; i += step) {
        unsigned char vec = 0;
        if (mincore((void*)(first + i * PAGE), PAGE, &vec) != 0)
            return false;
        if (i == pages - 1)
            break;
    }
    {
        unsigned char vec = 0;
        if (mincore((void*)last, PAGE, &vec) != 0)
            return false;
    }
    return true;
}

i32 MEW4GAPI src_SubmitSourceBuffer(void* self, const void* buffer, const void* wma) {
    HostCallFp fp;
    const FAudioBuffer* buf = (const FAudioBuffer*)buffer;
    if (buf && !wma && buf->pAudioData && buf->AudioBytes &&
        !guest_range_mapped(buf->pAudioData, (u32)buf->AudioBytes)) {
        static bool warned = false;
        if (!__atomic_exchange_n(&warned, true, __ATOMIC_RELAXED)) {
            LOG_WARN("xaudio2: rejected %u-byte buffer at %p, range is not mapped",
                     (u32)buf->AudioBytes, (void*)buf->pAudioData);
        }
        // Reporting success for a buffer the voice never queued leaves a guest
        // waiting forever for OnBufferEnd; fail the submission instead.
        return E_INVALIDARG_;
    }
    return (i32)FAudioSourceVoice_SubmitSourceBuffer(((VoiceObj*)self)->voice,
        (const FAudioBuffer*)buffer, (const FAudioBufferWMA*)wma);
}

i32 MEW4GAPI src_FlushSourceBuffers(void* self) {
    HostCallFp fp;
    return (i32)FAudioSourceVoice_FlushSourceBuffers(((VoiceObj*)self)->voice);
}

i32 MEW4GAPI src_Discontinuity(void* self) {
    HostCallFp fp;
    return (i32)FAudioSourceVoice_Discontinuity(((VoiceObj*)self)->voice);
}

i32 MEW4GAPI src_ExitLoop(void* self, u32 operation_set) {
    HostCallFp fp;
    return (i32)FAudioSourceVoice_ExitLoop(((VoiceObj*)self)->voice, operation_set);
}

void MEW4GAPI src_GetState(void* self, void* state, u32 flags) {
    FAudioSourceVoice_GetState(((VoiceObj*)self)->voice, (FAudioVoiceState*)state, flags);
}

void MEW4GAPI src27_GetState(void* self, void* state) {
    FAudioSourceVoice_GetState(((VoiceObj*)self)->voice, (FAudioVoiceState*)state, 0);
}

i32 MEW4GAPI src_SetFrequencyRatio(void* self, float ratio, u32 operation_set) {
    HostCallFp fp;
    return (i32)FAudioSourceVoice_SetFrequencyRatio(((VoiceObj*)self)->voice,
                                                    ratio, operation_set);
}

void MEW4GAPI src_GetFrequencyRatio(void* self, float* ratio) {
    FAudioSourceVoice_GetFrequencyRatio(((VoiceObj*)self)->voice, ratio);
}

i32 MEW4GAPI src_SetSourceSampleRate(void* self, u32 rate) {
    HostCallFp fp;
    return (i32)FAudioSourceVoice_SetSourceSampleRate(((VoiceObj*)self)->voice, rate);
}

// IXAudio2MasteringVoice method
i32 MEW4GAPI master_GetChannelMask(void* self, u32* mask) {
    return (i32)FAudioMasteringVoice_GetChannelMask(((VoiceObj*)self)->voice, mask);
}

// Vtables

// XAudio2 2.2 and 2.3 predate per-output filters, so the later voice methods
// occupy different slots from their 2.7 counterparts.
#define XA22_VOICE_METHODS \
    (void*)&voice_GetVoiceDetails, (void*)&voice_SetOutputVoices, \
    (void*)&voice_SetEffectChain, (void*)&voice_EnableEffect, \
    (void*)&voice_DisableEffect, (void*)&voice_GetEffectState, \
    (void*)&voice_SetEffectParameters, (void*)&voice_GetEffectParameters, \
    (void*)&voice_SetFilterParameters, (void*)&voice_GetFilterParameters, \
    (void*)&voice_SetVolume, (void*)&voice_GetVolume, \
    (void*)&voice_SetChannelVolumes, (void*)&voice_GetChannelVolumes, \
    (void*)&voice_SetOutputMatrix, (void*)&voice_GetOutputMatrix, \
    (void*)&voice_DestroyVoice

void* g_voice22_vtbl[] = { XA22_VOICE_METHODS };
void* g_source22_vtbl[] = {
    XA22_VOICE_METHODS,
    (void*)&src_Start, (void*)&src_Stop, (void*)&src_SubmitSourceBuffer,
    (void*)&src_FlushSourceBuffers, (void*)&src_Discontinuity, (void*)&src_ExitLoop,
    (void*)&src27_GetState, (void*)&src_SetFrequencyRatio, (void*)&src_GetFrequencyRatio,
};
#undef XA22_VOICE_METHODS

void* g_source_vtbl[] = {
    (void*)&voice_GetVoiceDetails, (void*)&voice_SetOutputVoices,
    (void*)&voice_SetEffectChain, (void*)&voice_EnableEffect,
    (void*)&voice_DisableEffect, (void*)&voice_GetEffectState,
    (void*)&voice_SetEffectParameters, (void*)&voice_GetEffectParameters,
    (void*)&voice_SetFilterParameters, (void*)&voice_GetFilterParameters,
    (void*)&voice_SetOutputFilterParameters, (void*)&voice_GetOutputFilterParameters,
    (void*)&voice_SetVolume, (void*)&voice_GetVolume,
    (void*)&voice_SetChannelVolumes, (void*)&voice_GetChannelVolumes,
    (void*)&voice_SetOutputMatrix, (void*)&voice_GetOutputMatrix,
    (void*)&voice_DestroyVoice,
    (void*)&src_Start, (void*)&src_Stop, (void*)&src_SubmitSourceBuffer,
    (void*)&src_FlushSourceBuffers, (void*)&src_Discontinuity, (void*)&src_ExitLoop,
    (void*)&src_GetState, (void*)&src_SetFrequencyRatio,
    (void*)&src_GetFrequencyRatio, (void*)&src_SetSourceSampleRate,
};

void* g_source27_vtbl[] = {
    (void*)&voice_GetVoiceDetails, (void*)&voice_SetOutputVoices,
    (void*)&voice_SetEffectChain, (void*)&voice_EnableEffect,
    (void*)&voice_DisableEffect, (void*)&voice_GetEffectState,
    (void*)&voice_SetEffectParameters, (void*)&voice_GetEffectParameters,
    (void*)&voice_SetFilterParameters, (void*)&voice_GetFilterParameters,
    (void*)&voice_SetOutputFilterParameters, (void*)&voice_GetOutputFilterParameters,
    (void*)&voice_SetVolume, (void*)&voice_GetVolume,
    (void*)&voice_SetChannelVolumes, (void*)&voice_GetChannelVolumes,
    (void*)&voice_SetOutputMatrix, (void*)&voice_GetOutputMatrix,
    (void*)&voice_DestroyVoice,
    (void*)&src_Start, (void*)&src_Stop, (void*)&src_SubmitSourceBuffer,
    (void*)&src_FlushSourceBuffers, (void*)&src_Discontinuity, (void*)&src_ExitLoop,
    (void*)&src27_GetState, (void*)&src_SetFrequencyRatio,
    (void*)&src_GetFrequencyRatio, (void*)&src_SetSourceSampleRate,
};

void* g_master_vtbl[] = {
    (void*)&voice_GetVoiceDetails, (void*)&voice_SetOutputVoices,
    (void*)&voice_SetEffectChain, (void*)&voice_EnableEffect,
    (void*)&voice_DisableEffect, (void*)&voice_GetEffectState,
    (void*)&voice_SetEffectParameters, (void*)&voice_GetEffectParameters,
    (void*)&voice_SetFilterParameters, (void*)&voice_GetFilterParameters,
    (void*)&voice_SetOutputFilterParameters, (void*)&voice_GetOutputFilterParameters,
    (void*)&voice_SetVolume, (void*)&voice_GetVolume,
    (void*)&voice_SetChannelVolumes, (void*)&voice_GetChannelVolumes,
    (void*)&voice_SetOutputMatrix, (void*)&voice_GetOutputMatrix,
    (void*)&voice_DestroyVoice, (void*)&master_GetChannelMask,
};

void* g_submix_vtbl[] = {
    (void*)&voice_GetVoiceDetails, (void*)&voice_SetOutputVoices,
    (void*)&voice_SetEffectChain, (void*)&voice_EnableEffect,
    (void*)&voice_DisableEffect, (void*)&voice_GetEffectState,
    (void*)&voice_SetEffectParameters, (void*)&voice_GetEffectParameters,
    (void*)&voice_SetFilterParameters, (void*)&voice_GetFilterParameters,
    (void*)&voice_SetOutputFilterParameters, (void*)&voice_GetOutputFilterParameters,
    (void*)&voice_SetVolume, (void*)&voice_GetVolume,
    (void*)&voice_SetChannelVolumes, (void*)&voice_GetChannelVolumes,
    (void*)&voice_SetOutputMatrix, (void*)&voice_GetOutputMatrix,
    (void*)&voice_DestroyVoice,
};

void* g_xa2_vtbl[] = {
    (void*)&xa2_QueryInterface, (void*)&xa2_AddRef, (void*)&xa2_Release,
    (void*)&xa2_RegisterForCallbacks, (void*)&xa2_UnregisterForCallbacks,
    (void*)&xa2_CreateSourceVoice, (void*)&xa2_CreateSubmixVoice,
    (void*)&xa2_CreateMasteringVoice, (void*)&xa2_StartEngine,
    (void*)&xa2_StopEngine, (void*)&xa2_CommitChanges,
    (void*)&xa2_GetPerformanceData, (void*)&xa2_SetDebugConfiguration,
};

void* g_xa27_vtbl[] = {
    (void*)&xa2_QueryInterface, (void*)&xa2_AddRef, (void*)&xa2_Release,
    (void*)&xa27_GetDeviceCount, (void*)&xa27_GetDeviceDetails,
    (void*)&xa27_Initialize, (void*)&xa2_RegisterForCallbacks,
    (void*)&xa2_UnregisterForCallbacks, (void*)&xa2_CreateSourceVoice,
    (void*)&xa2_CreateSubmixVoice, (void*)&xa27_CreateMasteringVoice,
    (void*)&xa2_StartEngine, (void*)&xa2_StopEngine,
    (void*)&xa2_CommitChanges, (void*)&xa2_GetPerformanceData,
    (void*)&xa2_SetDebugConfiguration,
};

i32 create_object(FAudio* audio, bool legacy, void** out) {
    XAudio2Obj* obj = (XAudio2Obj*)calloc(1, sizeof(XAudio2Obj));
    if (!obj) {
        FAudio_Release(audio);
        return (i32)0x8007000Eu;
    }
    obj->vtbl = legacy ? g_xa27_vtbl : g_xa2_vtbl;
    obj->audio = audio;
    obj->refs = 1;
    obj->legacy = legacy;
    *out = obj;
    return S_OK_;
}

} // namespace

extern "C" {

static void* faudio_alloc(size_t size) {
    return malloc(size ? size : 1);
}

static void faudio_dealloc(void* ptr) {
    free(ptr);
}

static void* faudio_realloc(void* ptr, size_t size) {
    return realloc(ptr, size ? size : 1);
}

// FAudio defaults to the host allocator when built against SDL3, while the
// rest of the runtime (and CoTaskMemAlloc) uses the static musl allocator.
// Mixing the two corrupted FAudio's coefficient matrices. Give FAudio the
// runtime allocator explicitly.
static u32 faudio_create_custom(FAudio** audio, u32 flags, u32 processor) {
    return FAudioCreateWithCustomAllocatorEXT(audio, flags, (FAudioProcessor)processor,
                                              faudio_alloc, faudio_dealloc,
                                              faudio_realloc);
}

i32 MEW4GAPI XAudio2Create(void** out, u32 flags, u32 processor) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    FAudio* audio = nullptr;
    u32 hr = faudio_create_custom(&audio, flags, processor);
    if (hr != 0)
        return (i32)hr;
    return create_object(audio, false, out);
}

// IXAudio27 has GetDeviceCount/GetDeviceDetails/Initialize before the callback
// registration methods. Games linking xaudio2_7.dll call those slots, so the
// object must use the 2.7 vtable rather than the 2.8+ layout.
i32 MEW4GAPI XAudio2CreateLegacy(void** out, u32 flags, u32 processor) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    FAudio* audio = nullptr;
    u32 hr = faudio_create_custom(&audio, flags, processor);
    if (hr != 0)
        return (i32)hr;
    return create_object(audio, true, out);
}

i32 MEW4GAPI XAudio2Create23(void** out, u32 flags, u32 processor) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    FAudio* audio = nullptr;
    u32 hr = FAudioCOMConstructWithCustomAllocatorEXT(
        &audio, 3, faudio_alloc, faudio_dealloc, faudio_realloc);
    if (hr != 0)
        return (i32)hr;
    hr = FAudio_Initialize(audio, flags, (FAudioProcessor)processor);
    if (hr != 0) {
        FAudio_Release(audio);
        return (i32)hr;
    }
    i32 result = create_object(audio, true, out);
    if (result == S_OK_)
        ((XAudio2Obj*)*out)->old = true;
    return result;
}

i32 MEW4GAPI XAudio2CreateWithVersionInfo(void** out, u32 flags, u32 processor, u32 version) {
    (void)version;
    return XAudio2Create(out, flags, processor);
}

i32 MEW4GAPI CreateAudioReverb(void** out) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    FAPO* fapo = nullptr;
    i32 hr = (i32)FAudioCreateReverbWithCustomAllocatorEXT(&fapo, 0, faudio_alloc, faudio_dealloc, faudio_realloc);
    if (hr == 0)
        *out = apo_wrap(fapo);
    return *out ? 0 : (hr ? hr : (i32)0x8007000Eu);
}

i32 MEW4GAPI CreateAudioVolumeMeter(void** out) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    FAPO* fapo = nullptr;
    i32 hr = (i32)FAudioCreateVolumeMeterWithCustomAllocatorEXT(&fapo, 0, faudio_alloc, faudio_dealloc, faudio_realloc);
    if (hr == 0)
        *out = apo_wrap(fapo);
    return *out ? 0 : (hr ? hr : (i32)0x8007000Eu);
}

// XAPOFX's CreateFX is a cdecl entry point (clsid, IUnknown**, pInitDat,
// InitDataByteSize); the caller cleans the stack, so the optional trailing
// arguments are safe to read. Chrome Engine stages logging arguments beneath
// them, so treating it as a 4-argument stdcall made the callee pop 16 bytes and
// eventually corrupted the caller's frame.
i32 MEW4GCDECL CreateFX(const GUID* clsid, void** effect, const void* init_data,
                        u32 init_size) {
    HostCallFp fp;
    if (!clsid || !effect)
        return E_POINTER_;
    *effect = nullptr;
    // A caller written against the two-argument prototype leaves stack garbage
    // in the optional arguments; only pass them on when they describe mapped
    // guest memory.
    if (!init_data || init_size == 0 || init_size > 65536 ||
        !guest_range_mapped(init_data, init_size)) {
        init_data = nullptr;
        init_size = 0;
    }
    FAPO* fapo = nullptr;
    i32 hr = (i32)FAPOFX_CreateFXWithCustomAllocatorEXT((const FAudioGUID*)clsid, &fapo, init_data, init_size, faudio_alloc, faudio_dealloc, faudio_realloc);
    if (hr == 0)
        *effect = apo_wrap(fapo);
    return *effect ? 0 : (hr ? hr : (i32)0x8007000Eu);
}

// X3DAudio uses the cdecl convention (mingw's x3daudio.h declares both
// X3DAudioInitialize and X3DAudioCalculate CDECL) and Initialize returns an
// HRESULT. Declaring them stdcall made the callee pop the arguments while the
// caller cleaned them too, so every spatialised voice left the caller's stack
// drifted by 20 bytes.
i32 MEW4GCDECL X3DAudioInitialize(u32 speaker_mask, float speed_of_sound, void* instance) {
    HostCallFp fp;
    F3DAudioInitialize(speaker_mask, speed_of_sound, (uint8_t*)instance);
    return 0; // S_OK
}

void MEW4GCDECL X3DAudioCalculate(void* instance, const void* listener, const void* emitter,
                                u32 flags, void* dsp) {
    HostCallFp fp;
    F3DAudioCalculate((const uint8_t*)instance,
                      (const F3DAUDIO_LISTENER*)listener,
                      (const F3DAUDIO_EMITTER*)emitter,
                      flags,
                      (F3DAUDIO_DSP_SETTINGS*)dsp);
}

} // extern "C"

// Direct DLL users may obtain the 2.3 engine through its COM class factory.
static const GUID IID_IClassFactory_ = {0x00000001, 0x0000, 0x0000,
                                       {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
struct XAudio23Factory {
    void** vtbl;
    const GUID* clsid;
};

static i32 MEW4GAPI xa23_factory_query(void* self, const GUID* iid, void** out) {
    if (!out) return E_POINTER_;
    *out = nullptr;
    if (!guid_eq(iid, &IID_IUnknown_) && !guid_eq(iid, &IID_IClassFactory_))
        return E_NOINTERFACE_;
    *out = self;
    return S_OK_;
}
static u32 MEW4GAPI xa23_factory_addref(void*) { return 2; }
static u32 MEW4GAPI xa23_factory_release(void*) { return 1; }
static i32 MEW4GAPI xa23_factory_create(void* self, void* outer, const GUID* iid, void** out) {
    if (!out) return E_POINTER_;
    *out = nullptr;
    if (outer) return (i32)0x80040110u; // CLASS_E_NOAGGREGATION
    if (!iid) return E_NOINTERFACE_;
    return xaudio_create(((XAudio23Factory*)self)->clsid, iid, out);
}
static i32 MEW4GAPI xa23_factory_lock(void*, i32) { return S_OK_; }
static void* g_xa23_factory_vtbl[] = {
    (void*)&xa23_factory_query, (void*)&xa23_factory_addref, (void*)&xa23_factory_release,
    (void*)&xa23_factory_create, (void*)&xa23_factory_lock,
};
static XAudio23Factory g_xa23_factory = {g_xa23_factory_vtbl, &CLSID_XAudio23_};
static XAudio23Factory g_xa23_debug_factory = {g_xa23_factory_vtbl, &CLSID_XAudio23Debug_};

static i32 MEW4GAPI xa23_DllGetClassObject(const GUID* clsid, const GUID* iid, void** out) {
    if (!out) return E_POINTER_;
    *out = nullptr;
    XAudio23Factory* factory = guid_eq(clsid, &CLSID_XAudio23_) ? &g_xa23_factory :
        guid_eq(clsid, &CLSID_XAudio23Debug_) ? &g_xa23_debug_factory : nullptr;
    if (!factory) return (i32)0x80040111u; // CLASS_E_CLASSNOTAVAILABLE
    return xa23_factory_query(factory, iid, out);
}

static XAudio23Factory g_xa27_factory = {g_xa23_factory_vtbl, &CLSID_XAudio2_};
static XAudio23Factory g_xa27_debug_factory = {g_xa23_factory_vtbl, &CLSID_XAudio2Debug_};

static i32 MEW4GAPI xa27_DllGetClassObject(const GUID* clsid, const GUID* iid, void** out) {
    if (!out) return E_POINTER_;
    *out = nullptr;
    XAudio23Factory* factory = guid_eq(clsid, &CLSID_XAudio2_) ? &g_xa27_factory :
        guid_eq(clsid, &CLSID_XAudio2Debug_) ? &g_xa27_debug_factory : nullptr;
    if (!factory) return (i32)0x80040111u; // CLASS_E_CLASSNOTAVAILABLE
    return xa23_factory_query(factory, iid, out);
}

static const ModuleExport g_xaudio23_exports[] = {
    {"DllGetClassObject", 0, (void*)&xa23_DllGetClassObject, nullptr},
    {"XAudio2Create", 0, (void*)&XAudio2Create23, nullptr},
    {"CreateAudioReverb", 0, (void*)&CreateAudioReverb, nullptr},
    {"CreateAudioVolumeMeter", 0, (void*)&CreateAudioVolumeMeter, nullptr},
};

static const ModuleExport g_xaudio7_exports[] = {
    {"DllGetClassObject", 0, (void*)&xa27_DllGetClassObject, nullptr},
    {"XAudio2Create", 0, (void*)&XAudio2CreateLegacy, nullptr},
    {"CreateAudioReverb", 0, (void*)&CreateAudioReverb, nullptr},
    {"CreateAudioVolumeMeter", 0, (void*)&CreateAudioVolumeMeter, nullptr},
    {"CreateFX", 0, (void*)&CreateFX, nullptr},
    {"X3DAudioInitialize", 0, (void*)&X3DAudioInitialize, nullptr},
    {"X3DAudioCalculate", 0, (void*)&X3DAudioCalculate, nullptr},
};

static const ModuleExport g_xaudio_exports[] = {
    {"XAudio2Create", 0, (void*)&XAudio2Create, nullptr},
    {"XAudio2CreateWithVersionInfo", 0, (void*)&XAudio2CreateWithVersionInfo, nullptr},
    {"CreateAudioReverb", 0, (void*)&CreateAudioReverb, nullptr},
    {"CreateAudioVolumeMeter", 0, (void*)&CreateAudioVolumeMeter, nullptr},
    {"CreateFX", 0, (void*)&CreateFX, nullptr},
    {"X3DAudioInitialize", 0, (void*)&X3DAudioInitialize, nullptr},
    {"X3DAudioCalculate", 0, (void*)&X3DAudioCalculate, nullptr},
};

static const ModuleExport g_x3daudio_exports[] = {
    {"X3DAudioInitialize", 0, (void*)&X3DAudioInitialize, nullptr},
    {"X3DAudioCalculate", 0, (void*)&X3DAudioCalculate, nullptr},
};

static const ModuleExport g_xapofx_exports[] = {
    {"CreateFX", 0, (void*)&CreateFX, nullptr},
};

// XAPO effect classes. XAudio2 exposes the standard reverb and volume meter
// through CoCreateInstance with these CLSIDs (Ubiart titles create their
// mastering effect chain this way).
static const GUID CLSID_AudioReverb_ = {0x6A93130E, 0x1D53, 0x41D1,
                                        {0xA9, 0xCF, 0xE7, 0x58, 0x80, 0x0B, 0xB1, 0x79}};
static const GUID CLSID_AudioVolumeMeter_ = {0xCAC1105F, 0x619B, 0x4D04,
                                             {0x83, 0x1A, 0x44, 0xE1, 0xCB, 0xF1, 0x2D, 0x57}};

bool xaudio_is_apo_clsid(const GUID* clsid) {
    return guid_eq(clsid, &CLSID_AudioReverb_) || guid_eq(clsid, &CLSID_AudioVolumeMeter_);
}

i32 xaudio_create_apo(const GUID* clsid, void** out) {
    HostCallFp fp;
    if (!clsid || !out)
        return E_POINTER_;
    *out = nullptr;
    FAPO* fapo = nullptr;
    u32 hr;
    if (guid_eq(clsid, &CLSID_AudioReverb_))
        hr = FAudioCreateReverbWithCustomAllocatorEXT(&fapo, 0, faudio_alloc, faudio_dealloc, faudio_realloc);
    else
        hr = FAudioCreateVolumeMeterWithCustomAllocatorEXT(&fapo, 0, faudio_alloc, faudio_dealloc, faudio_realloc);
    if (hr == 0)
        *out = apo_wrap(fapo);
    return *out ? 0 : (hr ? (i32)hr : (i32)0x8007000Eu);
}

bool xaudio_is_clsid(const GUID* clsid) {
    return guid_eq(clsid, &CLSID_XAudio22_) || guid_eq(clsid, &CLSID_XAudio23_) ||
           guid_eq(clsid, &CLSID_XAudio23Debug_) || guid_eq(clsid, &CLSID_XAudio2_) ||
           guid_eq(clsid, &CLSID_XAudio2Debug_);
}

i32 xaudio_create(const GUID* clsid, const GUID* iid, void** out) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    if (iid && !guid_eq(iid, &IID_IUnknown_) && !guid_eq(iid, &IID_IXAudio2_) &&
        !guid_eq(iid, &IID_IXAudio28_) && !guid_eq(iid, &IID_IXAudio29_))
        return E_NOINTERFACE_;

    FAudio* audio = nullptr;
    bool is22 = guid_eq(clsid, &CLSID_XAudio22_);
    bool is23 = guid_eq(clsid, &CLSID_XAudio23_) || guid_eq(clsid, &CLSID_XAudio23Debug_);
    u32 result = FAudioCOMConstructWithCustomAllocatorEXT(
        &audio, is22 ? 2 : is23 ? 3 : 7, faudio_alloc, faudio_dealloc, faudio_realloc);
    if (result != 0)
        return (i32)result;
    i32 hr = create_object(audio, true, out);
    if (hr == S_OK_) {
        ((XAudio2Obj*)*out)->old = is22 || is23;
        ((XAudio2Obj*)*out)->performance22 = is22;
    }
    return hr;
}

void* xaudio_unwrap_engine(void* com) {
    if (!com)
        return nullptr;
    return ((XAudio2Obj*)com)->audio;
}

void* xaudio_unwrap_voice(void* com) {
    if (!com)
        return nullptr;
    return ((VoiceObj*)com)->voice;
}

void xaudio_init(void) {
    module_register_builtin("xaudio2_3.dll", g_xaudio23_exports,
                            (u32)ARRAY_SIZE(g_xaudio23_exports), 0, nullptr);
    module_register_builtin("xaudio2_7.dll", g_xaudio7_exports,
                            (u32)ARRAY_SIZE(g_xaudio7_exports), 0, nullptr);
    module_register_builtin("xaudio2_8.dll", g_xaudio_exports,
                            (u32)ARRAY_SIZE(g_xaudio_exports), 0, nullptr);
    module_register_builtin("xaudio2_9.dll", g_xaudio_exports,
                            (u32)ARRAY_SIZE(g_xaudio_exports), 0, nullptr);
    static const char* const x3daudio_names[] = {
        "x3daudio1_0.dll", "x3daudio1_1.dll", "x3daudio1_2.dll", "x3daudio1_3.dll",
        "x3daudio1_4.dll", "x3daudio1_5.dll", "x3daudio1_6.dll", "x3daudio1_7.dll",
    };
    for (u32 i = 0; i < ARRAY_SIZE(x3daudio_names); i++)
        module_register_builtin(x3daudio_names[i], g_x3daudio_exports,
                                (u32)ARRAY_SIZE(g_x3daudio_exports), 0, nullptr);

    static const char* const xapofx_names[] = {
        "xapofx1_1.dll", "xapofx1_2.dll", "xapofx1_3.dll", "xapofx1_4.dll",
        "xapofx1_5.dll",
    };
    for (u32 i = 0; i < ARRAY_SIZE(xapofx_names); i++)
        module_register_builtin(xapofx_names[i], g_xapofx_exports,
                                (u32)ARRAY_SIZE(g_xapofx_exports), 0, nullptr);
    LOG_DEBUG("xaudio: installed FAudio-backed XAudio2/3DAudio/FX exports");
}

#endif // MEW4G_NO_FAUDIO
