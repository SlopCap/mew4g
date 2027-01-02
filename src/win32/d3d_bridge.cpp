#include "config.h"
#include "win32/d3d_bridge.h"
#include "win32/user32.h"
#include "bridge/vulkan_surface.h"
#include "bridge/ui_bridge.h"
#include "bridge/gfx_backend.h"
#include "core/log.h"
#include "module/module.h"

#include <string.h>

extern "C" void* mew4g_sdl_window_from_hwnd(void* hwnd) {
    return user32_get_sdl_window((u32)(uptr)hwnd);
}

extern "C" int mew4g_sdl_vulkan_create_surface(void* window, void* instance,
                                                    void* surface) {
    return vulkan_surface_create(window, instance, surface);
}

// DXVK's SDL3 WSI runs on the guest's D3D thread. SDL video calls must happen
// on the main thread (the Wayland backend owns a single wl_display), so the
// WSI posts every SDL call here. If the bridge declines (e.g. during
// shutdown), do not run the SDL callback on the guest thread.
namespace {
struct RunOnMainCall {
    void (*fn)(void*);
    void* arg;
};

void* run_on_main_trampoline(void* p) {
    RunOnMainCall* call = (RunOnMainCall*)p;
    call->fn(call->arg);
    return nullptr;
}
} // namespace

extern "C" void mew4g_sdl_run_on_main(void (*fn)(void*), void* arg) {
    if (!fn)
        return;
    if (ui_bridge_is_main_thread()) {
        fn(arg);
        return;
    }
    RunOnMainCall call = {fn, arg};
    ui_bridge_call(run_on_main_trampoline, &call);
}

extern "C" void mew4g_dxvk_window_mode(void* sdl, i32 width, i32 height);
extern "C" i32 MEW4GAPI PostMessageA(u32 hwnd, u32 msg, u32 wparam, u32 lparam);
extern "C" void mew4g_dxvk_hwnd_mode(u32 hwnd, i32 width, i32 height) {
    mew4g_dxvk_window_mode(mew4g_sdl_window_from_hwnd((void*)(uptr)hwnd), width, height);
}
extern "C" void mew4g_dxvk_hwnd_resize_target(u32 hwnd, i32 width, i32 height) {
    mew4g_dxvk_hwnd_mode(hwnd, width, height);
    if (hwnd && width > 0 && height > 0) {
        constexpr u32 kWmSize = 0x0005u;
        u32 lp = ((u32)(u16)height << 16) | (u32)(u16)width;
        PostMessageA(hwnd, kWmSize, 0 /* SIZE_RESTORED */, lp);
    }
}

extern "C" const char* mew4g_dxvk_config(void) {
    return MEW4G_DXVK_CONFIG;
}

extern "C" void user32_set_dxvk_fullscreen(void* sdl, bool fullscreen);

// Route DXVK's fullscreen transitions through ui_bridge so UiWindowState tracks
// fullscreen_requested, synchronizes async transitions, and defers windowed
// decoration/geometry updates until fullscreen is actually exited.
extern "C" int mew4g_sdl_set_window_fullscreen(void* window, int fullscreen) {
    bool ok = ui_bridge_set_window_fullscreen(window, fullscreen != 0, 0, 0, 0);
    if (ok)
        user32_set_dxvk_fullscreen(window, fullscreen != 0);
    return ok ? 1 : 0;
}

// Fullscreen scaling policy for the D3D9 swap chain (MEW4G_FULLSCREEN_SCALING
// in src/config.h). A desktop-fullscreen swap chain covers the whole monitor
// while the back buffer keeps the guest's resolution, so the present either
// stretches the frame over the window or - in letterbox mode - keeps its
// aspect ratio and adds black bars: pillarbox when the frame is narrower than
// the window, letterbox when it is wider. Returns 1 and fills the rect when
// the frame has to be shrunk (DXVK's swap chain blitter clears the rest of the
// image to black), 0 when it should be stretched. The GL present path applies
// the same rule in wgl_present().
extern "C" int mew4g_fullscreen_fit_rect(i32 src_w, i32 src_h, i32 dst_w,
                                         i32 dst_h, i32* x, i32* y, i32* w,
                                         i32* h) {
    if (MEW4G_FULLSCREEN_SCALING != MEW4G_FULLSCREEN_SCALING_LETTERBOX)
        return 0;
    if (src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0)
        return 0;
    i32 fit_w = dst_w;
    i32 fit_h = dst_h;
    if ((i64)src_w * dst_h > (i64)dst_w * src_h)
        fit_h = (i32)((i64)dst_w * src_h / src_w);
    else if ((i64)src_w * dst_h < (i64)dst_w * src_h)
        fit_w = (i32)((i64)dst_h * src_w / src_h);
    if (fit_w <= 0 || fit_h <= 0 || (fit_w == dst_w && fit_h == dst_h))
        return 0;
    if (x) *x = (dst_w - fit_w) / 2;
    if (y) *y = (dst_h - fit_h) / 2;
    if (w) *w = fit_w;
    if (h) *h = fit_h;
    return 1;
}

// Guest client size in logical pixels, before the WGL present path scales the
// guest frame to the host window. dxgl sizes its private swap-chain image to
// this so the fullscreen letterbox policy is applied once, by wgl_present().
extern "C" int mew4g_guest_client_size(u32 hwnd, i32* w, i32* h) {
    if (!hwnd || !w || !h)
        return 0;
    void* sdl = user32_get_sdl_window(hwnd);
    if (!sdl)
        return 0;
    return user32_window_client_size(sdl, w, h) ? 1 : 0;
}

// D3DPERF profiling markers. DXVK does not implement the PerfHUD API; games
// call it unconditionally (Just Cause 2 calls SetOptions during startup).
extern "C" {
    i32 MEW4GAPI D3DPERF_BeginEvent(u32 color, const u16* name) {
        (void)color; (void)name;
        return 0;
    }
    i32 MEW4GAPI D3DPERF_EndEvent(void) { return 0; }
    void MEW4GAPI D3DPERF_SetMarker(u32 color, const u16* name) { (void)color; (void)name; }
    void MEW4GAPI D3DPERF_SetRegion(u32 color, const u16* name) { (void)color; (void)name; }
    i32 MEW4GAPI D3DPERF_QueryRepeatFrame(void) { return 0; }
    void MEW4GAPI D3DPERF_SetOptions(u32 options) { (void)options; }
    u32 MEW4GAPI D3DPERF_GetStatus(void) { return 0; }

    // d3d9 debug-runtime exports. Windows exports both from d3d9.dll and
    // engines resolve them unconditionally; they only toggle debug output.
    void MEW4GAPI DebugSetMute(void) {}
    i32 MEW4GAPI DebugSetLevel(void) { return 0; }

    // P3 SIMD geometry-pipeline hooks and the D3DX shader-validator factory.
    // The Windows DLL exports them at fixed ordinals; only the debug runtime
    // and D3DX itself call them, so there is nothing to do here. The validator
    // factory has no implementation, like on a non-debug driver.
    void MEW4GAPI PSGPError(void* vertices, u32 error, u32 count) {
        (void)vertices; (void)error; (void)count;
    }
    void MEW4GAPI PSGPSampleTexture(void* vertices, u32 stride, const void* uvs,
                                    u32 count, void* out) {
        (void)vertices; (void)stride; (void)uvs; (void)count; (void)out;
    }
    void* MEW4GAPI Direct3DShaderValidatorCreate9(void) { return nullptr; }
    i32 MEW4GAPI Direct3D9EnableMaximizedWindowedModeShim(u32 enable) {
        (void)enable;
        return 0;
    }
}

// D3D10 entry points implemented by DXVK's d3d10 layer (linked into the
// d3d11 static library).
#ifdef MEW4G_DXVK_D3D11
extern "C" {
    int MEW4GAPI D3D10CreateDevice(void*, u32, void*, u32, u32, void**);
    int MEW4GAPI D3D10CreateDeviceAndSwapChain(void*, u32, void*, u32, u32,
                                                void*, void**, void**);
    int MEW4GAPI D3D10CreateDevice1(void*, u32, void*, u32, u32, u32, void**);
    int MEW4GAPI D3D10CreateDeviceAndSwapChain1(void*, u32, void*, u32, u32,
                                                 u32, void*, void**, void**);
    int MEW4GAPI D3D10CompileShader(const char*, u32, const char*,
                                     const void*, void*, const char*,
                                     const char*, u32, void**, void**);
    int MEW4GAPI D3D10ReflectShader(const void*, u32, void**);
    const char* MEW4GAPI D3D10GetVertexShaderProfile(void*);
    const char* MEW4GAPI D3D10GetGeometryShaderProfile(void*);
    const char* MEW4GAPI D3D10GetPixelShaderProfile(void*);
    int MEW4GAPI D3D10CreateBlob(usize, void**);
    int MEW4GAPI D3D10GetInputSignatureBlob(const void*, usize, void**);
    int MEW4GAPI D3D10GetOutputSignatureBlob(const void*, usize, void**);
    int MEW4GAPI D3D10CreateEffectFromMemory(void*, usize, u32, void*, void*, void**);
    int MEW4GAPI D3D10CreateEffectPoolFromMemory(void*, usize, u32, void*, void**);
    int MEW4GAPI D3D10CompileEffectFromMemory(void*, usize, const char*, const void*,
                                              void*, u32, u32, void**, void**);
    int MEW4GAPI D3D10DisassembleEffect(void*, int, void**);
    int MEW4GAPI D3D10DisassembleShader(const void*, usize, int, const char*, void**);
    int MEW4GAPI D3D10PreprocessShader(const char*, usize, const char*, const void*,
                                       void*, void**, void**);
    u64 MEW4GAPI D3D10GetVersion(void);
    int MEW4GAPI D3D10RegisterLayers(void);
    int MEW4GAPI D3D10CreateStateBlock(void*, void*, void**);
    int MEW4GAPI D3D10StateBlockMaskEnableCapture(void*, u32, u32, u32);
    int MEW4GAPI D3D10StateBlockMaskDisableCapture(void*, u32, u32, u32);
    int MEW4GAPI D3D10StateBlockMaskEnableAll(void*);
    int MEW4GAPI D3D10StateBlockMaskDisableAll(void*);
    int MEW4GAPI D3D10StateBlockMaskGetSetting(void*, u32, u32);
    int MEW4GAPI D3D10StateBlockMaskDifference(void*, void*, void*);
    int MEW4GAPI D3D10StateBlockMaskIntersect(void*, void*, void*);
    int MEW4GAPI D3D10StateBlockMaskUnion(void*, void*, void*);
}

static ModuleExport g_d3d10_exports[] = {
    {"D3D10CreateDevice", 0, (void*)&D3D10CreateDevice, nullptr},
    {"D3D10CreateDeviceAndSwapChain", 0, (void*)&D3D10CreateDeviceAndSwapChain, nullptr},
    {"D3D10CreateDevice1", 0, (void*)&D3D10CreateDevice1, nullptr},
    {"D3D10CreateDeviceAndSwapChain1", 0, (void*)&D3D10CreateDeviceAndSwapChain1, nullptr},
    {"D3D10CompileShader", 0, (void*)&D3D10CompileShader, nullptr},
    {"D3D10ReflectShader", 0, (void*)&D3D10ReflectShader, nullptr},
    {"D3D10GetVertexShaderProfile", 0, (void*)&D3D10GetVertexShaderProfile, nullptr},
    {"D3D10GetGeometryShaderProfile", 0, (void*)&D3D10GetGeometryShaderProfile, nullptr},
    {"D3D10GetPixelShaderProfile", 0, (void*)&D3D10GetPixelShaderProfile, nullptr},
    {"D3D10CreateBlob", 0, (void*)&D3D10CreateBlob, nullptr},
    {"D3D10GetInputSignatureBlob", 0, (void*)&D3D10GetInputSignatureBlob, nullptr},
    {"D3D10GetOutputSignatureBlob", 0, (void*)&D3D10GetOutputSignatureBlob, nullptr},
    {"D3D10CreateEffectFromMemory", 0, (void*)&D3D10CreateEffectFromMemory, nullptr},
    {"D3D10CreateEffectPoolFromMemory", 0, (void*)&D3D10CreateEffectPoolFromMemory, nullptr},
    {"D3D10CompileEffectFromMemory", 0, (void*)&D3D10CompileEffectFromMemory, nullptr},
    {"D3D10DisassembleEffect", 0, (void*)&D3D10DisassembleEffect, nullptr},
    {"D3D10DisassembleShader", 0, (void*)&D3D10DisassembleShader, nullptr},
    {"D3D10PreprocessShader", 0, (void*)&D3D10PreprocessShader, nullptr},
    {"D3D10GetVersion", 0, (void*)&D3D10GetVersion, nullptr},
    {"D3D10RegisterLayers", 0, (void*)&D3D10RegisterLayers, nullptr},
    {"D3D10CreateStateBlock", 0, (void*)&D3D10CreateStateBlock, nullptr},
    {"D3D10StateBlockMaskEnableCapture", 0, (void*)&D3D10StateBlockMaskEnableCapture, nullptr},
    {"D3D10StateBlockMaskDisableCapture", 0, (void*)&D3D10StateBlockMaskDisableCapture, nullptr},
    {"D3D10StateBlockMaskEnableAll", 0, (void*)&D3D10StateBlockMaskEnableAll, nullptr},
    {"D3D10StateBlockMaskDisableAll", 0, (void*)&D3D10StateBlockMaskDisableAll, nullptr},
    {"D3D10StateBlockMaskGetSetting", 0, (void*)&D3D10StateBlockMaskGetSetting, nullptr},
    {"D3D10StateBlockMaskDifference", 0, (void*)&D3D10StateBlockMaskDifference, nullptr},
    {"D3D10StateBlockMaskIntersect", 0, (void*)&D3D10StateBlockMaskIntersect, nullptr},
    {"D3D10StateBlockMaskUnion", 0, (void*)&D3D10StateBlockMaskUnion, nullptr},
};
#endif // MEW4G_DXVK_D3D11

// DXVK-Sarek is linked directly into the runtime, like dsoal/OpenAL.
extern "C" {
#ifdef MEW4G_DXVK_DXGI
    void* CreateDXGIFactory();
    void* CreateDXGIFactory1();
    void* CreateDXGIFactory2();
    int   DXGIDeclareAdapterRemovalSupport();
    int   DXGIGetDebugInterface1(u32 flags, const void* iid, void** debug);
    u32   SarekGetLoaderBackend();
#endif
#ifdef MEW4G_DXVK_D3D11
    void* D3D11CreateDevice();
    void* D3D11CreateDeviceAndSwapChain();
    int   D3D11CoreCreateDevice(void* factory, void* adapter, u32 flags,
                                const void* levels, u32 level_count, void** device);
    int   D3D11On12CreateDevice(void* device, u32 flags, const void* levels,
                                u32 level_count, void* const* queues, u32 queue_count,
                                u32 node_mask, void** out_device, void** out_context,
                                u32* chosen_level);
#endif
#ifdef MEW4G_DXVK_D3D9
    void* Direct3DCreate9();
    void* Direct3DCreate9Ex();
#endif
#ifdef MEW4G_DXVK_D3D8
    void* Direct3DCreate8();
    int   ValidatePixelShader();
    int   ValidateVertexShader();
    void MEW4GAPI DebugSetMute();
#endif
#ifdef MEW4G_DXVK_DDRAW
    int   AcquireDDThreadLock();
    int   CompleteCreateSysmemSurface();
    int   D3DParseUnknownCommand();
    int   DDGetAttachedSurfaceLcl();
    int   DDInternalLock();
    int   DDInternalUnlock();
    int   DSoundHelp();
    int   DirectDrawCreate();
    int   DirectDrawCreateClipper();
    int   DirectDrawCreateEx();
    int   DirectDrawEnumerateA();
    int   DirectDrawEnumerateExA();
    int   DirectDrawEnumerateExW();
    int   DirectDrawEnumerateW();
    int   DllCanUnloadNow();
    int   DllGetClassObject();
    int   GetDDSurfaceLocal();
    void* GetOLEThunkData();
    int   GetSurfaceFromDC();
    int   RegisterSpecialCase();
    int   ReleaseDDThreadLock();
#endif
}

#ifdef MEW4G_DXVK_DXGI
static ModuleExport g_dxgi_exports[] = {
    {"CreateDXGIFactory", 9, (void*)&CreateDXGIFactory, nullptr},
    {"CreateDXGIFactory1", 10, (void*)&CreateDXGIFactory1, nullptr},
    {"CreateDXGIFactory2", 11, (void*)&CreateDXGIFactory2, nullptr},
    {"DXGIDeclareAdapterRemovalSupport", 16, (void*)&DXGIDeclareAdapterRemovalSupport, nullptr},
    {"DXGIGetDebugInterface1", 17, (void*)&DXGIGetDebugInterface1, nullptr},
    {"SarekGetLoaderBackend", 0, (void*)&SarekGetLoaderBackend, nullptr},
};
#endif // MEW4G_DXVK_DXGI

#ifdef MEW4G_DXVK_D3D11
static ModuleExport g_d3d11_exports[] = {
    {"D3D11CoreCreateDevice", 18, (void*)&D3D11CoreCreateDevice, nullptr},
    {"D3D11CreateDevice", 22, (void*)&D3D11CreateDevice, nullptr},
    {"D3D11CreateDeviceAndSwapChain", 23, (void*)&D3D11CreateDeviceAndSwapChain, nullptr},
    {"D3D11On12CreateDevice", 24, (void*)&D3D11On12CreateDevice, nullptr},
};
#endif // MEW4G_DXVK_D3D11

#ifdef MEW4G_DXVK_D3D9
static ModuleExport g_d3d9_exports[] = {
    {"Direct3DCreate9", 37, (void*)&Direct3DCreate9, nullptr},
    {"Direct3DCreate9Ex", 38, (void*)&Direct3DCreate9Ex, nullptr},
    {"D3DPERF_BeginEvent", 27, (void*)&D3DPERF_BeginEvent, nullptr},
    {"D3DPERF_EndEvent", 28, (void*)&D3DPERF_EndEvent, nullptr},
    {"D3DPERF_SetMarker", 31, (void*)&D3DPERF_SetMarker, nullptr},
    {"D3DPERF_SetRegion", 33, (void*)&D3DPERF_SetRegion, nullptr},
    {"D3DPERF_QueryRepeatFrame", 30, (void*)&D3DPERF_QueryRepeatFrame, nullptr},
    {"D3DPERF_SetOptions", 32, (void*)&D3DPERF_SetOptions, nullptr},
    {"D3DPERF_GetStatus", 29, (void*)&D3DPERF_GetStatus, nullptr},
    {"DebugSetLevel", 34, (void*)&DebugSetLevel, nullptr},
    {"DebugSetMute", 35, (void*)&DebugSetMute, nullptr},
    {"Direct3DShaderValidatorCreate9", 24, (void*)&Direct3DShaderValidatorCreate9, nullptr},
    {"PSGPError", 25, (void*)&PSGPError, nullptr},
    {"PSGPSampleTexture", 26, (void*)&PSGPSampleTexture, nullptr},
    {"Direct3D9EnableMaximizedWindowedModeShim", 36,
     (void*)&Direct3D9EnableMaximizedWindowedModeShim, nullptr},
};
#endif // MEW4G_DXVK_D3D9

#ifdef MEW4G_DXVK_D3D8
static ModuleExport g_d3d8_exports[] = {
    {"ValidatePixelShader", 2, (void*)&ValidatePixelShader, nullptr},
    {"ValidateVertexShader", 3, (void*)&ValidateVertexShader, nullptr},
    {"DebugSetMute", 4, (void*)&DebugSetMute, nullptr},
    {"Direct3DCreate8", 5, (void*)&Direct3DCreate8, nullptr},
};
#endif // MEW4G_DXVK_D3D8

#ifdef MEW4G_DXVK_DDRAW
static ModuleExport g_ddraw_exports[] = {
    {"AcquireDDThreadLock", 1, (void*)&AcquireDDThreadLock, nullptr},
    {"CompleteCreateSysmemSurface", 3, (void*)&CompleteCreateSysmemSurface, nullptr},
    {"D3DParseUnknownCommand", 4, (void*)&D3DParseUnknownCommand, nullptr},
    {"DDGetAttachedSurfaceLcl", 5, (void*)&DDGetAttachedSurfaceLcl, nullptr},
    {"DDInternalLock", 6, (void*)&DDInternalLock, nullptr},
    {"DDInternalUnlock", 7, (void*)&DDInternalUnlock, nullptr},
    {"DSoundHelp", 8, (void*)&DSoundHelp, nullptr},
    {"DirectDrawCreate", 9, (void*)&DirectDrawCreate, nullptr},
    {"DirectDrawCreateClipper", 10, (void*)&DirectDrawCreateClipper, nullptr},
    {"DirectDrawCreateEx", 11, (void*)&DirectDrawCreateEx, nullptr},
    {"DirectDrawEnumerateA", 12, (void*)&DirectDrawEnumerateA, nullptr},
    {"DirectDrawEnumerateExA", 13, (void*)&DirectDrawEnumerateExA, nullptr},
    {"DirectDrawEnumerateExW", 14, (void*)&DirectDrawEnumerateExW, nullptr},
    {"DirectDrawEnumerateW", 15, (void*)&DirectDrawEnumerateW, nullptr},
    {"DllCanUnloadNow", 16, (void*)&DllCanUnloadNow, nullptr},
    {"DllGetClassObject", 17, (void*)&DllGetClassObject, nullptr},
    {"GetDDSurfaceLocal", 18, (void*)&GetDDSurfaceLocal, nullptr},
    {"GetOLEThunkData", 19, (void*)&GetOLEThunkData, nullptr},
    {"GetSurfaceFromDC", 20, (void*)&GetSurfaceFromDC, nullptr},
    {"RegisterSpecialCase", 21, (void*)&RegisterSpecialCase, nullptr},
    {"ReleaseDDThreadLock", 22, (void*)&ReleaseDDThreadLock, nullptr},
};
#endif // MEW4G_DXVK_DDRAW

#ifdef MEW4G_LEGACY_DX
extern "C" void ddraw_native_init(void);
#endif

#ifndef MEW4G_DISABLE_DXVK
// Sarek's loader backend selector asks the runtime which backend to use.
// Values match dxvk::LoaderBackend (Auto=0, Vulkan=1, OpenGL=2).
extern "C" int mew4g_dxvk_backend_hint(void) {
#ifdef MEW4G_DXGL
    if (gfx_backend_is_opengl())
        return 2;
#endif
    return 1;
}

#ifdef MEW4G_DXGL
// The GL backend archives are symbol-prefixed by
// tools/prefix_dxgl_symbols.py; table the exported entry points so
// LoaderBackendSelector can forward to them without loading *_gl.dll.
#define MEW4G_DXGL_DECL(name) extern "C" void dxgl_##name()
struct Mew4gDxglExport {
    const char* name;
    void* fn;
};
#ifdef MEW4G_DXVK_DXGI
MEW4G_DXGL_DECL(CreateDXGIFactory);
MEW4G_DXGL_DECL(CreateDXGIFactory1);
MEW4G_DXGL_DECL(CreateDXGIFactory2);
MEW4G_DXGL_DECL(DXGIDeclareAdapterRemovalSupport);
MEW4G_DXGL_DECL(DXGIGetDebugInterface1);
#endif
#ifdef MEW4G_DXVK_D3D11
MEW4G_DXGL_DECL(D3D11CoreCreateDevice);
MEW4G_DXGL_DECL(D3D11CreateDevice);
MEW4G_DXGL_DECL(D3D11CreateDeviceAndSwapChain);
MEW4G_DXGL_DECL(D3D11On12CreateDevice);
#endif
#ifdef MEW4G_DXVK_D3D9
MEW4G_DXGL_DECL(Direct3DCreate9);
MEW4G_DXGL_DECL(Direct3DCreate9Ex);
MEW4G_DXGL_DECL(D3DPERF_BeginEvent);
MEW4G_DXGL_DECL(D3DPERF_EndEvent);
MEW4G_DXGL_DECL(D3DPERF_SetMarker);
MEW4G_DXGL_DECL(D3DPERF_SetRegion);
MEW4G_DXGL_DECL(D3DPERF_QueryRepeatFrame);
MEW4G_DXGL_DECL(D3DPERF_SetOptions);
MEW4G_DXGL_DECL(D3DPERF_GetStatus);
MEW4G_DXGL_DECL(DXVK_RegisterAnnotation);
MEW4G_DXGL_DECL(DXVK_UnRegisterAnnotation);
#endif

static const Mew4gDxglExport g_dxgl_exports[] = {
#ifdef MEW4G_DXVK_DXGI
    {"CreateDXGIFactory", (void*)(uptr)&dxgl_CreateDXGIFactory},
    {"CreateDXGIFactory1", (void*)(uptr)&dxgl_CreateDXGIFactory1},
    {"CreateDXGIFactory2", (void*)(uptr)&dxgl_CreateDXGIFactory2},
    {"DXGIDeclareAdapterRemovalSupport",
     (void*)(uptr)&dxgl_DXGIDeclareAdapterRemovalSupport},
    {"DXGIGetDebugInterface1", (void*)(uptr)&dxgl_DXGIGetDebugInterface1},
#endif
#ifdef MEW4G_DXVK_D3D11
    {"D3D11CoreCreateDevice", (void*)(uptr)&dxgl_D3D11CoreCreateDevice},
    {"D3D11CreateDevice", (void*)(uptr)&dxgl_D3D11CreateDevice},
    {"D3D11CreateDeviceAndSwapChain",
     (void*)(uptr)&dxgl_D3D11CreateDeviceAndSwapChain},
    {"D3D11On12CreateDevice", (void*)(uptr)&dxgl_D3D11On12CreateDevice},
#endif
#ifdef MEW4G_DXVK_D3D9
    {"Direct3DCreate9", (void*)(uptr)&dxgl_Direct3DCreate9},
    {"Direct3DCreate9Ex", (void*)(uptr)&dxgl_Direct3DCreate9Ex},
    {"D3DPERF_BeginEvent", (void*)(uptr)&dxgl_D3DPERF_BeginEvent},
    {"D3DPERF_EndEvent", (void*)(uptr)&dxgl_D3DPERF_EndEvent},
    {"D3DPERF_SetMarker", (void*)(uptr)&dxgl_D3DPERF_SetMarker},
    {"D3DPERF_SetRegion", (void*)(uptr)&dxgl_D3DPERF_SetRegion},
    {"D3DPERF_QueryRepeatFrame", (void*)(uptr)&dxgl_D3DPERF_QueryRepeatFrame},
    {"D3DPERF_SetOptions", (void*)(uptr)&dxgl_D3DPERF_SetOptions},
    {"D3DPERF_GetStatus", (void*)(uptr)&dxgl_D3DPERF_GetStatus},
    {"DXVK_RegisterAnnotation", (void*)(uptr)&dxgl_DXVK_RegisterAnnotation},
    {"DXVK_UnRegisterAnnotation", (void*)(uptr)&dxgl_DXVK_UnRegisterAnnotation},
#endif
};

extern "C" void* mew4g_dxgl_get_proc(const char* name) {
    if (!name)
        return nullptr;
    for (u32 i = 0; i < ARRAY_SIZE(g_dxgl_exports); i++) {
        if (strcmp(g_dxgl_exports[i].name, name) == 0)
            return g_dxgl_exports[i].fn;
    }
    return nullptr;
}

extern "C" void* mew4g_dxgl_get_proc_ordinal(u16 ordinal) {
    switch (ordinal) {
#ifdef MEW4G_DXVK_D3D9
    case 28257: return (void*)(uptr)&dxgl_DXVK_RegisterAnnotation;
    case 28258: return (void*)(uptr)&dxgl_DXVK_UnRegisterAnnotation;
#endif
    default: return nullptr;
    }
}
#undef MEW4G_DXGL_DECL
#endif // MEW4G_DXGL
#endif // !MEW4G_DISABLE_DXVK

void d3d_init(void) {
#ifdef MEW4G_DXVK_DXGI
    Module* dxgi = module_register_builtin("dxgi.dll", g_dxgi_exports,
                                           (u32)ARRAY_SIZE(g_dxgi_exports), 0, nullptr);
    // g_dxgi_exports carries the real dxgi ordinals (9-17).
    if (dxgi)
        module_mark_ordinals(dxgi);
#endif
#ifdef MEW4G_DXVK_D3D11
    Module* d3d11 = module_register_builtin("d3d11.dll", g_d3d11_exports,
                                            (u32)ARRAY_SIZE(g_d3d11_exports), 0, nullptr);
    // g_d3d11_exports carries the real d3d11 ordinals (18-24).
    if (d3d11)
        module_mark_ordinals(d3d11);
    module_register_builtin("d3d10.dll", g_d3d10_exports,
                            (u32)ARRAY_SIZE(g_d3d10_exports), 0, nullptr);
    module_register_builtin("d3d10_1.dll", g_d3d10_exports,
                            (u32)ARRAY_SIZE(g_d3d10_exports), 0, nullptr);
#endif
#ifdef MEW4G_DXVK_D3D9
    Module* d3d9 = module_register_builtin("d3d9.dll", g_d3d9_exports,
                                           (u32)ARRAY_SIZE(g_d3d9_exports), 0, nullptr);
    // g_d3d9_exports carries the real d3d9 ordinals (24-38), so imports by
    // ordinal bind to the same function the Windows DLL exports.
    if (d3d9)
        module_mark_ordinals(d3d9);
#endif
#ifdef MEW4G_DXVK_D3D8
    Module* d3d8 = module_register_builtin("d3d8.dll", g_d3d8_exports,
                                           (u32)ARRAY_SIZE(g_d3d8_exports), 0, nullptr);
    // g_d3d8_exports carries the real d3d8 ordinals (2-5).
    if (d3d8)
        module_mark_ordinals(d3d8);
#endif
#ifdef MEW4G_DXVK_DDRAW
    Module* ddraw = module_register_builtin("ddraw.dll", g_ddraw_exports,
                                            (u32)ARRAY_SIZE(g_ddraw_exports), 0, nullptr);
    // g_ddraw_exports carries the real ddraw ordinals (1, 3-22).
    if (ddraw)
        module_mark_ordinals(ddraw);
#ifdef MEW4G_LEGACY_DX
    // D7VK forwards the actual DirectDraw work to ddraw_.dll, so expose the
    // native core under that name (loading the system ddraw.dll resolves back
    // to D7VK itself and disables the proxy).
    ddraw_native_init();
#endif
#endif
#ifndef MEW4G_DISABLE_DXVK
    LOG_DEBUG("d3d: installed static DXVK-Sarek entry points");
#endif
}
