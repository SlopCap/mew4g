// Vulkan entry points for the static-musl runtime.
//
// DXVK is linked into the musl runtime, but the Vulkan loader and the ICD are
// host (glibc) libraries. SDL3 owns the loader (DXVK calls
// SDL_Vulkan_LoadLibrary/SDL_Vulkan_GetVkGetInstanceProcAddr, never dlopen),
// and the loader's thread-local state lives behind the host %gs, so every
// Vulkan call has to switch the thread pointer first, exactly like the SDL
// wrappers do.
//
// DXVK resolves Vulkan through vkGetInstanceProcAddr/vkGetDeviceProcAddr.
// Those two are intercepted here and every function they return is replaced by
// a generated wrapper from tools/gen_sdl_wrappers.py (vk_* slots). The wrapper
// switches to the host TCB, jumps to the real function and switches back.
//
// The generated stubs are pure tail jumps: they store/restore the return
// address in the TEB and never push, pop or otherwise move %esp. Stack
// alignment is therefore inherited from the caller, which is what the host
// loader expects: DXVK is GCC i686 code and keeps call sites 16-byte aligned
// (measured ESP % 16 == 12 at entry, the normal state after `call`). No
// force_align_arg_pointer prologue is needed - and none could be used, since
// Vulkan is cdecl here and the arguments live at unknown positive offsets from
// %esp. Only entry points crossing the PE boundary (D3D/Win32 exports and COM
// vtables) need the guard, which they get from MEW4GAPI or from DXVK's
// `__stdcall`/`STDMETHODCALLTYPE` macros in include/native/windows.

#include "bridge/vk_bridge.h"

#ifdef MEW4G_STATIC_MUSL

#include "bridge/sdl_dlopen.h"
#include "core/log.h"
#include "core/symtab.h"
#include "core/sync.h"

#include <stdio.h>
#include <string.h>

extern "C" {

typedef void (*VkProc)(void);

struct VkSlot {
    const char* name;
    void** slot;
    void* wrapper;
};

extern const VkSlot g_vk_slots[];

// Hash index into g_vk_slots, emitted by tools/gen_sdl_wrappers.py: the table
// is built at compile time, so a lookup never fills it at startup.
struct Mew4gVkHashSlot {
    u32 hash;
    u32 index;
};

void* mew4g_vk_get_instance_proc_addr(void* instance, const char* name);
void* mew4g_vk_get_device_proc_addr(void* device, const char* name);

}

static VkProc g_real_gipa;
static VkProc g_real_gdpa;
// Serializes slot publication and protects the real entry points: DXVK can
// resolve names from several guest threads.
static mew4g_mutex_t g_vk_lock = MEW4G_MUTEX_INITIALIZER;
static bool g_warned_missing;

extern "C" {
extern const Mew4gVkHashSlot g_vk_slot_hash[];
extern const unsigned g_vk_slot_hash_cap;
}

static bool vk_lookup_slot(const char* name, const VkSlot** slot) {
    u32 cap = g_vk_slot_hash_cap;
    u32 mask = cap - 1;
    u32 hash = mew4g_sym_hash(name);
    u32 i = hash & mask;
    for (u32 probe = 0; probe < cap; probe++) {
        const Mew4gVkHashSlot& s = g_vk_slot_hash[i];
        if (!s.index)
            return false;
        if (s.hash == hash) {
            const VkSlot* v = &g_vk_slots[s.index - 1];
            if (!strcmp(v->name, name)) {
                *slot = v;
                return true;
            }
        }
        i = (i + 1) & mask;
    }
    return false;
}

static void* wrap_proc(const char* name, void* real) {
    if (!real)
        return nullptr;
    mew4g_mutex_lock(&g_vk_lock);
    const VkSlot* s = nullptr;
    void* result = nullptr;
    if (vk_lookup_slot(name, &s)) {
        if (*s->slot && *s->slot != real) {
            static char warned[256];
            if (strcmp(warned, name) != 0) {
                snprintf(warned, sizeof(warned), "%s", name);
                LOG_WARN("vk: %s resolved to a new dispatch table; updating slot",
                         name);
            }
        }
        *s->slot = real;
        result = s->wrapper;
    }
    bool warn_missing = false;
    if (!result && !g_warned_missing) {
        g_warned_missing = true;
        warn_missing = true;
    }
    mew4g_mutex_unlock(&g_vk_lock);
    if (result)
        return result;
    // No shim: the raw pointer would be called with musl TLS and can corrupt
    // the host loader. Vulkan allows a null result for unsupported names.
    if (warn_missing)
        LOG_WARN("vk: no TLS shim for %s; reporting it unsupported", name);
    return nullptr;
}

extern "C" void* mew4g_vk_get_instance_proc_addr(void* instance, const char* name) {
    if (!name)
        return nullptr;
    if (!strcmp(name, "vkGetInstanceProcAddr"))
        return (void*)&mew4g_vk_get_instance_proc_addr;
    mew4g_mutex_lock(&g_vk_lock);
    VkProc gipa = g_real_gipa;
    mew4g_mutex_unlock(&g_vk_lock);
    if (!gipa)
        return nullptr;

    sdl_host_enter();
    void* real = ((void* (*)(void*, const char*))gipa)(instance, name);
    sdl_host_leave();

    if (!strcmp(name, "vkGetDeviceProcAddr")) {
        if (!real)
            return nullptr;
        mew4g_mutex_lock(&g_vk_lock);
        g_real_gdpa = (VkProc)real;
        mew4g_mutex_unlock(&g_vk_lock);
        return (void*)&mew4g_vk_get_device_proc_addr;
    }
    return wrap_proc(name, real);
}

extern "C" void* mew4g_vk_get_device_proc_addr(void* device, const char* name) {
    if (!name)
        return nullptr;
    mew4g_mutex_lock(&g_vk_lock);
    VkProc gdpa = g_real_gdpa;
    mew4g_mutex_unlock(&g_vk_lock);
    if (!gdpa)
        return nullptr;
    sdl_host_enter();
    void* real = ((void* (*)(void*, const char*))gdpa)(device, name);
    sdl_host_leave();
    if (!strcmp(name, "vkGetDeviceProcAddr")) {
        if (!real)
            return nullptr;
        return (void*)&mew4g_vk_get_device_proc_addr;
    }
    return wrap_proc(name, real);
}

// DXVK's loader asks for this after SDL_Vulkan_LoadLibrary succeeded.
extern "C" void* mew4g_vk_wrap_get_instance_proc_addr(void* real) {
    if (!real)
        return nullptr;
    mew4g_mutex_lock(&g_vk_lock);
    g_real_gipa = (VkProc)real;
    mew4g_mutex_unlock(&g_vk_lock);
    return (void*)&mew4g_vk_get_instance_proc_addr;
}

#endif
