#include "win32/openal_driver.h"
#include "core/fp_state.h"
#include "config.h"

#ifdef MEW4G_NO_OPENAL

// OpenAL is disabled at build time (MEW4G_ENABLE_OPENAL=OFF). dsoal is then
// disabled as well; games fall back to the silent waveOut path.
void openal_driver_init(void) {}

#else // !MEW4G_NO_OPENAL

#include "win32/win32.h"
#include "core/log.h"
#include "module/module.h"

#include <AL/al.h>
#include <AL/alc.h>
#ifndef AL_ALEXT_PROTOTYPES
#define AL_ALEXT_PROTOTYPES
#endif
#include <AL/alext.h>

// dsoal loads its OpenAL backend with LoadLibraryW("dsoal-aldrv.dll") and
// resolves every entry point with GetProcAddress(). This module supplies that
// surface from the vendored OpenAL Soft build, which CMake compiles into a
// static library and links into the runtime: the exports are the real symbols,
// so there is nothing to dlopen and no name lookup that can fail at run time.
//
// The functions are plain C-cdecl host functions: dsoal calls them through
// function pointers, so keeping the host calling convention is both correct and
// the cheapest possible shim.

// EAX lives in the OpenAL build (ALSOFT_EAX=ON) but only declares its entry
// points from a C++-only internal header, so repeat the declarations here.
struct _GUID;
extern "C" ALenum EAXSet(_GUID const* property_set_id, ALuint property_id,
                         ALuint source_id, ALvoid* value, ALuint value_size);
extern "C" ALenum EAXGet(_GUID const* property_set_id, ALuint property_id,
                         ALuint source_id, ALvoid* value, ALuint value_size);
// Same for the EAX-RAM buffer storage calls (al/eax/x_ram.h).
extern "C" ALboolean EAXSetBufferMode(ALsizei n, const ALuint* buffers,
                                       ALint value) noexcept;
extern "C" ALenum EAXGetBufferMode(ALuint buffer, ALint* pReserved) noexcept;

// And for the map-buffer extension, whose prototypes live in the C++-only
// internal header alc/inprogext.h.
typedef unsigned int ALbitfieldSOFT;
extern "C" void alBufferStorageSOFT(ALuint buffer, ALenum format,
                                     const ALvoid* data, ALsizei size,
                                     ALsizei freq,
                                     ALbitfieldSOFT flags) noexcept;
extern "C" void* alMapBufferSOFT(ALuint buffer, ALsizei offset, ALsizei length,
                                 ALbitfieldSOFT access) noexcept;
extern "C" void alUnmapBufferSOFT(ALuint buffer) noexcept;
extern "C" void alFlushMappedBufferSOFT(ALuint buffer, ALsizei offset,
                                        ALsizei length) noexcept;
extern "C" void alBufferStorageDirectSOFT(
    ALCcontext* context, ALuint buffer, ALenum format, const ALvoid* data,
    ALsizei size, ALsizei freq, ALbitfieldSOFT flags) noexcept;
extern "C" void* alMapBufferDirectSOFT(ALCcontext* context, ALuint buffer,
                                        ALsizei offset, ALsizei length,
                                        ALbitfieldSOFT access) noexcept;
extern "C" void alUnmapBufferDirectSOFT(ALCcontext* context,
                                         ALuint buffer) noexcept;
extern "C" void alFlushMappedBufferDirectSOFT(ALCcontext* context,
                                              ALuint buffer, ALsizei offset,
                                              ALsizei length) noexcept;

namespace {

// Every function OpenAL Soft exports (alc/export_list.h), so any lookup through
// GetProcAddress resolves instead of falling back to an unhandled stub.
#define MEW4G_OPENAL_ENTRIES(X) \
    X(alcCreateContext) \
    X(alcMakeContextCurrent) \
    X(alcProcessContext) \
    X(alcSuspendContext) \
    X(alcDestroyContext) \
    X(alcGetCurrentContext) \
    X(alcGetContextsDevice) \
    X(alcOpenDevice) \
    X(alcCloseDevice) \
    X(alcGetError) \
    X(alcIsExtensionPresent) \
    X(alcGetProcAddress) \
    X(alcGetEnumValue) \
    X(alcGetString) \
    X(alcGetIntegerv) \
    X(alcCaptureOpenDevice) \
    X(alcCaptureCloseDevice) \
    X(alcCaptureStart) \
    X(alcCaptureStop) \
    X(alcCaptureSamples) \
    X(alcSetThreadContext) \
    X(alcGetThreadContext) \
    X(alcLoopbackOpenDeviceSOFT) \
    X(alcIsRenderFormatSupportedSOFT) \
    X(alcRenderSamplesSOFT) \
    X(alcDevicePauseSOFT) \
    X(alcDeviceResumeSOFT) \
    X(alcGetStringiSOFT) \
    X(alcResetDeviceSOFT) \
    X(alcGetInteger64vSOFT) \
    X(alcReopenDeviceSOFT) \
    X(alcEventIsSupportedSOFT) \
    X(alcEventControlSOFT) \
    X(alcEventCallbackSOFT) \
    X(alEnable) \
    X(alDisable) \
    X(alIsEnabled) \
    X(alGetString) \
    X(alGetBooleanv) \
    X(alGetIntegerv) \
    X(alGetFloatv) \
    X(alGetDoublev) \
    X(alGetBoolean) \
    X(alGetInteger) \
    X(alGetFloat) \
    X(alGetDouble) \
    X(alGetError) \
    X(alIsExtensionPresent) \
    X(alGetProcAddress) \
    X(alGetEnumValue) \
    X(alListenerf) \
    X(alListener3f) \
    X(alListenerfv) \
    X(alListeneri) \
    X(alListener3i) \
    X(alListeneriv) \
    X(alGetListenerf) \
    X(alGetListener3f) \
    X(alGetListenerfv) \
    X(alGetListeneri) \
    X(alGetListener3i) \
    X(alGetListeneriv) \
    X(alGenSources) \
    X(alDeleteSources) \
    X(alIsSource) \
    X(alSourcef) \
    X(alSource3f) \
    X(alSourcefv) \
    X(alSourcei) \
    X(alSource3i) \
    X(alSourceiv) \
    X(alGetSourcef) \
    X(alGetSource3f) \
    X(alGetSourcefv) \
    X(alGetSourcei) \
    X(alGetSource3i) \
    X(alGetSourceiv) \
    X(alSourcePlayv) \
    X(alSourceStopv) \
    X(alSourceRewindv) \
    X(alSourcePausev) \
    X(alSourcePlay) \
    X(alSourceStop) \
    X(alSourceRewind) \
    X(alSourcePause) \
    X(alSourceQueueBuffers) \
    X(alSourceUnqueueBuffers) \
    X(alGenBuffers) \
    X(alDeleteBuffers) \
    X(alIsBuffer) \
    X(alBufferData) \
    X(alBufferf) \
    X(alBuffer3f) \
    X(alBufferfv) \
    X(alBufferi) \
    X(alBuffer3i) \
    X(alBufferiv) \
    X(alGetBufferf) \
    X(alGetBuffer3f) \
    X(alGetBufferfv) \
    X(alGetBufferi) \
    X(alGetBuffer3i) \
    X(alGetBufferiv) \
    X(alDopplerFactor) \
    X(alDopplerVelocity) \
    X(alSpeedOfSound) \
    X(alDistanceModel) \
    X(alGenFilters) \
    X(alDeleteFilters) \
    X(alIsFilter) \
    X(alFilteri) \
    X(alFilteriv) \
    X(alFilterf) \
    X(alFilterfv) \
    X(alGetFilteri) \
    X(alGetFilteriv) \
    X(alGetFilterf) \
    X(alGetFilterfv) \
    X(alGenEffects) \
    X(alDeleteEffects) \
    X(alIsEffect) \
    X(alEffecti) \
    X(alEffectiv) \
    X(alEffectf) \
    X(alEffectfv) \
    X(alGetEffecti) \
    X(alGetEffectiv) \
    X(alGetEffectf) \
    X(alGetEffectfv) \
    X(alGenAuxiliaryEffectSlots) \
    X(alDeleteAuxiliaryEffectSlots) \
    X(alIsAuxiliaryEffectSlot) \
    X(alAuxiliaryEffectSloti) \
    X(alAuxiliaryEffectSlotiv) \
    X(alAuxiliaryEffectSlotf) \
    X(alAuxiliaryEffectSlotfv) \
    X(alGetAuxiliaryEffectSloti) \
    X(alGetAuxiliaryEffectSlotiv) \
    X(alGetAuxiliaryEffectSlotf) \
    X(alGetAuxiliaryEffectSlotfv) \
    X(alDeferUpdatesSOFT) \
    X(alProcessUpdatesSOFT) \
    X(alSourcedSOFT) \
    X(alSource3dSOFT) \
    X(alSourcedvSOFT) \
    X(alGetSourcedSOFT) \
    X(alGetSource3dSOFT) \
    X(alGetSourcedvSOFT) \
    X(alSourcei64SOFT) \
    X(alSource3i64SOFT) \
    X(alSourcei64vSOFT) \
    X(alGetSourcei64SOFT) \
    X(alGetSource3i64SOFT) \
    X(alGetSourcei64vSOFT) \
    X(alGetStringiSOFT) \
    X(alBufferStorageSOFT) \
    X(alMapBufferSOFT) \
    X(alUnmapBufferSOFT) \
    X(alFlushMappedBufferSOFT) \
    X(alEventControlSOFT) \
    X(alEventCallbackSOFT) \
    X(alGetPointerSOFT) \
    X(alGetPointervSOFT) \
    X(alBufferCallbackSOFT) \
    X(alGetBufferPtrSOFT) \
    X(alGetBuffer3PtrSOFT) \
    X(alGetBufferPtrvSOFT) \
    X(alSourcePlayAtTimeSOFT) \
    X(alSourcePlayAtTimevSOFT) \
    X(alBufferSubDataSOFT) \
    X(alBufferDataStatic) \
    X(alDebugMessageCallbackEXT) \
    X(alDebugMessageInsertEXT) \
    X(alDebugMessageControlEXT) \
    X(alPushDebugGroupEXT) \
    X(alPopDebugGroupEXT) \
    X(alGetDebugMessageLogEXT) \
    X(alObjectLabelEXT) \
    X(alGetObjectLabelEXT) \
    X(alGetPointerEXT) \
    X(alGetPointervEXT) \
    X(alcGetProcAddress2) \
    X(alEnableDirect) \
    X(alDisableDirect) \
    X(alIsEnabledDirect) \
    X(alDopplerFactorDirect) \
    X(alSpeedOfSoundDirect) \
    X(alDistanceModelDirect) \
    X(alGetStringDirect) \
    X(alGetBooleanvDirect) \
    X(alGetIntegervDirect) \
    X(alGetFloatvDirect) \
    X(alGetDoublevDirect) \
    X(alGetBooleanDirect) \
    X(alGetIntegerDirect) \
    X(alGetFloatDirect) \
    X(alGetDoubleDirect) \
    X(alGetErrorDirect) \
    X(alIsExtensionPresentDirect) \
    X(alGetProcAddressDirect) \
    X(alGetEnumValueDirect) \
    X(alListeneriDirect) \
    X(alListener3iDirect) \
    X(alListenerivDirect) \
    X(alListenerfDirect) \
    X(alListener3fDirect) \
    X(alListenerfvDirect) \
    X(alGetListeneriDirect) \
    X(alGetListener3iDirect) \
    X(alGetListenerivDirect) \
    X(alGetListenerfDirect) \
    X(alGetListener3fDirect) \
    X(alGetListenerfvDirect) \
    X(alGenBuffersDirect) \
    X(alDeleteBuffersDirect) \
    X(alIsBufferDirect) \
    X(alBufferDataDirect) \
    X(alBufferiDirect) \
    X(alBuffer3iDirect) \
    X(alBufferivDirect) \
    X(alBufferfDirect) \
    X(alBuffer3fDirect) \
    X(alBufferfvDirect) \
    X(alGetBufferiDirect) \
    X(alGetBuffer3iDirect) \
    X(alGetBufferivDirect) \
    X(alGetBufferfDirect) \
    X(alGetBuffer3fDirect) \
    X(alGetBufferfvDirect) \
    X(alGenSourcesDirect) \
    X(alDeleteSourcesDirect) \
    X(alIsSourceDirect) \
    X(alSourcePlayDirect) \
    X(alSourceStopDirect) \
    X(alSourcePauseDirect) \
    X(alSourceRewindDirect) \
    X(alSourcePlayvDirect) \
    X(alSourceStopvDirect) \
    X(alSourcePausevDirect) \
    X(alSourceRewindvDirect) \
    X(alSourceiDirect) \
    X(alSource3iDirect) \
    X(alSourceivDirect) \
    X(alSourcefDirect) \
    X(alSource3fDirect) \
    X(alSourcefvDirect) \
    X(alGetSourceiDirect) \
    X(alGetSource3iDirect) \
    X(alGetSourceivDirect) \
    X(alGetSourcefDirect) \
    X(alGetSource3fDirect) \
    X(alGetSourcefvDirect) \
    X(alSourceQueueBuffersDirect) \
    X(alSourceUnqueueBuffersDirect) \
    X(alGenFiltersDirect) \
    X(alDeleteFiltersDirect) \
    X(alIsFilterDirect) \
    X(alFilteriDirect) \
    X(alFilterivDirect) \
    X(alFilterfDirect) \
    X(alFilterfvDirect) \
    X(alGetFilteriDirect) \
    X(alGetFilterivDirect) \
    X(alGetFilterfDirect) \
    X(alGetFilterfvDirect) \
    X(alGenEffectsDirect) \
    X(alDeleteEffectsDirect) \
    X(alIsEffectDirect) \
    X(alEffectiDirect) \
    X(alEffectivDirect) \
    X(alEffectfDirect) \
    X(alEffectfvDirect) \
    X(alGetEffectiDirect) \
    X(alGetEffectivDirect) \
    X(alGetEffectfDirect) \
    X(alGetEffectfvDirect) \
    X(alGenAuxiliaryEffectSlotsDirect) \
    X(alDeleteAuxiliaryEffectSlotsDirect) \
    X(alIsAuxiliaryEffectSlotDirect) \
    X(alAuxiliaryEffectSlotiDirect) \
    X(alAuxiliaryEffectSlotivDirect) \
    X(alAuxiliaryEffectSlotfDirect) \
    X(alAuxiliaryEffectSlotfvDirect) \
    X(alGetAuxiliaryEffectSlotiDirect) \
    X(alGetAuxiliaryEffectSlotivDirect) \
    X(alGetAuxiliaryEffectSlotfDirect) \
    X(alGetAuxiliaryEffectSlotfvDirect) \
    X(alDeferUpdatesDirectSOFT) \
    X(alProcessUpdatesDirectSOFT) \
    X(alGetStringiDirectSOFT) \
    X(alBufferDataStaticDirect) \
    X(alBufferCallbackDirectSOFT) \
    X(alBufferSubDataDirectSOFT) \
    X(alBufferStorageDirectSOFT) \
    X(alMapBufferDirectSOFT) \
    X(alUnmapBufferDirectSOFT) \
    X(alFlushMappedBufferDirectSOFT) \
    X(alSourcei64DirectSOFT) \
    X(alSource3i64DirectSOFT) \
    X(alSourcei64vDirectSOFT) \
    X(alSourcedDirectSOFT) \
    X(alSource3dDirectSOFT) \
    X(alSourcedvDirectSOFT) \
    X(alGetSourcei64DirectSOFT) \
    X(alGetSource3i64DirectSOFT) \
    X(alGetSourcei64vDirectSOFT) \
    X(alGetSourcedDirectSOFT) \
    X(alGetSource3dDirectSOFT) \
    X(alGetSourcedvDirectSOFT) \
    X(alSourcePlayAtTimeDirectSOFT) \
    X(alSourcePlayAtTimevDirectSOFT) \
    X(alEventControlDirectSOFT) \
    X(alEventCallbackDirectSOFT) \
    X(alDebugMessageCallbackDirectEXT) \
    X(alDebugMessageInsertDirectEXT) \
    X(alDebugMessageControlDirectEXT) \
    X(alPushDebugGroupDirectEXT) \
    X(alPopDebugGroupDirectEXT) \
    X(alGetDebugMessageLogDirectEXT) \
    X(alObjectLabelDirectEXT) \
    X(alGetObjectLabelDirectEXT) \
    X(alGetPointerDirectEXT) \
    X(alGetPointervDirectEXT) \
    X(EAXGet) \
    X(EAXSet) \
    X(EAXGetBufferMode) \
    X(EAXSetBufferMode) \
    X(EAXGetDirect) \
    X(EAXSetDirect) \
    X(EAXGetBufferModeDirect) \
    X(EAXSetBufferModeDirect)

struct OpenALEntry {
    const char* name;
    void* fn;
};

#define MEW4G_OPENAL_ENTRY(name) {#name, (void*)(uptr)(&name)},
const OpenALEntry kEntries[] = {
    MEW4G_OPENAL_ENTRIES(MEW4G_OPENAL_ENTRY)
};
#undef MEW4G_OPENAL_ENTRY

constexpr u32 kEntryCount = (u32)ARRAY_SIZE(kEntries);

ModuleExport g_exports[kEntryCount];

// Single audio output: every playback device name maps to the bridge default.
extern "C" ALCdevice* MEW4GCDECL openal_open_device(const char* name) {
    HostCallFp fp;
    (void)name;
    return alcOpenDevice(nullptr);
}

} // namespace

void openal_driver_init(void) {
    for (u32 i = 0; i < kEntryCount; i++) {
        g_exports[i].name = kEntries[i].name;
        g_exports[i].ordinal = 0;
        g_exports[i].fn = kEntries[i].fn;
        g_exports[i].forwarder = nullptr;
    }
    for (u32 i = 0; i < kEntryCount; i++) {
        if (strcmp(g_exports[i].name, "alcOpenDevice") == 0)
            g_exports[i].fn = (void*)(uptr)&openal_open_device;
    }

    module_register_builtin("dsoal-aldrv.dll", g_exports, kEntryCount, 1, nullptr);
    module_register_builtin("openal32.dll", g_exports, kEntryCount, 1, nullptr);
    LOG_DEBUG("openal: installed %u static entry points", kEntryCount);
}

#endif // MEW4G_NO_OPENAL
