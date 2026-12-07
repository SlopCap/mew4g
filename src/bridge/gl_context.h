#pragma once

#include "core/common.h"

// Set the window/pixel-format GL attributes. Call this before creating any
// SDL_WINDOW_OPENGL window: SDL picks the EGL/GLX config for that window's
// surface at window creation, and the context created later uses the config
// chosen at that point. Windows created under different attributes get
// incompatible surfaces, which EGL rejects with EGL_BAD_MATCH when a context is
// made current on them (including when a pooled drawable is reused).
void gl_context_prepare_window(void);

// OpenGL contexts are created/deleted/swapped on the SDL main thread. The
// context may be made current on the guest thread that issues GL calls.
//
// gl_context_create_shared creates a context sharing with `share`. The caller
// must have made `share` current on the main thread (the SDL main thread owns
// the group's private anchor context, see opengl32.cpp); `share_window` is the
// window the anchor was created with.
void* gl_context_create(void* sdl_window, int major, int minor, int profile, int flags);
void* gl_context_create_shared(void* sdl_window, int major, int minor, int profile,
                               int flags, void* share, void* share_window);
void gl_context_delete(void* ctx);
int gl_context_make_current(void* sdl_window, void* ctx);
void gl_context_swap(void* sdl_window);
int gl_context_set_swap_interval(int interval);
void* gl_context_get_proc(const char* name);
// Thread-safe lookup: marshals SDL_GL_GetProcAddress to the main thread.
void* sdl_gl_getprocaddress(const char* name);
