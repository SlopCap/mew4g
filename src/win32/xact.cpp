#include "win32/xact.h"
#include "config.h"

#ifdef MEW4G_NO_FAUDIO

bool xact_is_clsid(const GUID* clsid) {
    (void)clsid;
    return false;
}

i32 xact_create(const GUID* clsid, const GUID* iid, void** out) {
    (void)clsid;
    (void)iid;
    if (out)
        *out = nullptr;
    return (i32)0x80040154u; // REGDB_E_CLASSNOTREG
}

#else // !MEW4G_NO_FAUDIO

#include "bridge/host_thread.h"
#include "core/fp_state.h"
#include "core/log.h"
#include "core/sync.h"
#include "win32/xaudio.h"

#include <FACT.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace {

extern "C" void* MEW4GAPI CoTaskMemAlloc(SIZE_T size);
extern "C" BOOL MEW4GAPI ReadFile(u32 handle, void* buf, u32 to_read,
                                  u32* read_out, void* overlapped);
extern "C" BOOL MEW4GAPI GetOverlappedResult(u32 handle, void* overlapped,
                                             u32* transferred, BOOL wait);

constexpr i32 S_OK_ = 0;
constexpr i32 E_NOTIMPL_ = (i32)0x80004001u;
constexpr i32 E_NOINTERFACE_ = (i32)0x80004002u;
constexpr i32 E_POINTER_ = (i32)0x80004003u;
constexpr i32 E_OUTOFMEMORY_ = (i32)0x8007000Eu;
constexpr i32 E_INVALIDARG_ = (i32)0x80070057u;

static bool guid_eq(const GUID* a, const GUID* b) {
    return a && b && memcmp(a, b, sizeof(GUID)) == 0;
}

const GUID IID_IUnknown_ = {0x00000000, 0x0000, 0x0000,
                            {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// XACT 3.0 .. 3.7 engine CLSIDs.
const GUID CLSID_XACTEngine30_ = {0x3b80ee2a, 0xb0f5, 0x4780,
                                  {0x9e, 0x30, 0x90, 0xcb, 0x39, 0x68, 0x5b, 0x03}};
const GUID CLSID_XACTEngine31_ = {0x962f5027, 0x99be, 0x4692,
                                  {0xa4, 0x68, 0x85, 0x80, 0x2c, 0xf8, 0xde, 0x61}};
const GUID CLSID_XACTEngine32_ = {0xd3332f02, 0x3dd0, 0x4de9,
                                  {0x9a, 0xec, 0x20, 0xd8, 0x5c, 0x41, 0x11, 0xb6}};
const GUID CLSID_XACTEngine33_ = {0x94c1affa, 0x66e7, 0x4961,
                                  {0x95, 0x21, 0xcf, 0xde, 0xf3, 0x12, 0x8d, 0x4f}};
const GUID CLSID_XACTEngine34_ = {0x0977d092, 0x2d95, 0x4e43,
                                  {0x8d, 0x42, 0x9d, 0xdc, 0xc2, 0x54, 0x5e, 0xd5}};
const GUID CLSID_XACTEngine35_ = {0x074b110f, 0x7f58, 0x4743,
                                  {0xae, 0xa5, 0x12, 0xf1, 0x5b, 0x50, 0x74, 0xed}};
const GUID CLSID_XACTEngine36_ = {0x248d8a3b, 0x6256, 0x44d3,
                                  {0xa0, 0x18, 0x2a, 0xc9, 0x6c, 0x45, 0x9f, 0x47}};
const GUID CLSID_XACTEngine37_ = {0xbcc782bc, 0x6492, 0x4c22,
                                  {0x8c, 0x35, 0xf5, 0xd7, 0x2f, 0xe7, 0x3c, 0x6e}};

// IXACT3Engine IIDs:
//   3.0:       9e33f661-2d07-43ec-9704-bbcb71a54972
//   3.1..3.4:  e72c1b9a-d717-41c0-81a6-50eb56e80649
//   3.5..3.7:  b1ee676a-d9cd-4d2a-89a8-fa53eb9e480b
const GUID IID_IXACT3Engine30_ = {0x9e33f661, 0x2d07, 0x43ec,
                                  {0x97, 0x04, 0xbb, 0xcb, 0x71, 0xa5, 0x49, 0x72}};
const GUID IID_IXACT3Engine31_ = {0xe72c1b9a, 0xd717, 0x41c0,
                                  {0x81, 0xa6, 0x50, 0xeb, 0x56, 0xe8, 0x06, 0x49}};
const GUID IID_IXACT3Engine35_ = {0xb1ee676a, 0xd9cd, 0x4d2a,
                                  {0x89, 0xa8, 0xfa, 0x53, 0xeb, 0x9e, 0x48, 0x0b}};

static bool is_xact_engine_iid(const GUID* iid) {
    return guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IXACT3Engine30_) ||
           guid_eq(iid, &IID_IXACT3Engine31_) || guid_eq(iid, &IID_IXACT3Engine35_);
}

// Win32 XACT3 structs are explicitly pack(1) in xact3.h.
#pragma pack(push, 1)

struct XactRendererDetails {
    u16 rendererID[0xFF];
    u16 displayName[0xFF];
    BOOL defaultDevice;
};

typedef BOOL(MEW4GAPI* XactReadFileFn)(void* hFile, void* buffer, u32 bytesToRead,
                                       u32* bytesRead, void* overlapped);
typedef BOOL(MEW4GAPI* XactGetOverlappedFn)(void* hFile, void* overlapped,
                                            u32* bytesTransferred, BOOL wait);
typedef void(MEW4GAPI* XactNotificationFn)(const FACTNotification* notification);

struct XactFileIOCallbacks {
    XactReadFileFn readFileCallback;
    XactGetOverlappedFn getOverlappedResultCallback;
};

struct XactRuntimeParameters {
    u32 lookAheadTime;
    void* pGlobalSettingsBuffer;
    u32 globalSettingsBufferSize;
    u32 globalSettingsFlags;
    u32 globalSettingsAllocAttributes;
    XactFileIOCallbacks fileIOCallbacks;
    XactNotificationFn fnNotificationCallback;
    u16* pRendererID;
    void* pXAudio2;
    void* pMasteringVoice;
};

struct XactStreamingParameters {
    void* file;
    u32 offset;
    u32 flags;
    u16 packetSize;
};

struct XactWaveProperties {
    char friendlyName[64];
    FACTWaveBankMiniWaveFormat format;
    u32 durationInSamples;
    FACTWaveBankSampleRegion loopRegion;
    BOOL streaming;
};

struct XactWaveInstanceProperties {
    XactWaveProperties properties;
    BOOL backgroundMusic;
};

struct XactCueProperties {
    char friendlyName[0xFF];
    BOOL interactive;
    u16 iaVariableIndex;
    u16 numVariations;
    u8 maxInstances;
    u8 currentInstances;
};

struct XactTrackProperties {
    u32 duration;
    u16 numVariations;
    u8 numChannels;
    u16 waveVariation;
    u8 loopCount;
};

struct XactVariationProperties {
    u16 index;
    u8 weight;
    float iaVariableMin;
    float iaVariableMax;
    BOOL linger;
};

struct XactSoundProperties {
    u16 category;
    u8 priority;
    i16 pitch;
    float volume;
    u16 numTracks;
    XactTrackProperties arrTrackProperties[1];
};

struct XactSoundVariationProperties {
    XactVariationProperties variationProperties;
    XactSoundProperties soundProperties;
};

struct XactCueInstanceProperties {
    u32 allocAttributes;
    XactCueProperties cueProperties;
    XactSoundVariationProperties activeVariationProperties;
};

struct XactVoiceSendDescriptor {
    u32 flags;
    void* output_voice;
};

struct XactVoiceSends {
    u32 send_count;
    XactVoiceSendDescriptor* sends;
};

#pragma pack(pop)

// Match xaudio.cpp: give FAudio/FACT the runtime musl allocator explicitly so
// allocations are never mixed with SDL3's host glibc allocator.
static void* fact_alloc(size_t size) {
    return malloc(size ? size : 1);
}

static void fact_free(void* ptr) {
    free(ptr);
}

static void* fact_realloc(void* ptr, size_t size) {
    return realloc(ptr, size ? size : 1);
}

// Attach FAudio/FACT host threads (FACT_INTERNAL_APIThread and SDL's audio
// mixing thread) to the runtime for the duration of callbacks so %fs TEB,
// SEH, TLS, and Win32 ReadFile/GetOverlappedResult work safely.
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

struct XactEngineObj;

struct XactSoundBankObj {
    void** vtbl;
    FACTSoundBank* sb;
    XactEngineObj* owner;
    XactSoundBankObj* next;
};

struct XactWaveBankObj {
    void** vtbl;
    FACTWaveBank* wb;
    XactEngineObj* owner;
    XactWaveBankObj* next;
};

struct XactWaveObj {
    void** vtbl;
    FACTWave* wave;
    XactEngineObj* owner;
    XactWaveBankObj* bank;
    XactWaveObj* next;
};

struct XactCueObj {
    void** vtbl;
    FACTCue* cue;
    XactEngineObj* owner;
    XactSoundBankObj* bank;
    XactCueObj* next;
};

struct XactEngineObj {
    void** vtbl;
    FACTAudioEngine* engine;
    u32 refs;
    bool is_v30;
    XactNotificationFn guest_notify;
    XactReadFileFn guest_read_file;
    XactGetOverlappedFn guest_get_overlapped;
    XactSoundBankObj* sound_banks;
    XactWaveBankObj* wave_banks;
    XactWaveObj* waves;
    XactCueObj* cues;
    XactEngineObj* next_engine;
};

static mew4g_mutex_t g_xact_lock = MEW4G_MUTEX_INITIALIZER;
static XactEngineObj* g_engines = nullptr;
static XactEngineObj* g_active_engine = nullptr;

// Helper templates for tracking wrapper <-> FACT object associations.
template <typename Wrapper, typename FactPtr>
static Wrapper* list_find(Wrapper* head, FactPtr* fact, FactPtr* Wrapper::*member) {
    for (Wrapper* p = head; p; p = p->next)
        if (p->*member == fact)
            return p;
    return nullptr;
}

template <typename Wrapper>
static bool list_contains(Wrapper* head, const void* node) {
    for (Wrapper* p = head; p; p = p->next)
        if (p == node)
            return true;
    return false;
}

template <typename Wrapper>
static void list_remove(Wrapper** head, Wrapper* node) {
    for (Wrapper** pp = head; *pp; pp = &(*pp)->next) {
        if (*pp == node) {
            *pp = node->next;
            node->next = nullptr;
            return;
        }
    }
}

template <typename Wrapper>
static void free_list(Wrapper* head) {
    while (head) {
        Wrapper* n = head->next;
        free(head);
        head = n;
    }
}

static void free_engine_children(XactEngineObj* obj) {
    XactCueObj* cues = nullptr;
    XactWaveObj* waves = nullptr;
    XactSoundBankObj* sound_banks = nullptr;
    XactWaveBankObj* wave_banks = nullptr;

    mew4g_mutex_lock(&g_xact_lock);
    cues = obj->cues;
    obj->cues = nullptr;
    waves = obj->waves;
    obj->waves = nullptr;
    sound_banks = obj->sound_banks;
    obj->sound_banks = nullptr;
    wave_banks = obj->wave_banks;
    obj->wave_banks = nullptr;
    mew4g_mutex_unlock(&g_xact_lock);

    free_list(cues);
    free_list(waves);
    free_list(sound_banks);
    free_list(wave_banks);
}

static int32_t xact_read_file_trampoline(void* hFile, void* buffer,
                                         uint32_t nNumberOfBytesToRead,
                                         uint32_t* lpNumberOfBytesRead,
                                         FACTOverlapped* lpOverlapped) {
    HostCallbackScope scope;
    XactReadFileFn cb = nullptr;
    mew4g_mutex_lock(&g_xact_lock);
    XactEngineObj* eng = g_active_engine ? g_active_engine : g_engines;
    if (eng)
        cb = eng->guest_read_file;
    mew4g_mutex_unlock(&g_xact_lock);

    if (cb) {
        GuestCallFp fp;
        return cb(hFile, buffer, nNumberOfBytesToRead, lpNumberOfBytesRead,
                  lpOverlapped);
    }
    return ReadFile((u32)(uptr)hFile, buffer, nNumberOfBytesToRead,
                    lpNumberOfBytesRead, lpOverlapped);
}

static int32_t xact_get_overlapped_trampoline(void* hFile,
                                              FACTOverlapped* lpOverlapped,
                                              uint32_t* lpNumberOfBytesTransferred,
                                              int32_t bWait) {
    HostCallbackScope scope;
    XactGetOverlappedFn cb = nullptr;
    mew4g_mutex_lock(&g_xact_lock);
    XactEngineObj* eng = g_active_engine ? g_active_engine : g_engines;
    if (eng)
        cb = eng->guest_get_overlapped;
    mew4g_mutex_unlock(&g_xact_lock);

    if (cb) {
        GuestCallFp fp;
        return cb(hFile, lpOverlapped, lpNumberOfBytesTransferred, bWait);
    }
    return GetOverlappedResult((u32)(uptr)hFile, lpOverlapped,
                               lpNumberOfBytesTransferred, bWait);
}

// Find the engine owning any FACT object referenced in a notification (must be
// called with g_xact_lock held).
static XactEngineObj* find_engine_for_notification(const FACTNotification* n) {
    auto match_engine = [&](FACTSoundBank* sb, FACTWaveBank* wb, FACTCue* cue,
                            FACTWave* wave) -> XactEngineObj* {
        for (XactEngineObj* e = g_engines; e; e = e->next_engine) {
            if ((sb && list_find(e->sound_banks, sb, &XactSoundBankObj::sb)) ||
                (wb && list_find(e->wave_banks, wb, &XactWaveBankObj::wb)) ||
                (cue && list_find(e->cues, cue, &XactCueObj::cue)) ||
                (wave && list_find(e->waves, wave, &XactWaveObj::wave)))
                return e;
        }
        return nullptr;
    };

    XactEngineObj* eng = nullptr;
    switch (n->type) {
    case FACTNOTIFICATIONTYPE_CUEPREPARED:
    case FACTNOTIFICATIONTYPE_CUEPLAY:
    case FACTNOTIFICATIONTYPE_CUESTOP:
    case FACTNOTIFICATIONTYPE_CUEDESTROYED:
        eng = match_engine(n->cue.pSoundBank, nullptr, n->cue.pCue, nullptr);
        break;
    case FACTNOTIFICATIONTYPE_MARKER:
        eng = match_engine(n->marker.pSoundBank, nullptr, n->marker.pCue, nullptr);
        break;
    case FACTNOTIFICATIONTYPE_SOUNDBANKDESTROYED:
        eng = match_engine(n->soundBank.pSoundBank, nullptr, nullptr, nullptr);
        break;
    case FACTNOTIFICATIONTYPE_WAVEBANKDESTROYED:
    case FACTNOTIFICATIONTYPE_WAVEBANKPREPARED:
    case FACTNOTIFICATIONTYPE_WAVEBANKSTREAMING_INVALIDCONTENT:
        eng = match_engine(nullptr, n->waveBank.pWaveBank, nullptr, nullptr);
        break;
    case FACTNOTIFICATIONTYPE_LOCALVARIABLECHANGED:
    case FACTNOTIFICATIONTYPE_GLOBALVARIABLECHANGED:
        eng = match_engine(n->variable.pSoundBank, nullptr, n->variable.pCue, nullptr);
        break;
    case FACTNOTIFICATIONTYPE_WAVEPREPARED:
    case FACTNOTIFICATIONTYPE_WAVEPLAY:
    case FACTNOTIFICATIONTYPE_WAVESTOP:
    case FACTNOTIFICATIONTYPE_WAVELOOPED:
    case FACTNOTIFICATIONTYPE_WAVEDESTROYED:
        eng = match_engine(n->wave.pSoundBank, n->wave.pWaveBank, n->wave.pCue,
                           n->wave.pWave);
        break;
    default:
        break;
    }

    if (eng)
        return eng;
    if (g_active_engine && g_active_engine->guest_notify)
        return g_active_engine;
    for (XactEngineObj* e = g_engines; e; e = e->next_engine) {
        if (e->guest_notify)
            return e;
    }
    return g_active_engine;
}

static void xact_notification_trampoline(const FACTNotification* src) {
    if (!src)
        return;
    HostCallbackScope scope;
    XactNotificationFn cb = nullptr;
    FACTNotification translated = *src;

    mew4g_mutex_lock(&g_xact_lock);
    XactEngineObj* eng = find_engine_for_notification(src);
    if (eng) {
        cb = eng->guest_notify;
        auto map_sb = [&](FACTSoundBank* p) -> FACTSoundBank* {
            if (!p) return nullptr;
            XactSoundBankObj* w = list_find(eng->sound_banks, p, &XactSoundBankObj::sb);
            return (FACTSoundBank*)w;
        };
        auto map_wb = [&](FACTWaveBank* p) -> FACTWaveBank* {
            if (!p) return nullptr;
            XactWaveBankObj* w = list_find(eng->wave_banks, p, &XactWaveBankObj::wb);
            return (FACTWaveBank*)w;
        };
        auto map_cue = [&](FACTCue* p) -> FACTCue* {
            if (!p) return nullptr;
            XactCueObj* w = list_find(eng->cues, p, &XactCueObj::cue);
            return (FACTCue*)w;
        };
        auto map_wave = [&](FACTWave* p) -> FACTWave* {
            if (!p) return nullptr;
            XactWaveObj* w = list_find(eng->waves, p, &XactWaveObj::wave);
            return (FACTWave*)w;
        };

        switch (translated.type) {
        case FACTNOTIFICATIONTYPE_CUEPREPARED:
        case FACTNOTIFICATIONTYPE_CUEPLAY:
        case FACTNOTIFICATIONTYPE_CUESTOP:
        case FACTNOTIFICATIONTYPE_CUEDESTROYED:
            translated.cue.pSoundBank = map_sb(translated.cue.pSoundBank);
            translated.cue.pCue = map_cue(translated.cue.pCue);
            break;
        case FACTNOTIFICATIONTYPE_MARKER:
            translated.marker.pSoundBank = map_sb(translated.marker.pSoundBank);
            translated.marker.pCue = map_cue(translated.marker.pCue);
            break;
        case FACTNOTIFICATIONTYPE_SOUNDBANKDESTROYED:
            translated.soundBank.pSoundBank = map_sb(translated.soundBank.pSoundBank);
            break;
        case FACTNOTIFICATIONTYPE_WAVEBANKDESTROYED:
        case FACTNOTIFICATIONTYPE_WAVEBANKPREPARED:
        case FACTNOTIFICATIONTYPE_WAVEBANKSTREAMING_INVALIDCONTENT:
            translated.waveBank.pWaveBank = map_wb(translated.waveBank.pWaveBank);
            break;
        case FACTNOTIFICATIONTYPE_LOCALVARIABLECHANGED:
        case FACTNOTIFICATIONTYPE_GLOBALVARIABLECHANGED:
            translated.variable.pSoundBank = map_sb(translated.variable.pSoundBank);
            translated.variable.pCue = map_cue(translated.variable.pCue);
            break;
        case FACTNOTIFICATIONTYPE_WAVEPREPARED:
        case FACTNOTIFICATIONTYPE_WAVEPLAY:
        case FACTNOTIFICATIONTYPE_WAVESTOP:
        case FACTNOTIFICATIONTYPE_WAVELOOPED:
        case FACTNOTIFICATIONTYPE_WAVEDESTROYED:
            translated.wave.pWaveBank = map_wb(translated.wave.pWaveBank);
            translated.wave.pSoundBank = map_sb(translated.wave.pSoundBank);
            translated.wave.pCue = map_cue(translated.wave.pCue);
            translated.wave.pWave = map_wave(translated.wave.pWave);
            break;
        default:
            break;
        }
    }
    mew4g_mutex_unlock(&g_xact_lock);

    if (cb) {
        GuestCallFp fp;
        cb(&translated);
    }
}

static void copy_wave_props(XactWaveProperties* dst, const FACTWaveProperties* src) {
    memcpy(dst->friendlyName, src->friendlyName, sizeof(dst->friendlyName));
    dst->format = src->format;
    dst->durationInSamples = src->durationInSamples;
    dst->loopRegion = src->loopRegion;
    dst->streaming = src->streaming;
}

static void copy_cue_props(XactCueProperties* dst, const FACTCueProperties* src) {
    memcpy(dst->friendlyName, src->friendlyName, sizeof(dst->friendlyName));
    dst->interactive = src->interactive;
    dst->iaVariableIndex = src->iaVariableIndex;
    dst->numVariations = src->numVariations;
    dst->maxInstances = src->maxInstances;
    dst->currentInstances = src->currentInstances;
}

// Forward declarations for wrapper constructors.
static XactSoundBankObj* wrap_sound_bank(XactEngineObj* owner, FACTSoundBank* sb);
static XactWaveBankObj* wrap_wave_bank(XactEngineObj* owner, FACTWaveBank* wb);
static XactWaveObj* wrap_wave(XactEngineObj* owner, XactWaveBankObj* bank, FACTWave* wave);
static XactCueObj* wrap_cue(XactEngineObj* owner, XactSoundBankObj* bank, FACTCue* cue);

// ── IXACT3Cue ──────────────────────────────────────────────────────────
// Win32 IXACT3Cue vtable order: Play, Stop, GetState, Destroy, ...

static i32 MEW4GAPI cue_Play(void* self) {
    HostCallFp fp;
    return (i32)FACTCue_Play(((XactCueObj*)self)->cue);
}

static i32 MEW4GAPI cue_Stop(void* self, u32 flags) {
    HostCallFp fp;
    return (i32)FACTCue_Stop(((XactCueObj*)self)->cue, flags);
}

static i32 MEW4GAPI cue_GetState(void* self, u32* state) {
    HostCallFp fp;
    return (i32)FACTCue_GetState(((XactCueObj*)self)->cue, state);
}

static i32 MEW4GAPI cue_Destroy(void* self) {
    HostCallFp fp;
    XactCueObj* obj = (XactCueObj*)self;
    i32 hr = (i32)FACTCue_Destroy(obj->cue);
    mew4g_mutex_lock(&g_xact_lock);
    if (obj->owner)
        list_remove(&obj->owner->cues, obj);
    mew4g_mutex_unlock(&g_xact_lock);
    free(obj);
    return hr;
}

static i32 MEW4GAPI cue_SetMatrixCoefficients(void* self, u32 src_ch, u32 dst_ch,
                                              float* matrix) {
    HostCallFp fp;
    return (i32)FACTCue_SetMatrixCoefficients(((XactCueObj*)self)->cue, src_ch,
                                              dst_ch, matrix);
}

static u16 MEW4GAPI cue_GetVariableIndex(void* self, const char* name) {
    HostCallFp fp;
    return FACTCue_GetVariableIndex(((XactCueObj*)self)->cue, name);
}

static i32 MEW4GAPI cue_SetVariable(void* self, u16 index, float val) {
    HostCallFp fp;
    return (i32)FACTCue_SetVariable(((XactCueObj*)self)->cue, index, val);
}

static i32 MEW4GAPI cue_GetVariable(void* self, u16 index, float* val) {
    HostCallFp fp;
    return (i32)FACTCue_GetVariable(((XactCueObj*)self)->cue, index, val);
}

static i32 MEW4GAPI cue_Pause(void* self, BOOL pause) {
    HostCallFp fp;
    return (i32)FACTCue_Pause(((XactCueObj*)self)->cue, pause);
}

static i32 MEW4GAPI cue_GetProperties(void* self, XactCueInstanceProperties** out) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    FACTCueInstanceProperties* raw = nullptr;
    i32 hr = (i32)FACTCue_GetProperties(((XactCueObj*)self)->cue, &raw);
    if (hr < 0 || !raw)
        return hr;

    u16 num_tracks = raw->activeVariationProperties.soundProperties.numTracks;
    usize extra_tracks = num_tracks > 1 ? (usize)(num_tracks - 1) : 0;
    usize bytes = sizeof(XactCueInstanceProperties) +
                  extra_tracks * sizeof(XactTrackProperties);
    XactCueInstanceProperties* dst = (XactCueInstanceProperties*)CoTaskMemAlloc(bytes);
    if (!dst) {
        free(raw);
        return E_OUTOFMEMORY_;
    }
    memset(dst, 0, bytes);
    dst->allocAttributes = raw->allocAttributes;
    copy_cue_props(&dst->cueProperties, &raw->cueProperties);

    const FACTVariationProperties& sv = raw->activeVariationProperties.variationProperties;
    XactVariationProperties& dv = dst->activeVariationProperties.variationProperties;
    dv.index = sv.index;
    dv.weight = sv.weight;
    dv.iaVariableMin = sv.iaVariableMin;
    dv.iaVariableMax = sv.iaVariableMax;
    dv.linger = sv.linger;

    const FACTSoundProperties& ss = raw->activeVariationProperties.soundProperties;
    XactSoundProperties& ds = dst->activeVariationProperties.soundProperties;
    ds.category = ss.category;
    ds.priority = ss.priority;
    ds.pitch = ss.pitch;
    ds.volume = ss.volume;
    ds.numTracks = ss.numTracks;
    for (u16 i = 0; i < num_tracks; i++) {
        ds.arrTrackProperties[i].duration = ss.arrTrackProperties[i].duration;
        ds.arrTrackProperties[i].numVariations = ss.arrTrackProperties[i].numVariations;
        ds.arrTrackProperties[i].numChannels = ss.arrTrackProperties[i].numChannels;
        ds.arrTrackProperties[i].waveVariation = ss.arrTrackProperties[i].waveVariation;
        ds.arrTrackProperties[i].loopCount = ss.arrTrackProperties[i].loopCount;
    }

    free(raw);
    *out = dst;
    return S_OK_;
}

static i32 MEW4GAPI cue_SetOutputVoices(void* self, const XactVoiceSends* sends) {
    HostCallFp fp;
    if (!sends)
        return (i32)FACTCue_SetOutputVoices(((XactCueObj*)self)->cue, nullptr);
    if (sends->send_count > 0 && !sends->sends)
        return E_INVALIDARG_;
    if (sends->send_count > SIZE_MAX / sizeof(FAudioSendDescriptor))
        return E_OUTOFMEMORY_;
    FAudioSendDescriptor stack_descs[16];
    FAudioSendDescriptor* descs = sends->send_count <= 16
        ? stack_descs
        : (FAudioSendDescriptor*)malloc(sends->send_count * sizeof(FAudioSendDescriptor));
    if (!descs)
        return E_OUTOFMEMORY_;
    for (u32 i = 0; i < sends->send_count; i++) {
        descs[i].Flags = sends->sends[i].flags;
        descs[i].pOutputVoice = (FAudioVoice*)xaudio_unwrap_voice(sends->sends[i].output_voice);
    }
    FAudioVoiceSends fs = {sends->send_count, descs};
    i32 hr = (i32)FACTCue_SetOutputVoices(((XactCueObj*)self)->cue, &fs);
    if (descs != stack_descs)
        free(descs);
    return hr;
}

static i32 MEW4GAPI cue_SetOutputVoiceMatrix(void* self, void* dst_voice, u32 src_ch,
                                             u32 dst_ch, const float* matrix) {
    HostCallFp fp;
    FAudioVoice* v = (FAudioVoice*)xaudio_unwrap_voice(dst_voice);
    return (i32)FACTCue_SetOutputVoiceMatrix(((XactCueObj*)self)->cue, v, src_ch,
                                             dst_ch, matrix);
}

static void* g_cue_vtbl[] = {
    (void*)&cue_Play,
    (void*)&cue_Stop,
    (void*)&cue_GetState,
    (void*)&cue_Destroy,
    (void*)&cue_SetMatrixCoefficients,
    (void*)&cue_GetVariableIndex,
    (void*)&cue_SetVariable,
    (void*)&cue_GetVariable,
    (void*)&cue_Pause,
    (void*)&cue_GetProperties,
    (void*)&cue_SetOutputVoices,
    (void*)&cue_SetOutputVoiceMatrix,
};

static XactCueObj* wrap_cue(XactEngineObj* owner, XactSoundBankObj* bank, FACTCue* cue) {
    if (!cue)
        return nullptr;
    XactCueObj* obj = (XactCueObj*)calloc(1, sizeof(XactCueObj));
    if (!obj)
        return nullptr;
    obj->vtbl = g_cue_vtbl;
    obj->cue = cue;
    obj->owner = owner;
    obj->bank = bank;
    mew4g_mutex_lock(&g_xact_lock);
    obj->next = owner->cues;
    owner->cues = obj;
    mew4g_mutex_unlock(&g_xact_lock);
    return obj;
}

// ── IXACT3Wave ─────────────────────────────────────────────────────────

static i32 MEW4GAPI wave_Destroy(void* self) {
    HostCallFp fp;
    XactWaveObj* obj = (XactWaveObj*)self;
    i32 hr = (i32)FACTWave_Destroy(obj->wave);
    mew4g_mutex_lock(&g_xact_lock);
    if (obj->owner)
        list_remove(&obj->owner->waves, obj);
    mew4g_mutex_unlock(&g_xact_lock);
    free(obj);
    return hr;
}

static i32 MEW4GAPI wave_Play(void* self) {
    HostCallFp fp;
    return (i32)FACTWave_Play(((XactWaveObj*)self)->wave);
}

static i32 MEW4GAPI wave_Stop(void* self, u32 flags) {
    HostCallFp fp;
    return (i32)FACTWave_Stop(((XactWaveObj*)self)->wave, flags);
}

static i32 MEW4GAPI wave_Pause(void* self, BOOL pause) {
    HostCallFp fp;
    return (i32)FACTWave_Pause(((XactWaveObj*)self)->wave, pause);
}

static i32 MEW4GAPI wave_GetState(void* self, u32* state) {
    HostCallFp fp;
    return (i32)FACTWave_GetState(((XactWaveObj*)self)->wave, state);
}

static i32 MEW4GAPI wave_SetPitch(void* self, i16 pitch) {
    HostCallFp fp;
    return (i32)FACTWave_SetPitch(((XactWaveObj*)self)->wave, pitch);
}

static i32 MEW4GAPI wave_SetVolume(void* self, float volume) {
    HostCallFp fp;
    return (i32)FACTWave_SetVolume(((XactWaveObj*)self)->wave, volume);
}

static i32 MEW4GAPI wave_SetMatrixCoefficients(void* self, u32 src_ch, u32 dst_ch,
                                               float* matrix) {
    HostCallFp fp;
    return (i32)FACTWave_SetMatrixCoefficients(((XactWaveObj*)self)->wave, src_ch,
                                               dst_ch, matrix);
}

static i32 MEW4GAPI wave_GetProperties(void* self, XactWaveInstanceProperties* out) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    FACTWaveInstanceProperties raw = {};
    i32 hr = (i32)FACTWave_GetProperties(((XactWaveObj*)self)->wave, &raw);
    if (hr >= 0) {
        copy_wave_props(&out->properties, &raw.properties);
        out->backgroundMusic = raw.backgroundMusic;
    }
    return hr;
}

static void* g_wave_vtbl[] = {
    (void*)&wave_Destroy,
    (void*)&wave_Play,
    (void*)&wave_Stop,
    (void*)&wave_Pause,
    (void*)&wave_GetState,
    (void*)&wave_SetPitch,
    (void*)&wave_SetVolume,
    (void*)&wave_SetMatrixCoefficients,
    (void*)&wave_GetProperties,
};

static XactWaveObj* wrap_wave(XactEngineObj* owner, XactWaveBankObj* bank, FACTWave* wave) {
    if (!wave)
        return nullptr;
    XactWaveObj* obj = (XactWaveObj*)calloc(1, sizeof(XactWaveObj));
    if (!obj)
        return nullptr;
    obj->vtbl = g_wave_vtbl;
    obj->wave = wave;
    obj->owner = owner;
    obj->bank = bank;
    mew4g_mutex_lock(&g_xact_lock);
    obj->next = owner->waves;
    owner->waves = obj;
    mew4g_mutex_unlock(&g_xact_lock);
    return obj;
}

// ── IXACT3WaveBank ─────────────────────────────────────────────────────

static i32 MEW4GAPI wb_Destroy(void* self) {
    HostCallFp fp;
    XactWaveBankObj* obj = (XactWaveBankObj*)self;
    i32 hr = (i32)FACTWaveBank_Destroy(obj->wb);
    XactWaveObj* dead_waves = nullptr;
    mew4g_mutex_lock(&g_xact_lock);
    if (obj->owner) {
        list_remove(&obj->owner->wave_banks, obj);
        // FACTWaveBank_Destroy synchronously destroys standalone waves from this bank.
        for (XactWaveObj** pp = &obj->owner->waves; *pp;) {
            if ((*pp)->bank == obj) {
                XactWaveObj* w = *pp;
                *pp = w->next;
                w->next = dead_waves;
                dead_waves = w;
            } else {
                pp = &(*pp)->next;
            }
        }
    }
    mew4g_mutex_unlock(&g_xact_lock);
    free_list(dead_waves);
    free(obj);
    return hr;
}

static i32 MEW4GAPI wb_GetState(void* self, u32* state) {
    HostCallFp fp;
    return (i32)FACTWaveBank_GetState(((XactWaveBankObj*)self)->wb, state);
}

static i32 MEW4GAPI wb_GetNumWaves(void* self, u16* num) {
    HostCallFp fp;
    return (i32)FACTWaveBank_GetNumWaves(((XactWaveBankObj*)self)->wb, num);
}

static u16 MEW4GAPI wb_GetWaveIndex(void* self, const char* name) {
    HostCallFp fp;
    return FACTWaveBank_GetWaveIndex(((XactWaveBankObj*)self)->wb, name);
}

static i32 MEW4GAPI wb_GetWaveProperties(void* self, u16 idx,
                                         XactWaveProperties* out) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    FACTWaveProperties raw = {};
    i32 hr = (i32)FACTWaveBank_GetWaveProperties(((XactWaveBankObj*)self)->wb, idx, &raw);
    if (hr >= 0)
        copy_wave_props(out, &raw);
    return hr;
}

static i32 MEW4GAPI wb_Prepare(void* self, u16 idx, u32 flags, u32 play_offset,
                               u8 loop_count, void** out_wave) {
    HostCallFp fp;
    if (!out_wave)
        return E_POINTER_;
    *out_wave = nullptr;
    XactWaveBankObj* obj = (XactWaveBankObj*)self;
    FACTWave* fw = nullptr;
    i32 hr = (i32)FACTWaveBank_Prepare(obj->wb, idx, flags, play_offset, loop_count,
                                       &fw);
    if (hr >= 0 && fw) {
        XactWaveObj* w = wrap_wave(obj->owner, obj, fw);
        if (!w) {
            FACTWave_Destroy(fw);
            return E_OUTOFMEMORY_;
        }
        *out_wave = w;
    }
    return hr;
}

static i32 MEW4GAPI wb_Play(void* self, u16 idx, u32 flags, u32 play_offset,
                            u8 loop_count, void** out_wave) {
    HostCallFp fp;
    if (out_wave)
        *out_wave = nullptr;
    XactWaveBankObj* obj = (XactWaveBankObj*)self;
    FACTWave* fw = nullptr;
    i32 hr = (i32)FACTWaveBank_Play(obj->wb, idx, flags, play_offset, loop_count,
                                    out_wave ? &fw : nullptr);
    if (hr >= 0 && out_wave && fw) {
        XactWaveObj* w = wrap_wave(obj->owner, obj, fw);
        if (!w) {
            FACTWave_Destroy(fw);
            return E_OUTOFMEMORY_;
        }
        *out_wave = w;
    }
    return hr;
}

static i32 MEW4GAPI wb_Stop(void* self, u16 idx, u32 flags) {
    HostCallFp fp;
    return (i32)FACTWaveBank_Stop(((XactWaveBankObj*)self)->wb, idx, flags);
}

static void* g_wb_vtbl[] = {
    (void*)&wb_Destroy,
    (void*)&wb_GetNumWaves,
    (void*)&wb_GetWaveIndex,
    (void*)&wb_GetWaveProperties,
    (void*)&wb_Prepare,
    (void*)&wb_Play,
    (void*)&wb_Stop,
    (void*)&wb_GetState,
};

static XactWaveBankObj* wrap_wave_bank(XactEngineObj* owner, FACTWaveBank* wb) {
    if (!wb)
        return nullptr;
    XactWaveBankObj* obj = (XactWaveBankObj*)calloc(1, sizeof(XactWaveBankObj));
    if (!obj)
        return nullptr;
    obj->vtbl = g_wb_vtbl;
    obj->wb = wb;
    obj->owner = owner;
    mew4g_mutex_lock(&g_xact_lock);
    obj->next = owner->wave_banks;
    owner->wave_banks = obj;
    mew4g_mutex_unlock(&g_xact_lock);
    return obj;
}

// ── IXACT3SoundBank ────────────────────────────────────────────────────

static u16 MEW4GAPI sb_GetCueIndex(void* self, const char* name) {
    HostCallFp fp;
    return FACTSoundBank_GetCueIndex(((XactSoundBankObj*)self)->sb, name);
}

static i32 MEW4GAPI sb_GetNumCues(void* self, u16* num) {
    HostCallFp fp;
    return (i32)FACTSoundBank_GetNumCues(((XactSoundBankObj*)self)->sb, num);
}

static i32 MEW4GAPI sb_GetCueProperties(void* self, u16 idx,
                                        XactCueProperties* out) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    FACTCueProperties raw = {};
    i32 hr = (i32)FACTSoundBank_GetCueProperties(((XactSoundBankObj*)self)->sb, idx, &raw);
    if (hr >= 0)
        copy_cue_props(out, &raw);
    return hr;
}

static i32 MEW4GAPI sb_Prepare(void* self, u16 idx, u32 flags, i32 time_offset,
                               void** out_cue) {
    HostCallFp fp;
    if (!out_cue)
        return E_POINTER_;
    *out_cue = nullptr;
    XactSoundBankObj* obj = (XactSoundBankObj*)self;
    FACTCue* fc = nullptr;
    i32 hr = (i32)FACTSoundBank_Prepare(obj->sb, idx, flags, time_offset, &fc);
    if (hr >= 0 && fc) {
        XactCueObj* c = wrap_cue(obj->owner, obj, fc);
        if (!c) {
            FACTCue_Destroy(fc);
            return E_OUTOFMEMORY_;
        }
        *out_cue = c;
    }
    return hr;
}

static i32 MEW4GAPI sb_Play(void* self, u16 idx, u32 flags, i32 time_offset,
                            void** out_cue) {
    HostCallFp fp;
    if (out_cue)
        *out_cue = nullptr;
    XactSoundBankObj* obj = (XactSoundBankObj*)self;
    FACTCue* fc = nullptr;
    i32 hr = (i32)FACTSoundBank_Play(obj->sb, idx, flags, time_offset,
                                     out_cue ? &fc : nullptr);
    if (hr >= 0 && out_cue && fc) {
        XactCueObj* c = wrap_cue(obj->owner, obj, fc);
        if (!c) {
            FACTCue_Destroy(fc);
            return E_OUTOFMEMORY_;
        }
        *out_cue = c;
    }
    return hr;
}

static i32 MEW4GAPI sb_Stop(void* self, u16 idx, u32 flags) {
    HostCallFp fp;
    return (i32)FACTSoundBank_Stop(((XactSoundBankObj*)self)->sb, idx, flags);
}

static i32 MEW4GAPI sb_Destroy(void* self) {
    HostCallFp fp;
    XactSoundBankObj* obj = (XactSoundBankObj*)self;
    i32 hr = (i32)FACTSoundBank_Destroy(obj->sb);
    XactCueObj* dead_cues = nullptr;
    mew4g_mutex_lock(&g_xact_lock);
    if (obj->owner) {
        list_remove(&obj->owner->sound_banks, obj);
        // FACTSoundBank_Destroy synchronously destroys all cues from this bank.
        for (XactCueObj** pp = &obj->owner->cues; *pp;) {
            if ((*pp)->bank == obj) {
                XactCueObj* c = *pp;
                *pp = c->next;
                c->next = dead_cues;
                dead_cues = c;
            } else {
                pp = &(*pp)->next;
            }
        }
    }
    mew4g_mutex_unlock(&g_xact_lock);
    free_list(dead_cues);
    free(obj);
    return hr;
}

static i32 MEW4GAPI sb_GetState(void* self, u32* state) {
    HostCallFp fp;
    return (i32)FACTSoundBank_GetState(((XactSoundBankObj*)self)->sb, state);
}

static void* g_sb_vtbl[] = {
    (void*)&sb_GetCueIndex,
    (void*)&sb_GetNumCues,
    (void*)&sb_GetCueProperties,
    (void*)&sb_Prepare,
    (void*)&sb_Play,
    (void*)&sb_Stop,
    (void*)&sb_Destroy,
    (void*)&sb_GetState,
};

static XactSoundBankObj* wrap_sound_bank(XactEngineObj* owner, FACTSoundBank* sb) {
    if (!sb)
        return nullptr;
    XactSoundBankObj* obj = (XactSoundBankObj*)calloc(1, sizeof(XactSoundBankObj));
    if (!obj)
        return nullptr;
    obj->vtbl = g_sb_vtbl;
    obj->sb = sb;
    obj->owner = owner;
    mew4g_mutex_lock(&g_xact_lock);
    obj->next = owner->sound_banks;
    owner->sound_banks = obj;
    mew4g_mutex_unlock(&g_xact_lock);
    return obj;
}

// ── IXACT3Engine ───────────────────────────────────────────────────────

static i32 MEW4GAPI eng_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    if (!iid)
        return E_INVALIDARG_;
    if (is_xact_engine_iid(iid)) {
        XactEngineObj* obj = (XactEngineObj*)self;
        __atomic_add_fetch(&obj->refs, 1, __ATOMIC_ACQ_REL);
        *out = self;
        return S_OK_;
    }
    return E_NOINTERFACE_;
}

static u32 MEW4GAPI eng_AddRef(void* self) {
    XactEngineObj* obj = (XactEngineObj*)self;
    return __atomic_add_fetch(&obj->refs, 1, __ATOMIC_ACQ_REL);
}

static u32 MEW4GAPI eng_Release(void* self) {
    HostCallFp fp;
    XactEngineObj* obj = (XactEngineObj*)self;
    u32 r = __atomic_sub_fetch(&obj->refs, 1, __ATOMIC_ACQ_REL);
    if (r == 0) {
        // Release FACT first so shutdown/destroy notifications still resolve
        // wrappers and reach the guest callback before teardown completes.
        if (obj->engine)
            FACTAudioEngine_Release(obj->engine);
        mew4g_mutex_lock(&g_xact_lock);
        for (XactEngineObj** pp = &g_engines; *pp; pp = &(*pp)->next_engine) {
            if (*pp == obj) {
                *pp = obj->next_engine;
                obj->next_engine = nullptr;
                break;
            }
        }
        if (g_active_engine == obj)
            g_active_engine = g_engines;
        mew4g_mutex_unlock(&g_xact_lock);
        free_engine_children(obj);
        free(obj);
    }
    return r;
}

static i32 MEW4GAPI eng_GetRendererCount(void* self, u16* count) {
    HostCallFp fp;
    if (!count)
        return E_POINTER_;
    return (i32)FACTAudioEngine_GetRendererCount(((XactEngineObj*)self)->engine, count);
}

static i32 MEW4GAPI eng_GetRendererDetails(void* self, u16 idx,
                                           XactRendererDetails* out) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    FACTRendererDetails raw = {};
    i32 hr = (i32)FACTAudioEngine_GetRendererDetails(((XactEngineObj*)self)->engine,
                                                     idx, &raw);
    if (hr >= 0) {
        memcpy(out->rendererID, raw.rendererID, sizeof(out->rendererID));
        memcpy(out->displayName, raw.displayName, sizeof(out->displayName));
        out->defaultDevice = raw.defaultDevice;
    }
    return hr;
}

static i32 MEW4GAPI eng_GetFinalMixFormat(void* self, void* fmt) {
    HostCallFp fp;
    if (!fmt)
        return E_POINTER_;
    return (i32)FACTAudioEngine_GetFinalMixFormat(((XactEngineObj*)self)->engine,
                                                  (FAudioWaveFormatExtensible*)fmt);
}

static i32 MEW4GAPI eng_Initialize(void* self, const XactRuntimeParameters* p) {
    HostCallFp fp;
    if (!p)
        return E_INVALIDARG_;
    XactEngineObj* obj = (XactEngineObj*)self;

    mew4g_mutex_lock(&g_xact_lock);
    XactNotificationFn prev_notify = obj->guest_notify;
    XactReadFileFn prev_read = obj->guest_read_file;
    XactGetOverlappedFn prev_ovl = obj->guest_get_overlapped;
    XactEngineObj* prev_active = g_active_engine;
    obj->guest_notify = p->fnNotificationCallback;
    obj->guest_read_file = p->fileIOCallbacks.readFileCallback;
    obj->guest_get_overlapped = p->fileIOCallbacks.getOverlappedResultCallback;
    g_active_engine = obj;
    mew4g_mutex_unlock(&g_xact_lock);

    FACTRuntimeParameters fp_params = {};
    fp_params.lookAheadTime = p->lookAheadTime;
    fp_params.pGlobalSettingsBuffer = p->pGlobalSettingsBuffer;
    fp_params.globalSettingsBufferSize = p->globalSettingsBufferSize;
    fp_params.globalSettingsFlags = p->globalSettingsFlags;
    fp_params.globalSettingsAllocAttributes = p->globalSettingsAllocAttributes;
    fp_params.fileIOCallbacks.readFileCallback = xact_read_file_trampoline;
    fp_params.fileIOCallbacks.getOverlappedResultCallback = xact_get_overlapped_trampoline;
    fp_params.fnNotificationCallback =
        p->fnNotificationCallback ? xact_notification_trampoline : nullptr;
    fp_params.pRendererID = (int16_t*)p->pRendererID;
    // XACT 3.0's XACT_RUNTIME_PARAMETERS ends at pRendererID; pXAudio2 and
    // pMasteringVoice were added in 3.1. Also only forward pMasteringVoice
    // when pXAudio2 is supplied (FACT asserts pMasteringVoice == NULL otherwise).
    if (!obj->is_v30 && p->pXAudio2) {
        fp_params.pXAudio2 = (FAudio*)xaudio_unwrap_engine(p->pXAudio2);
        fp_params.pMasteringVoice =
            (FAudioMasteringVoice*)xaudio_unwrap_voice(p->pMasteringVoice);
    }

    i32 hr = (i32)FACTAudioEngine_Initialize(obj->engine, &fp_params);
    if (hr < 0) {
        mew4g_mutex_lock(&g_xact_lock);
        obj->guest_notify = prev_notify;
        obj->guest_read_file = prev_read;
        obj->guest_get_overlapped = prev_ovl;
        if (g_active_engine == obj)
            g_active_engine = prev_active;
        mew4g_mutex_unlock(&g_xact_lock);
    }
    LOG_INFO("xact: Initialize -> %08x (globalSettings=%u bytes)", (u32)hr,
             p->globalSettingsBufferSize);
    return hr;
}

static i32 MEW4GAPI eng_ShutDown(void* self) {
    HostCallFp fp;
    XactEngineObj* obj = (XactEngineObj*)self;
    i32 hr = (i32)FACTAudioEngine_ShutDown(obj->engine);
    // FACTAudioEngine_ShutDown synchronously destroys all banks, cues, and waves.
    free_engine_children(obj);
    return hr;
}

static i32 MEW4GAPI eng_DoWork(void* self) {
    HostCallFp fp;
    return (i32)FACTAudioEngine_DoWork(((XactEngineObj*)self)->engine);
}

static i32 MEW4GAPI eng_CreateSoundBank(void* self, const void* buf, u32 size,
                                        u32 flags, u32 alloc_attrs, void** out) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    XactEngineObj* obj = (XactEngineObj*)self;
    FACTSoundBank* sb = nullptr;
    i32 hr = (i32)FACTAudioEngine_CreateSoundBank(obj->engine, buf, size, flags,
                                                  alloc_attrs, &sb);
    if (hr >= 0 && sb) {
        XactSoundBankObj* w = wrap_sound_bank(obj, sb);
        if (!w) {
            FACTSoundBank_Destroy(sb);
            return E_OUTOFMEMORY_;
        }
        *out = w;
    }
    return hr;
}

static i32 MEW4GAPI eng_CreateInMemoryWaveBank(void* self, const void* buf, u32 size,
                                               u32 flags, u32 alloc_attrs, void** out) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    XactEngineObj* obj = (XactEngineObj*)self;
    FACTWaveBank* wb = nullptr;
    i32 hr = (i32)FACTAudioEngine_CreateInMemoryWaveBank(obj->engine, buf, size, flags,
                                                         alloc_attrs, &wb);
    if (hr >= 0 && wb) {
        XactWaveBankObj* w = wrap_wave_bank(obj, wb);
        if (!w) {
            FACTWaveBank_Destroy(wb);
            return E_OUTOFMEMORY_;
        }
        *out = w;
    }
    return hr;
}

static i32 MEW4GAPI eng_CreateStreamingWaveBank(void* self,
                                                const XactStreamingParameters* parms,
                                                void** out) {
    HostCallFp fp;
    if (!parms || !out)
        return E_INVALIDARG_;
    *out = nullptr;
    XactEngineObj* obj = (XactEngineObj*)self;
    FACTStreamingParameters sp = {};
    sp.file = parms->file;
    sp.offset = parms->offset;
    sp.flags = parms->flags;
    sp.packetSize = parms->packetSize;
    FACTWaveBank* wb = nullptr;
    i32 hr = (i32)FACTAudioEngine_CreateStreamingWaveBank(obj->engine, &sp, &wb);
    if (hr >= 0 && wb) {
        XactWaveBankObj* w = wrap_wave_bank(obj, wb);
        if (!w) {
            FACTWaveBank_Destroy(wb);
            return E_OUTOFMEMORY_;
        }
        *out = w;
    }
    return hr;
}

static i32 MEW4GAPI eng_PrepareWave(void* self, u32 flags, const char* path,
                                    u16 packet_size, u32 align, u32 play_offset,
                                    u8 loop_count, void** out) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    XactEngineObj* obj = (XactEngineObj*)self;
    FACTWave* fw = nullptr;
    i32 hr = (i32)FACTAudioEngine_PrepareWave(obj->engine, flags, path, packet_size,
                                              align, play_offset, loop_count, &fw);
    if (hr >= 0 && !fw)
        return E_NOTIMPL_;
    if (hr >= 0 && fw) {
        XactWaveObj* w = wrap_wave(obj, nullptr, fw);
        if (!w) {
            FACTWave_Destroy(fw);
            return E_OUTOFMEMORY_;
        }
        *out = w;
    }
    return hr;
}

static i32 MEW4GAPI eng_PrepareInMemoryWave(void* self, u32 flags,
                                            FACTWaveBankEntry entry, u32* seek_table,
                                            u8* wave_data, u32 play_offset,
                                            u8 loop_count, void** out) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    XactEngineObj* obj = (XactEngineObj*)self;
    FACTWave* fw = nullptr;
    i32 hr = (i32)FACTAudioEngine_PrepareInMemoryWave(obj->engine, flags, entry,
                                                      seek_table, wave_data,
                                                      play_offset, loop_count, &fw);
    if (hr >= 0 && !fw)
        return E_NOTIMPL_;
    if (hr >= 0 && fw) {
        XactWaveObj* w = wrap_wave(obj, nullptr, fw);
        if (!w) {
            FACTWave_Destroy(fw);
            return E_OUTOFMEMORY_;
        }
        *out = w;
    }
    return hr;
}

static i32 MEW4GAPI eng_PrepareStreamingWave(void* self, u32 flags,
                                             FACTWaveBankEntry entry,
                                             XactStreamingParameters streaming_params,
                                             u32 align, u32* seek_table,
                                             u32 play_offset, u8 loop_count,
                                             void** out) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    XactEngineObj* obj = (XactEngineObj*)self;
    FACTStreamingParameters sp = {};
    sp.file = streaming_params.file;
    sp.offset = streaming_params.offset;
    sp.flags = streaming_params.flags;
    sp.packetSize = streaming_params.packetSize;
    FACTWave* fw = nullptr;
    i32 hr = (i32)FACTAudioEngine_PrepareStreamingWave(obj->engine, flags, entry, sp,
                                                       align, seek_table, nullptr,
                                                       play_offset, loop_count, &fw);
    if (hr >= 0 && !fw)
        return E_NOTIMPL_;
    if (hr >= 0 && fw) {
        XactWaveObj* w = wrap_wave(obj, nullptr, fw);
        if (!w) {
            FACTWave_Destroy(fw);
            return E_OUTOFMEMORY_;
        }
        *out = w;
    }
    return hr;
}

static void unwrap_notif_desc(XactEngineObj* eng, FACTNotificationDescription* dst,
                              const FACTNotificationDescription* src) {
    *dst = *src;
    mew4g_mutex_lock(&g_xact_lock);
    if (dst->pSoundBank && list_contains(eng->sound_banks, dst->pSoundBank))
        dst->pSoundBank = ((XactSoundBankObj*)dst->pSoundBank)->sb;
    if (dst->pWaveBank && list_contains(eng->wave_banks, dst->pWaveBank))
        dst->pWaveBank = ((XactWaveBankObj*)dst->pWaveBank)->wb;
    if (dst->pCue && list_contains(eng->cues, dst->pCue))
        dst->pCue = ((XactCueObj*)dst->pCue)->cue;
    if (dst->pWave && list_contains(eng->waves, dst->pWave))
        dst->pWave = ((XactWaveObj*)dst->pWave)->wave;
    mew4g_mutex_unlock(&g_xact_lock);
}

static i32 MEW4GAPI eng_RegisterNotification(void* self,
                                             const FACTNotificationDescription* desc) {
    HostCallFp fp;
    if (!desc)
        return E_INVALIDARG_;
    XactEngineObj* obj = (XactEngineObj*)self;
    FACTNotificationDescription unwrapped;
    unwrap_notif_desc(obj, &unwrapped, desc);
    return (i32)FACTAudioEngine_RegisterNotification(obj->engine, &unwrapped);
}

static i32 MEW4GAPI eng_UnRegisterNotification(void* self,
                                               const FACTNotificationDescription* desc) {
    HostCallFp fp;
    XactEngineObj* obj = (XactEngineObj*)self;
    if (!desc)
        return (i32)FACTAudioEngine_UnRegisterNotification(obj->engine, nullptr);
    FACTNotificationDescription unwrapped;
    unwrap_notif_desc(obj, &unwrapped, desc);
    return (i32)FACTAudioEngine_UnRegisterNotification(obj->engine, &unwrapped);
}

static u16 MEW4GAPI eng_GetCategory(void* self, const char* name) {
    HostCallFp fp;
    return FACTAudioEngine_GetCategory(((XactEngineObj*)self)->engine, name);
}

static i32 MEW4GAPI eng_Stop(void* self, u16 cat, u32 flags) {
    HostCallFp fp;
    return (i32)FACTAudioEngine_Stop(((XactEngineObj*)self)->engine, cat, flags);
}

static i32 MEW4GAPI eng_SetVolume(void* self, u16 cat, float vol) {
    HostCallFp fp;
    return (i32)FACTAudioEngine_SetVolume(((XactEngineObj*)self)->engine, cat, vol);
}

static i32 MEW4GAPI eng_Pause(void* self, u16 cat, BOOL pause) {
    HostCallFp fp;
    return (i32)FACTAudioEngine_Pause(((XactEngineObj*)self)->engine, cat, pause);
}

static u16 MEW4GAPI eng_GetGlobalVariableIndex(void* self, const char* name) {
    HostCallFp fp;
    return FACTAudioEngine_GetGlobalVariableIndex(((XactEngineObj*)self)->engine, name);
}

static i32 MEW4GAPI eng_SetGlobalVariable(void* self, u16 idx, float val) {
    HostCallFp fp;
    return (i32)FACTAudioEngine_SetGlobalVariable(((XactEngineObj*)self)->engine, idx, val);
}

static i32 MEW4GAPI eng_GetGlobalVariable(void* self, u16 idx, float* val) {
    HostCallFp fp;
    return (i32)FACTAudioEngine_GetGlobalVariable(((XactEngineObj*)self)->engine, idx, val);
}

static void* g_eng_vtbl[] = {
    (void*)&eng_QueryInterface,
    (void*)&eng_AddRef,
    (void*)&eng_Release,
    (void*)&eng_GetRendererCount,
    (void*)&eng_GetRendererDetails,
    (void*)&eng_GetFinalMixFormat,
    (void*)&eng_Initialize,
    (void*)&eng_ShutDown,
    (void*)&eng_DoWork,
    (void*)&eng_CreateSoundBank,
    (void*)&eng_CreateInMemoryWaveBank,
    (void*)&eng_CreateStreamingWaveBank,
    (void*)&eng_PrepareWave,
    (void*)&eng_PrepareInMemoryWave,
    (void*)&eng_PrepareStreamingWave,
    (void*)&eng_RegisterNotification,
    (void*)&eng_UnRegisterNotification,
    (void*)&eng_GetCategory,
    (void*)&eng_Stop,
    (void*)&eng_SetVolume,
    (void*)&eng_Pause,
    (void*)&eng_GetGlobalVariableIndex,
    (void*)&eng_SetGlobalVariable,
    (void*)&eng_GetGlobalVariable,
};

} // namespace

bool xact_is_clsid(const GUID* clsid) {
    return guid_eq(clsid, &CLSID_XACTEngine30_) ||
           guid_eq(clsid, &CLSID_XACTEngine31_) ||
           guid_eq(clsid, &CLSID_XACTEngine32_) ||
           guid_eq(clsid, &CLSID_XACTEngine33_) ||
           guid_eq(clsid, &CLSID_XACTEngine34_) ||
           guid_eq(clsid, &CLSID_XACTEngine35_) ||
           guid_eq(clsid, &CLSID_XACTEngine36_) ||
           guid_eq(clsid, &CLSID_XACTEngine37_);
}

i32 xact_create(const GUID* clsid, const GUID* iid, void** out) {
    HostCallFp fp;
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    if (!clsid || !iid)
        return E_INVALIDARG_;
    if (!is_xact_engine_iid(iid)) {
        LOG_WARN("xact: unsupported IID %08x-%04x-%04x-%02x%02x", iid->Data1,
                 iid->Data2, iid->Data3, iid->Data4[0], iid->Data4[1]);
        return E_NOINTERFACE_;
    }

    FACTAudioEngine* fact_engine = nullptr;
    u32 hr = FACTCreateEngineWithCustomAllocatorEXT(0, &fact_engine, fact_alloc,
                                                    fact_free, fact_realloc);
    if (hr != 0 || !fact_engine) {
        LOG_WARN("xact: FACTCreateEngine failed (%08x)", hr);
        return hr ? (i32)hr : E_OUTOFMEMORY_;
    }

    XactEngineObj* obj = (XactEngineObj*)calloc(1, sizeof(XactEngineObj));
    if (!obj) {
        FACTAudioEngine_Release(fact_engine);
        return E_OUTOFMEMORY_;
    }
    obj->vtbl = g_eng_vtbl;
    obj->engine = fact_engine;
    obj->refs = 1;
    obj->is_v30 = guid_eq(clsid, &CLSID_XACTEngine30_) ||
                  guid_eq(iid, &IID_IXACT3Engine30_);
    mew4g_mutex_lock(&g_xact_lock);
    obj->next_engine = g_engines;
    g_engines = obj;
    mew4g_mutex_unlock(&g_xact_lock);
    *out = obj;
    LOG_INFO("xact: created FAudio-backed IXACT3Engine");
    return S_OK_;
}

#endif // MEW4G_NO_FAUDIO
