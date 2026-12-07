#pragma once

#include "core/common.h"

// One entry from the generated wrapper table (tools/gen_sdl_wrappers.py).
struct SdlSlot {
    const char* name;
    void** slot;
};

extern const SdlSlot g_sdl_slots[];

// Resolve every SDL entry point from the host libSDL3.so. Requires
// mew4g_static_dlopen_init() to have run.
bool sdl_dlopen_init(void);

// Switch the calling thread between its musl TLS and the host libc TLS. The
// generated SDL wrappers do this around every call; these are for callbacks
// (host -> runtime) and hand-written host calls.
void sdl_host_enter(void);
void sdl_host_leave(void);

// True when the runtime was built to dlopen SDL instead of linking it.
bool sdl_is_dlopen_build(void);

// Make sure the host SDL is loaded; may run the static-dlopen bootstrap when
// called before main() resolved it (e.g. from a static constructor that uses a
// libc++ mutex).
extern "C" int mew4g_sdl_ready(void);

// True once the host SDL has been resolved. Before that the runtime is
// single-threaded and the sync layer must not call into SDL.
extern "C" int mew4g_sdl_loaded(void);
