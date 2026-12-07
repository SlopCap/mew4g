#include "win32/dsound/dsound.h"
#include "config.h"

#ifdef MEW4G_NO_DSOAL

// dsoal is disabled at build time (MEW4G_ENABLE_DSOAL=OFF): do not register a
// built-in dsound.dll, so games fall back to waveOut or fail to load it.
void dsound_init(void) {}

#else // !MEW4G_NO_DSOAL

#include "win32/guest_env.h"
#include "win32/win32.h"
#include "core/fp_state.h"
#include "core/log.h"
#include "core/strings.h"
#include "module/module.h"
#include "vfs/vfs.h"

extern "C" {

// Implemented by the vendored dsoal sources (third_party/dsoal). They are
// compiled with the Windows ABI (stdcall exports, 16-bit WCHAR, -mstackrealign)
// so guest code can call them directly.
i32 MEW4GAPI DSOAL_DirectSoundCreate(const GUID* device, void** ds, void* outer);
i32 MEW4GAPI DSOAL_DirectSoundCreate8(const GUID* device, void** ds, void* outer);
i32 MEW4GAPI DSOAL_DirectSoundEnumerateA(void* callback, void* context);
i32 MEW4GAPI DSOAL_DirectSoundEnumerateW(void* callback, void* context);
i32 MEW4GAPI DSOAL_DirectSoundCaptureCreate(const GUID* device, void** capture, void* outer);
i32 MEW4GAPI DSOAL_DirectSoundCaptureCreate8(const GUID* device, void** capture, void* outer);
i32 MEW4GAPI DSOAL_DirectSoundCaptureEnumerateA(void* callback, void* context);
i32 MEW4GAPI DSOAL_DirectSoundCaptureEnumerateW(void* callback, void* context);
i32 MEW4GAPI DSOAL_GetDeviceID(const GUID* src, GUID* dst);
i32 MEW4GAPI DSOAL_DirectSoundFullDuplexCreate(const GUID* capture_device,
                                             const GUID* render_device, const void* capture_desc,
                                             const void* render_desc, u32 hwnd, u32 level,
                                             void** full_duplex, void** capture_buffer,
                                             void** render_buffer, void* outer);
i32 MEW4GAPI DSOAL_DllGetClassObject(const GUID* clsid, const GUID* iid, void** out);
u32 MEW4GAPI DSOAL_DllCanUnloadNow(void);
BOOL MEW4GAPI DllMain(void* instance, u32 reason, void* reserved);

// dsoal's logging/configuration uses the wide CRT shims. The compat headers
// declare these WINAPI (stdcall), so they must match or the caller's stack is
// left unbalanced.
FILE* MEW4GAPI _wfopen(const u16* name, const u16* mode);
u16* MEW4GAPI _wgetenv(const u16* name);

} // extern "C"

extern "C" FILE* MEW4GAPI _wfopen(const u16* name, const u16* mode) {
    if (!name || !mode)
        return nullptr;
    char path[1024];
    char open_mode[32];
    if (utf16_to_utf8(name, -1, path, sizeof(path)) < 0)
        return nullptr;
    if (utf16_to_utf8(mode, -1, open_mode, sizeof(open_mode)) < 0)
        return nullptr;

    char host[1200];
    if (!vfs_resolve(path, host, sizeof(host), true))
        snprintf(host, sizeof(host), "%s", path);
    return fopen(host, open_mode);
}

extern "C" u16* MEW4GAPI _wgetenv(const u16* name) {
    // dsoal's config lookups must only see the guest's dummy environment,
    // never the host process environment.
    return (u16*)guest_env_get_w(name);
}

static constexpr u32 kDllProcessAttach = 1;

static i32 MEW4GAPI dsound_DirectSoundCreate(const GUID* device, void** ds, void* outer) {
    HostCallFp fp;
    return DSOAL_DirectSoundCreate(device, ds, outer);
}

static i32 MEW4GAPI dsound_DirectSoundCreate8(const GUID* device, void** ds, void* outer) {
    HostCallFp fp;
    return DSOAL_DirectSoundCreate8(device, ds, outer);
}

static i32 MEW4GAPI dsound_DirectSoundFullDuplexCreate(const GUID* capture_device,
                                                       const GUID* render_device,
                                                       const void* capture_desc,
                                                       const void* render_desc, u32 hwnd,
                                                       u32 level, void** full_duplex,
                                                       void** capture_buffer,
                                                       void** render_buffer, void* outer) {
    HostCallFp fp;
    return DSOAL_DirectSoundFullDuplexCreate(capture_device, render_device, capture_desc,
                                             render_desc, hwnd, level, full_duplex,
                                             capture_buffer, render_buffer, outer);
}

i32 MEW4GAPI DSOAL_DirectSoundFullDuplexCreate8(const GUID* capture_device,
                                              const GUID* render_device,
                                              const void* capture_desc, const void* render_desc,
                                              u32 hwnd, u32 level, void** full_duplex,
                                              void** capture_buffer, void** render_buffer,
                                              void* outer) {
    HostCallFp fp;
    return DSOAL_DirectSoundFullDuplexCreate(capture_device, render_device, capture_desc,
                                             render_desc, hwnd, level, full_duplex,
                                             capture_buffer, render_buffer, outer);
}

static const ModuleExport g_dsound_exports[] = {
    {"DirectSoundCreate", 1, (void*)(uptr)&dsound_DirectSoundCreate, nullptr},
    {"DirectSoundEnumerateA", 2, (void*)(uptr)&DSOAL_DirectSoundEnumerateA, nullptr},
    {"DirectSoundEnumerateW", 3, (void*)(uptr)&DSOAL_DirectSoundEnumerateW, nullptr},
    {"DirectSoundCaptureCreate", 6, (void*)(uptr)&DSOAL_DirectSoundCaptureCreate, nullptr},
    {"DirectSoundCaptureEnumerateA", 7, (void*)(uptr)&DSOAL_DirectSoundCaptureEnumerateA, nullptr},
    {"DirectSoundCaptureEnumerateW", 8, (void*)(uptr)&DSOAL_DirectSoundCaptureEnumerateW, nullptr},
    {"GetDeviceID", 9, (void*)(uptr)&DSOAL_GetDeviceID, nullptr},
    {"DirectSoundFullDuplexCreate", 10, (void*)(uptr)&dsound_DirectSoundFullDuplexCreate, nullptr},
    {"DirectSoundFullDuplexCreate8", 0, (void*)(uptr)&DSOAL_DirectSoundFullDuplexCreate8, nullptr},
    {"DirectSoundCreate8", 11, (void*)(uptr)&dsound_DirectSoundCreate8, nullptr},
    {"DirectSoundCaptureCreate8", 12, (void*)(uptr)&DSOAL_DirectSoundCaptureCreate8, nullptr},
    {"DllGetClassObject", 0, (void*)(uptr)&DSOAL_DllGetClassObject, nullptr},
    {"DllCanUnloadNow", 0, (void*)(uptr)&DSOAL_DllCanUnloadNow, nullptr},
};

void dsound_init(void) {
    Module* existing = module_find("dsound.dll");
    if (!existing) {
        existing = module_register_builtin("dsound.dll", g_dsound_exports,
                                           (u32)ARRAY_SIZE(g_dsound_exports), 1, nullptr);
    }
    if (!existing) {
        LOG_ERROR("dsound: failed to register built-in module");
        return;
    }
    // g_dsound_exports carries the real DirectSound ordinals (1-12), unlike
    // the generated manifests, so ordinal lookups are valid for this module.
    module_mark_ordinals(existing);

    // dsoal initializes its OpenAL binding and logging state here.
    if (!DllMain(nullptr, kDllProcessAttach, nullptr)) {
        LOG_WARN("dsound: dsoal failed to initialise (no OpenAL driver?)");
        return;
    }
    LOG_DEBUG("dsound: dsoal DirectSound implementation ready");
}

#endif // MEW4G_NO_DSOAL
