#include "bridge/gl_context.h"
#include "bridge/ui_bridge.h"
#include "core/frame_limit.h"
#include "core/log.h"

#include <SDL3/SDL.h>
#ifdef MEW4G_STATIC_MUSL
#include "bridge/sdl_dlopen.h"
#endif

void gl_context_prepare_window(void) {
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
}

static void gl_set_context_attributes(int major, int minor, int profile, int flags) {
    gl_context_prepare_window();
    if (major > 0) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, major);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, minor);
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
                        profile == 1 ? SDL_GL_CONTEXT_PROFILE_CORE
                                     : SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
    int sdl_flags = 0;
    if (flags & 0x0001)
        sdl_flags |= SDL_GL_CONTEXT_DEBUG_FLAG;
    if (flags & 0x0002)
        sdl_flags |= SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, sdl_flags);
}

// SDL_GL_CreateContext makes the new context current on the calling thread.
// The context will be used from a guest thread, and a GL context can only be
// current on one thread at a time, so hand it over by restoring whatever the
// SDL main thread had current before.
static void* gl_create_context_impl(void* sdl_window, int major, int minor, int profile,
                                    int flags, void* share, void* share_window) {
    ui_bridge_assert_main_thread("gl_context_create");
    if (!sdl_window)
        return nullptr;

    SDL_Window* win = (SDL_Window*)sdl_window;
    SDL_Window* prev_window = SDL_GL_GetCurrentWindow();
    SDL_GLContext prev_context = SDL_GL_GetCurrentContext();

    if (share) {
        if (!SDL_GL_MakeCurrent((SDL_Window*)share_window, (SDL_GLContext)share)) {
            LOG_ERROR("wgl: cannot make share context current: %s", SDL_GetError());
            return nullptr;
        }
    }

    gl_set_context_attributes(major, minor, profile, flags);
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, share ? 1 : 0);
    SDL_GLContext ctx = SDL_GL_CreateContext(win);
    // Preserve the creation error before restoring attributes or the old
    // binding, either of which can replace SDL's thread-local error string.
    char create_error[512] = {};
    if (!ctx)
        snprintf(create_error, sizeof(create_error), "%s", SDL_GetError());
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);

    // Query while the new context is still current; this is what WineD3D will
    // see when it probes the context it was handed.
    const char* version = "?";
    const char* renderer = "?";
    if (ctx) {
        typedef const unsigned char* (*GetStringFn)(unsigned int);
        GetStringFn get_string =
            (GetStringFn)(uintptr_t)SDL_GL_GetProcAddress("glGetString");
        if (get_string) {
#ifdef MEW4G_STATIC_MUSL
            // The GL library and its dispatch layer use host (glibc) TLS.
            sdl_host_enter();
#endif
            const char* v = (const char*)get_string(0x1F02);
            const char* r = (const char*)get_string(0x1F01);
#ifdef MEW4G_STATIC_MUSL
            sdl_host_leave();
#endif
            if (v) version = v;
            if (r) renderer = r;
        }
    }

    // Release the new context (and the share source) from this thread.
    if (ctx)
        LOG_DEBUG("wgl: created OpenGL %d.%d context%s: version=%s renderer=%s",
                 major, minor, share ? " (shared)" : "", version, renderer);
    else
        LOG_ERROR("wgl: SDL_GL_CreateContext failed: %s", create_error);

    // GL strings belong to the current context; log them before releasing it.
    // Never hand a context to a guest if the main-thread binding could not be
    // restored: it could remain current on two threads.
    if (!SDL_GL_MakeCurrent(prev_window, prev_context)) {
        LOG_ERROR("wgl: restoring previous OpenGL context failed: %s", SDL_GetError());
        if (ctx)
            SDL_GL_DestroyContext(ctx);
        return nullptr;
    }
    return ctx;
}

void* gl_context_create(void* sdl_window, int major, int minor, int profile, int flags) {
    return gl_create_context_impl(sdl_window, major, minor, profile, flags, nullptr, nullptr);
}

void* gl_context_create_shared(void* sdl_window, int major, int minor, int profile,
                               int flags, void* share, void* share_window) {
    return gl_create_context_impl(sdl_window, major, minor, profile, flags, share, share_window);
}

void gl_context_delete(void* ctx) {
    ui_bridge_assert_main_thread("gl_context_delete");
    if (ctx)
        SDL_GL_DestroyContext((SDL_GLContext)ctx);
}

int gl_context_make_current(void* sdl_window, void* ctx) {
    if (SDL_GL_MakeCurrent((SDL_Window*)sdl_window, (SDL_GLContext)ctx))
        return 0;
    LOG_ERROR("wgl: SDL_GL_MakeCurrent failed: %s", SDL_GetError());
    return -1;
}

void gl_context_swap(void* sdl_window) {
    ui_bridge_assert_main_thread("gl_context_swap");
    if (!sdl_window)
        return;
    static u32 swaps = 0;
    if (!SDL_GL_SwapWindow((SDL_Window*)sdl_window)) {
        LOG_ERROR("wgl: SDL_GL_SwapWindow failed: %s", SDL_GetError());
        return;
    }
    if (++swaps <= 3)
        LOG_DEBUG("wgl: SDL_GL_SwapWindow ok window_id=%u",
                  SDL_GetWindowID((SDL_Window*)sdl_window));
}

int gl_context_set_swap_interval(int interval) {
    ui_bridge_assert_main_thread("gl_context_set_swap_interval");
    return SDL_GL_SetSwapInterval(interval) ? 1 : 0;
}

void* gl_context_get_proc(const char* name) {
    ui_bridge_assert_main_thread("gl_context_get_proc");
    void* p = (void*)(uintptr_t)SDL_GL_GetProcAddress(name);
    if (!p) {
        static bool gl_lib_loaded = false;
        if (!gl_lib_loaded) {
            gl_lib_loaded = true;
            if (SDL_GL_LoadLibrary(nullptr))
                p = (void*)(uintptr_t)SDL_GL_GetProcAddress(name);
        }
    }
    return p;
}

struct GlProcCall {
    const char* name;
};

static void* gl_get_proc_main(void* p) {
    ui_bridge_assert_main_thread("sdl_gl_getprocaddress");
    return gl_context_get_proc(((GlProcCall*)p)->name);
}

void* sdl_gl_getprocaddress(const char* name) {
    if (!name)
        return nullptr;
    if (ui_bridge_is_main_thread())
        return gl_context_get_proc(name);
    GlProcCall call = {name};
    return ui_bridge_call(gl_get_proc_main, &call);
}
