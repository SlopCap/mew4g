// Earliest runtime initialisation (static-musl build only).
//
// libc++'s static constructors use std::mutex/std::condition_variable (the
// iostream/locale initialisation is one example). Those now live on SDL, so
// the host loader and libSDL3 must be available before any constructor runs.
// A libc++ header included from a static initializer can only call into the
// generated SDL wrappers if %fs points at a TEB (the wrappers keep their
// return-address stack and TLS selectors there), so this constructor binds a
// throwaway TEB first.
//
// main() releases it with teb_unbind_current() and binds the real one; because
// the bootstrap slot is freed first, a thread still uses at most three GDT TLS
// entries (glibc TCB, musl TCB, TEB).

#include "core/common.h"

#ifdef MEW4G_STATIC_MUSL

#include "core/arena.h"
#include "core/teb.h"
#include "loader/static_dlopen.h"
#include "bridge/sdl_dlopen.h"

static TEB g_boot_teb __attribute__((aligned(4096)));

// libc++'s iostream/locale initialisation runs at priority 100; this must be
// earlier.
__attribute__((constructor(90))) static void mew4g_early_init(void) {
    // Take the guest address range before the host dynamic linker maps glibc,
    // SDL and their dependencies into this process: those mappings otherwise
    // land inside kArenaBase..kArenaBase+kArenaSizeMax, which makes
    // arena_init() fall back to kArenaSizeMin (which the WineD3D fallback can
    // run out of). arena_init() adopts this reservation (see src/core/arena.cpp).
    arena_reserve(kArenaBase, kArenaSizeMax);
    if (!teb_bind_bootstrap(&g_boot_teb))
        return;
    // Resolve the host loader and libSDL3. Pass nullptr: the initial stack is
    // reconstructed from environ (see src/loader/static_dlopen.cpp).
    if (!mew4g_static_dlopen_init(nullptr))
        return;
    g_boot_teb.host_gs_sel = mew4g_static_host_gs();
    g_boot_teb.musl_gs_sel = mew4g_static_musl_gs();
    sdl_dlopen_init();
}

#endif
