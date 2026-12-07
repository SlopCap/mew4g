#define _GNU_SOURCE
#include "bridge/sdl_dlopen.h"
#include "loader/static_dlopen.h"
#include "core/log.h"

#if defined(__i386__) && !defined(MEW4G_PROBE_NO_TEB)
#include "core/teb.h"
#endif

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

static void* g_sdl;
static bool g_ready;
static u16 g_host_fallback;
static u16 g_musl_fallback;

static void* sdl_missing(const char* name) {
    (void)name;
    return nullptr;
}

bool sdl_is_dlopen_build(void) {
    return true;
}

#ifdef __i386__
// These run on either side of the boundary, so they may not use any TLS of
// their own: read the selectors straight out of the TEB on %fs. Before main()
// has bound a TEB (%fs == 0), fall back to the selectors captured by the
// static-dlopen bootstrap - this path is used when a libc++ mutex is touched
// by a static constructor.
void sdl_host_enter(void) {
    u16 fs_sel = 0;
    __asm__ __volatile__("movw %%fs, %0" : "=r"(fs_sel));
    if (fs_sel) {
        u16 sel = 0;
        __asm__ __volatile__("movw %%fs:%c1, %0" : "=r"(sel) : "i"(0xE00));
        if (sel) {
            mew4g_gs_set(sel);
            return;
        }
    }
    if (g_host_fallback)
        mew4g_gs_set(g_host_fallback);
}

void sdl_host_leave(void) {
    u16 fs_sel = 0;
    __asm__ __volatile__("movw %%fs, %0" : "=r"(fs_sel));
    if (fs_sel) {
        u16 sel = 0;
        __asm__ __volatile__("movw %%fs:%c1, %0" : "=r"(sel) : "i"(0xE04));
        if (sel) {
            mew4g_gs_set(sel);
            return;
        }
    }
    if (g_musl_fallback)
        mew4g_gs_set(g_musl_fallback);
}

extern "C" int mew4g_sdl_loaded(void) {
    return g_ready;
}

// Resolve SDL on demand. libc++ synchronization objects may be used by static
// constructors, before main() performs the normal startup sequence; in that
// case bootstrap the host loader and load SDL here.
extern "C" int mew4g_sdl_ready(void) {
    static int bootstrapping;
    if (g_ready)
        return 1;
    // Only one thread may bootstrap the host loader; a concurrent caller (for
    // example another static constructor) reports that SDL is not ready yet
    // instead of racing the lazy initialization.
    if (__atomic_exchange_n(&bootstrapping, 1, __ATOMIC_ACQ_REL))
        return 0;
    int ok = 0;
    if (mew4g_static_dlopen_init(nullptr) && sdl_dlopen_init())
        ok = 1;
    __atomic_store_n(&bootstrapping, 0, __ATOMIC_RELEASE);
    return ok;
}
#else
void sdl_host_enter(void) {}
void sdl_host_leave(void) {}
#endif

bool sdl_dlopen_init(void) {
    if (g_ready)
        return true;
    g_host_fallback = mew4g_static_host_gs();
    g_musl_fallback = mew4g_static_musl_gs();
    const Mew4gDlopen* host = mew4g_static_dlopen();
    if (!host) {
        LOG_ERROR("sdl: host dynamic linker is unavailable");
        return false;
    }

    sdl_host_enter();
    g_sdl = host->dlopen("libSDL3.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!g_sdl)
        g_sdl = host->dlopen("libSDL3.so", RTLD_NOW | RTLD_LOCAL);
    if (!g_sdl) {
        const char* err = host->dlerror();
        sdl_host_leave();
        LOG_ERROR("sdl: cannot load libSDL3: %s", err ? err : "unknown error");
        return false;
    }

    // SDL3 exports every entry point under a single ABI version node. Look the
    // versioned symbol up first (that is what a normal link binds to, and it
    // cannot pick up an unrelated symbol of the same name), then fall back to
    // a plain dlsym for unversioned builds.
    static const char kSdl3Version[] = "SDL3_0.0.0";
    const char* missing_names[16];
    u32 missing = 0, unversioned = 0, total = 0;
    for (const SdlSlot* s = g_sdl_slots; s->name; s++) {
        total++;
        void* fn = nullptr;
        if (host->dlvsym)
            fn = host->dlvsym(g_sdl, s->name, kSdl3Version);
        if (!fn) {
            fn = host->dlsym(g_sdl, s->name);
            if (fn)
                unversioned++;
        }
        *s->slot = fn;
        if (!fn) {
            if (missing < 16)
                missing_names[missing] = s->name;
            missing++;
            *s->slot = (void*)(uptr)&sdl_missing;
        }
    }
    sdl_host_leave();

    for (u32 i = 0; i < missing && i < 16; i++)
        LOG_WARN("sdl: host libSDL3 is missing %s", missing_names[i]);

    if (missing)
        LOG_WARN("sdl: %u entry points missing from the host libSDL3", missing);
    if (unversioned)
        LOG_WARN("sdl: %u entry points were resolved only by unversioned dlsym",
                 unversioned);
    LOG_DEBUG("sdl: resolved %u/%u entry points via dlvsym", total - missing, total);
    g_ready = true;
    LOG_DEBUG("sdl: loaded host libSDL3.so.0");
    return true;
}
