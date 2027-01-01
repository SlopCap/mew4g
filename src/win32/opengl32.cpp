#include "config.h"
#include "win32/opengl32.h"
#include "win32/win32.h"
#include "bridge/gl_context.h"
#include "bridge/host_thread.h"
#include "bridge/ui_bridge.h"
#include "core/fp_state.h"
#include "core/frame_limit.h"
#include "core/guest_thread.h"
#include "core/log.h"
#include "core/teb.h"
#include "core/time.h"
#include "win32/gdi/gdi.h"
#include "module/module.h"
#include "win32/user32.h"
#include "generated/gl_wrappers.h"
#ifdef MEW4G_STATIC_MUSL
#include "bridge/sdl_dlopen.h"
#endif

#include <SDL3/SDL.h>
#include <string.h>
#include "core/sync.h"

struct PIXELFORMATDESCRIPTOR {
    u16 nSize;
    u16 nVersion;
    u32 dwFlags;
    u8 iPixelType;
    u8 cColorBits;
    u8 cRedBits;
    u8 cRedShift;
    u8 cGreenBits;
    u8 cGreenShift;
    u8 cBlueBits;
    u8 cBlueShift;
    u8 cAlphaBits;
    u8 cAlphaShift;
    u8 cAccumBits;
    u8 cAccumRedBits;
    u8 cAccumGreenBits;
    u8 cAccumBlueBits;
    u8 cAccumAlphaBits;
    u8 cDepthBits;
    u8 cStencilBits;
    u8 cAuxBuffers;
    u8 iLayerType;
    u8 bReserved;
    u32 dwLayerMask;
    u32 dwVisibleMask;
    u32 dwDamageMask;
};

static constexpr u32 PFD_DOUBLEBUFFER_ = 0x00000001;
static constexpr u32 PFD_DRAW_TO_WINDOW_ = 0x00000004;
static constexpr u32 PFD_SUPPORT_OPENGL_ = 0x00000020;
static constexpr u32 WGL_CONTEXT_MAJOR_VERSION_ARB_ = 0x2091;
static constexpr u32 WGL_CONTEXT_MINOR_VERSION_ARB_ = 0x2092;
static constexpr u32 WGL_CONTEXT_FLAGS_ARB_ = 0x2094;
static constexpr u32 WGL_CONTEXT_PROFILE_MASK_ARB_ = 0x9126;
static constexpr u32 WGL_CONTEXT_DEBUG_BIT_ARB_ = 0x0001;
static constexpr u32 WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB_ = 0x0002;
static constexpr u32 WGL_CONTEXT_CORE_PROFILE_BIT_ARB_ = 0x00000001;
static constexpr u32 WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB_ = 0x00000002;

static __thread void* tls_current_hdc = nullptr;
static __thread void* tls_current_hglrc = nullptr;

// WGL context sharing on top of SDL.
//
// SDL can only create a shared context while its share source is current on
// the creating thread (the SDL share-with-current attribute), while WGL allows
// wglShareLists/wglCreateContextAttribsARB without either context being
// current. Guest contexts may also be current on arbitrary guest threads, so
// they cannot be used as SDL share sources.
//
// Each WGL share group therefore owns a private "anchor" context. The anchor
// is only ever made current by the SDL main thread and is never used for
// rendering. Contexts are created lazily on their first wglMakeCurrent (WGL
// requires wglShareLists before that), sharing with the group anchor, so the
// guest-visible context never needs to be current while another one is made.
static constexpr u32 kMaxWglContexts = 256;
static constexpr u32 kMaxShareGroups = 32;

struct WglShareGroup {
    bool used;
    bool creating;
    u32 refs;
    void* anchor;
    // Hidden SDL window the anchor is created and made current on.
    void* anchor_drawable;
    // Read FBO owned by `anchor` on the SDL main thread for presenting shared
    // textures onto the visible window. Destroyed automatically when `anchor`
    // is deleted.
    u32 anchor_read_fbo;
};

struct WglContext {
    bool used;
    u32 group;
    int major;
    int minor;
    int profile;
    int flags;
    void* sdl;
    // Private hidden SDL window this context is rendered on. Each context has
    // its own wl_surface/EGLSurface, so contexts on different threads never
    // contend for one window surface (EGL allows a surface current on only one
    // thread); presentation moves the context to the visible window briefly.
    void* drawable;
    i32 drawable_w;
    i32 drawable_h;
    // Snapshot target used to carry the frame from the private drawable to the
    // visible window. Owned by this context.
    u32 present_fbo;
    u32 present_tex;
    i32 present_w;
    i32 present_h;
    bool created;
    bool shared_once;
    // Guest thread that has this WGL context current, and the window it is
    // current against. Zero means the context is not current.
    u32 owner;
    void* owner_window;
    // Set while the guest API call for lazy creation is in flight. The table
    // lock cannot be held across ui_bridge_call(), so other threads wait here.
    bool creating;
};

static WglShareGroup g_share_groups[kMaxShareGroups];
static WglContext g_wgl_contexts[kMaxWglContexts];
static mew4g_mutex_t g_context_lock = MEW4G_MUTEX_INITIALIZER;
static mew4g_cond_t g_context_cond = MEW4G_COND_INITIALIZER;

static WglContext* context_from_handle_locked(void* handle) {
    uptr p = (uptr)handle;
    uptr base = (uptr)&g_wgl_contexts[0];
    if (p < base || p >= base + sizeof(g_wgl_contexts))
        return nullptr;
    if ((p - base) % sizeof(WglContext) != 0)
        return nullptr;
    WglContext* c = (WglContext*)handle;
    return c->used ? c : nullptr;
}

static u32 group_alloc_locked() {
    for (u32 i = 0; i < kMaxShareGroups; i++) {
        if (!g_share_groups[i].used) {
            memset(&g_share_groups[i], 0, sizeof(g_share_groups[i]));
            g_share_groups[i].used = true;
            g_share_groups[i].refs = 1;
            return i;
        }
    }
    return kMaxShareGroups;
}

static WglContext* context_alloc_locked(u32 group, int major, int minor, int profile,
                                        int flags, bool shared_once) {
    for (u32 i = 0; i < kMaxWglContexts; i++) {
        if (!g_wgl_contexts[i].used) {
            WglContext* c = &g_wgl_contexts[i];
            memset(c, 0, sizeof(*c));
            c->used = true;
            c->group = group;
            c->major = major;
            c->minor = minor;
            c->profile = profile;
            c->flags = flags;
            c->shared_once = shared_once;
            return c;
        }
    }
    return nullptr;
}

struct CreateContextArgs {
    void* window;          // visible window, for the drawable size
    i32 req_w;             // guest client width (may exceed hidden SDL window)
    i32 req_h;             // guest client height
    int major;
    int minor;
    int profile;
    int flags;
    void* anchor;          // existing group anchor, or null
    void* anchor_drawable; // drawable hosting the anchor (in/out)
    void* out_anchor;      // anchor to store in the group
    void* out_context;
    void* drawable;        // hidden drawable hosting the new context
    i32 drawable_w;
    i32 drawable_h;
};

static void* create_context_main(void* p) {
    CreateContextArgs* a = (CreateContextArgs*)p;
    // The anchor and pooled drawables are OpenGL bridge windows: the host
    // binds their EGL/GLX surface to the config selected from the attributes that
    // are set when the window is created. Apply our format first so the
    // surfaces stay compatible with the contexts created below.
    gl_context_prepare_window();
    i32 w = 64, h = 64;
    ui_bridge_window_pixel_size(a->window, &w, &h);
    if (a->req_w > w)
        w = a->req_w;
    if (a->req_h > h)
        h = a->req_h;
    if (w < 64)
        w = 64;
    if (h < 64)
        h = 64;

    // Tear down an anchor this call created when the requested context could
    // not be built. Both fields are handed back to wglMakeCurrent, which must
    // not adopt a destroyed context/drawable into the share group: every later
    // wglMakeCurrent in that group then failed with GLXBadContext.
    auto discard_new_anchor = [a]() {
        if (!a->out_anchor)
            return;
        gl_context_delete(a->out_anchor);
        if (a->anchor_drawable)
            ui_bridge_destroy_window(a->anchor_drawable);
        a->out_anchor = nullptr;
        a->anchor_drawable = nullptr;
    };

    void* anchor = a->anchor;
    if (!anchor) {
        void* anchor_drawable = ui_bridge_create_gl_drawable(64, 64);
        if (!anchor_drawable)
            return nullptr;
        anchor = gl_context_create(anchor_drawable, a->major, a->minor, a->profile,
                                   a->flags);
        if (!anchor) {
            ui_bridge_destroy_window(anchor_drawable);
            return nullptr;
        }
        a->out_anchor = anchor;
        a->anchor_drawable = anchor_drawable;
    }
    if (!a->anchor_drawable) {
        // An anchor without its drawable cannot be activated for sharing.
        discard_new_anchor();
        return nullptr;
    }

    // The pool hands out a hidden drawable with a free seat, creating a new
    // window when every existing seat is taken. Without it each context gets
    // a private drawable, so a window surface is never current on two threads.
#if MEW4G_WGL_POOLED_DRAWABLES
    void* drawable = ui_bridge_acquire_gl_drawable(w, h);
#else
    void* drawable = ui_bridge_create_gl_drawable(w, h);
#endif
    if (!drawable) {
        discard_new_anchor();
        return nullptr;
    }
    a->out_context = gl_context_create_shared(drawable, a->major, a->minor,
                                              a->profile, a->flags, anchor,
                                              a->anchor_drawable);
    if (!a->out_context) {
#if MEW4G_WGL_POOLED_DRAWABLES
        // Free the seat; the pooled window stays hidden for the next context.
        ui_bridge_release_gl_drawable(drawable);
#else
        ui_bridge_destroy_window(drawable);
#endif
        discard_new_anchor();
        return nullptr;
    }
    a->drawable = drawable;
    a->drawable_w = w;
    a->drawable_h = h;
    return nullptr;
}

struct DeleteContextArgs {
    void* context;
    void* drawable;
    u32 present_fbo;
    u32 present_tex;
};

static void* delete_context_main(void* p) {
    DeleteContextArgs* a = (DeleteContextArgs*)p;
    // The present snapshot FBO/texture belong to this context and are not
    // visible to the guest, so destroy them before the context goes away.
    if ((a->present_fbo || a->present_tex) && a->context && a->drawable &&
        gl_context_make_current(a->drawable, a->context) == 0) {
        if (a->present_fbo)
            mew4g_glDeleteFramebuffers(1, &a->present_fbo);
        if (a->present_tex)
            mew4g_glDeleteTextures(1, &a->present_tex);
        gl_context_make_current(nullptr, nullptr);
    }
    gl_context_delete(a->context);
    if (a->drawable) {
#if MEW4G_WGL_POOLED_DRAWABLES
        // Hand the seat back; the drawable itself is reused.
        ui_bridge_release_gl_drawable(a->drawable);
#else
        ui_bridge_destroy_window(a->drawable);
#endif
    }
    return nullptr;
}

struct ResizeDrawableArgs {
    void* old_drawable;
    void* context;
    i32 w;
    i32 h;
    void* new_drawable;
};

// Hidden Wayland surfaces do not resize their EGL backbuffer: SDL_SetWindowSize
// updates SDL's reported window size, but the underlying wl_egl_window keeps
// the size it had when the hidden window was created. dxgl creates its GL
// context on a tiny hidden window before the game window is known, so growing
// the private drawable must replace its window. The same GL context can be
// made current on the replacement window; its objects and state stay intact.
static void* resize_drawable_main(void* p) {
    ResizeDrawableArgs* a = (ResizeDrawableArgs*)p;
    gl_context_prepare_window();
    void* drawable = ui_bridge_create_gl_drawable(a->w, a->h);
    if (!drawable)
        return nullptr;
    if (a->context) {
        if (gl_context_make_current(drawable, a->context) != 0) {
            ui_bridge_destroy_window(drawable);
            return nullptr;
        }
        gl_context_make_current(nullptr, nullptr);
    }
    if (a->old_drawable)
        ui_bridge_destroy_window(a->old_drawable);
    a->new_drawable = drawable;
    return nullptr;
}

static void* resize_drawable(void* drawable, void* context, i32 w, i32 h,
                             bool rebind_caller) {
    if (rebind_caller && context)
        gl_context_make_current(nullptr, nullptr);
    ResizeDrawableArgs a = {drawable, context, w, h, nullptr};
    ui_bridge_call(resize_drawable_main, &a);
    void* new_drawable = a.new_drawable ? a.new_drawable : drawable;
    if (rebind_caller && context)
        gl_context_make_current(new_drawable, context);
    return new_drawable;
}

static void delete_context(void* context, void* drawable, u32 present_fbo, u32 present_tex) {
    if (!context && !drawable)
        return;
    DeleteContextArgs a = {context, drawable, present_fbo, present_tex};
    ui_bridge_call(delete_context_main, &a);
}

struct GroupCleanup {
    void* anchor;
    void* anchor_drawable;
};

static void* delete_group_resources_main(void* p) {
    GroupCleanup* cleanup = (GroupCleanup*)p;
    gl_context_delete(cleanup->anchor);
    if (cleanup->anchor_drawable)
        ui_bridge_destroy_window(cleanup->anchor_drawable);
    return nullptr;
}

// Drop the last reference to a share group. The caller must run the returned
// cleanup on the SDL main thread after releasing g_context_lock.
static void group_release_locked(u32 group, GroupCleanup* cleanup) {
    memset(cleanup, 0, sizeof(*cleanup));
    if (group >= kMaxShareGroups || !g_share_groups[group].used)
        return;
    if (--g_share_groups[group].refs != 0)
        return;
    cleanup->anchor = g_share_groups[group].anchor;
    cleanup->anchor_drawable = g_share_groups[group].anchor_drawable;
    memset(&g_share_groups[group], 0, sizeof(g_share_groups[group]));
}

static void group_cleanup_run(const GroupCleanup* cleanup) {
    if (cleanup->anchor || cleanup->anchor_drawable)
        ui_bridge_call(delete_group_resources_main, (void*)cleanup);
}

// WGL requires a failed wglMakeCurrent to leave the calling thread without a
// current context. Drop the host binding and this thread's ownership record.
static void drop_current_locked(void) {
    if (gl_context_make_current(nullptr, nullptr) != 0)
        LOG_ERROR("wglMakeCurrent: release failed");
    u32 self = guest_thread_current_id();
    for (u32 i = 0; i < kMaxWglContexts; i++) {
        if (g_wgl_contexts[i].used && g_wgl_contexts[i].owner == self) {
            g_wgl_contexts[i].owner = 0;
            g_wgl_contexts[i].owner_window = nullptr;
        }
    }
    tls_current_hdc = nullptr;
    tls_current_hglrc = nullptr;
}

void* gl_host_get_proc(const char* name) {
    return sdl_gl_getprocaddress(name);
}

// Name -> index into glsymbol_map, baked at compile time from the name list
// gl_wrappers.h emits. It lives in read-only memory, so any guest thread may
// search it without a lock and startup does no allocation or hashing.
static constexpr auto g_gl_symbol_map =
    mew4g_static_map_build<false, glsymbol_count, GL_SYMBOL_HASH_CAP>(
        glsymbol_names);

// Called from the loader (GetProcAddress on opengl32.dll) and from
// wglGetProcAddress so the host pointer is fetched at lookup time, while the
// caller's context is current. Returns silently for non-GL names.
extern "C" void mew4g_gl_prepare_symbol(const char* name) {
    u32 index;
    if (mew4g_static_map_get<false>(g_gl_symbol_map, glsymbol_names, name,
                                    &index))
        gl_prepare_entry(&glsymbol_map[index]);
}

// GL debug callbacks cross an ABI boundary: the guest callback uses stdcall
// (Windows APIENTRY), but the host GL library invokes its callback as cdecl.
// These trampolines let the generated wrappers register a host-ABI function
// while still dispatching to the guest callback with stdcall.
static mew4g_mutex_t g_gl_debug_lock = MEW4G_MUTEX_INITIALIZER;
static void* g_gl_debug_callback = nullptr;
static const void* g_gl_debug_user_param = nullptr;
static int g_gl_debug_callback_amd = 0;

void mew4g_gl_debug_callback_bind(void* callback, const void* user_param, int amd) {
    mew4g_mutex_lock(&g_gl_debug_lock);
    g_gl_debug_callback = callback;
    g_gl_debug_user_param = user_param;
    g_gl_debug_callback_amd = amd;
    mew4g_mutex_unlock(&g_gl_debug_lock);
}

void mew4g_gl_debug_callback_host(GLenum source, GLenum type, GLuint id,
                                  GLenum severity, GLsizei length,
                                  const GLchar* message,
                                  const void* user_param) {
    (void)user_param;
#ifdef MEW4G_STATIC_MUSL
    sdl_host_leave(); // host called us: switch to musl TLS for runtime code
#endif
    mew4g_mutex_lock(&g_gl_debug_lock);
    void* cb_ptr = g_gl_debug_callback;
    const void* param = g_gl_debug_user_param;
    int amd = g_gl_debug_callback_amd;
    mew4g_mutex_unlock(&g_gl_debug_lock);
    if (cb_ptr && !amd) {
        bool attached = false;
        if (!mew4g_host_thread_attached()) {
            mew4g_host_thread_enter();
            attached = true;
        }
        {
            GuestCallFp fp;
            Mew4gGlDebugProc cb = (Mew4gGlDebugProc)cb_ptr;
            cb(source, type, id, severity, length, message, param);
        }
        if (attached)
            mew4g_host_thread_leave();
    }
#ifdef MEW4G_STATIC_MUSL
    sdl_host_enter();
#endif
}

void mew4g_gl_debug_callback_host_amd(GLuint id, GLenum category,
                                      GLenum severity, GLsizei length,
                                      const GLchar* message,
                                      void* user_param) {
    (void)user_param;
#ifdef MEW4G_STATIC_MUSL
    sdl_host_leave();
#endif
    mew4g_mutex_lock(&g_gl_debug_lock);
    void* cb_ptr = g_gl_debug_callback;
    const void* param = g_gl_debug_user_param;
    int amd = g_gl_debug_callback_amd;
    mew4g_mutex_unlock(&g_gl_debug_lock);
    if (cb_ptr && amd) {
        bool attached = false;
        if (!mew4g_host_thread_attached()) {
            mew4g_host_thread_enter();
            attached = true;
        }
        {
            GuestCallFp fp;
            Mew4gGlDebugProcAMD cb = (Mew4gGlDebugProcAMD)cb_ptr;
            cb(id, category, severity, length, message, (void*)param);
        }
        if (attached)
            mew4g_host_thread_leave();
    }
#ifdef MEW4G_STATIC_MUSL
    sdl_host_enter();
#endif
}

static void* hdc_window(u32 hdc) {
    u32 hwnd = gdi_dc_hwnd(hdc);
    return hwnd ? user32_get_sdl_window(hwnd) : nullptr;
}

static void fill_pfd(PIXELFORMATDESCRIPTOR* pfd) {
    if (!pfd)
        return;
    memset(pfd, 0, sizeof(*pfd));
    pfd->nSize = sizeof(*pfd);
    pfd->nVersion = 1;
    pfd->dwFlags = PFD_DRAW_TO_WINDOW_ | PFD_SUPPORT_OPENGL_ | PFD_DOUBLEBUFFER_;
    pfd->iPixelType = 0;
    pfd->cColorBits = 32;
    pfd->cRedBits = pfd->cGreenBits = pfd->cBlueBits = pfd->cAlphaBits = 8;
    pfd->cRedShift = 16;
    pfd->cGreenShift = 8;
    pfd->cBlueShift = 0;
    pfd->cAlphaShift = 24;
    pfd->cDepthBits = 24;
    pfd->cStencilBits = 8;
    pfd->iLayerType = 0;
}

extern "C" {
void* MEW4GAPI wglCreateContextAttribsARB(u32 hdc, void* share, const int* attribs);
BOOL MEW4GAPI wglChoosePixelFormatARB(u32 hdc, const int* attribs, const float* values,
                                    u32 count, int* formats, u32* num_formats);
BOOL MEW4GAPI wglGetPixelFormatAttribivARB(u32 hdc, i32 format, i32 layer, u32 count,
                                         const int* attribs, int* values);
BOOL MEW4GAPI wglGetPixelFormatAttribfvARB(u32 hdc, i32 format, i32 layer, u32 count,
                                         const int* attribs, float* values);
const char* MEW4GAPI wglGetExtensionsStringARB(u32 hdc);
const char* MEW4GAPI wglGetExtensionsStringEXT(void);
BOOL MEW4GAPI wglSwapIntervalEXT(i32 interval);
i32 MEW4GAPI wglGetSwapIntervalEXT(void);
BOOL MEW4GAPI wglSetPixelFormatWINE(u32 hdc, i32 format, const void* pfd);
BOOL MEW4GAPI wglMakeContextCurrentARB(u32 draw_hdc, u32 read_hdc, void* ctx);

void* MEW4GAPI wglCreateContext(u32 hdc) {
    if (!hdc_window(hdc)) {
        LOG_ERROR("wgl: HDC %08x has no SDL window", hdc);
        return nullptr;
    }
    mew4g_mutex_lock(&g_context_lock);
    u32 group = group_alloc_locked();
    WglContext* c = nullptr;
    if (group < kMaxShareGroups)
        c = context_alloc_locked(group, 2, 0, 2, 0, false);
    if (!c && group < kMaxShareGroups)
        memset(&g_share_groups[group], 0, sizeof(g_share_groups[group]));
    mew4g_mutex_unlock(&g_context_lock);
    if (!c)
        LOG_ERROR("wgl: out of context handles");
    LOG_DEBUG("wglCreateContext(%08x) -> %p (deferred)", hdc, c);
    return c;
}

BOOL MEW4GAPI wglDeleteContext(void* handle) {
    HostCallFp fp;
    if (!handle) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }

    u32 self = guest_thread_current_id();
    mew4g_mutex_lock(&g_context_lock);
    WglContext* c = context_from_handle_locked(handle);
    if (!c) {
        mew4g_mutex_unlock(&g_context_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (c->creating || (c->owner && c->owner != self)) {
        mew4g_mutex_unlock(&g_context_lock);
        teb_set_last_error(ERROR_BUSY);
        return FALSE_;
    }
    if (tls_current_hglrc == handle)
        drop_current_locked();
    if (c->owner == self) {
        c->owner = 0;
        c->owner_window = nullptr;
    }

    void* sdl_context = c->sdl;
    void* drawable = c->drawable;
    u32 present_fbo = c->present_fbo;
    u32 present_tex = c->present_tex;
    u32 group = c->group;
    memset(c, 0, sizeof(*c));
    GroupCleanup cleanup;
    group_release_locked(group, &cleanup);
    mew4g_mutex_unlock(&g_context_lock);

    delete_context(sdl_context, drawable, present_fbo, present_tex);
    group_cleanup_run(&cleanup);
    LOG_DEBUG("wglDeleteContext(%p)", handle);
    return TRUE_;
}

void* MEW4GAPI wglGetCurrentContext(void) {
    return tls_current_hglrc;
}

void* MEW4GAPI wglGetCurrentDC(void) {
    return tls_current_hdc;
}

BOOL MEW4GAPI wglMakeCurrent(u32 hdc, void* handle) {
    HostCallFp fp;
    if (!handle) {
        mew4g_mutex_lock(&g_context_lock);
        drop_current_locked();
        mew4g_mutex_unlock(&g_context_lock);
        return TRUE_;
    }

    void* window = hdc ? hdc_window(hdc) : nullptr;
    if (!window) {
        mew4g_mutex_lock(&g_context_lock);
        drop_current_locked();
        mew4g_mutex_unlock(&g_context_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        LOG_ERROR("wglMakeCurrent: HDC %08x has no SDL window", hdc);
        return FALSE_;
    }
    i32 vw = 0, vh = 0;
    if (!user32_window_client_size(window, &vw, &vh))
        ui_bridge_window_pixel_size(window, &vw, &vh);
    if (vw < 64)
        vw = 64;
    if (vh < 64)
        vh = 64;

    u32 self = guest_thread_current_id();
    for (;;) {
        // The first make-current creates the real GL context. At this point
        // wglShareLists has already run, so group membership is final.
        mew4g_mutex_lock(&g_context_lock);
        WglContext* c = context_from_handle_locked(handle);
        if (!c) {
            drop_current_locked();
            mew4g_mutex_unlock(&g_context_lock);
            teb_set_last_error(ERROR_INVALID_HANDLE);
            return FALSE_;
        }
        if (c->creating) {
            mew4g_cond_wait(&g_context_cond, &g_context_lock);
            mew4g_mutex_unlock(&g_context_lock);
            continue;
        }
        // The same context cannot be current on two threads.
        if (c->owner && c->owner != self) {
            LOG_ERROR("wglMakeCurrent: context %p is current on thread %u (self %u)",
                      handle, c->owner, self);
            drop_current_locked();
            mew4g_mutex_unlock(&g_context_lock);
            teb_set_last_error(ERROR_BUSY);
            return FALSE_;
        }
        // Keep the private drawable large enough for the visible window. A
        // window resize happens on the main thread; reserve the context while
        // the lock is dropped.
        if (c->drawable && (c->drawable_w < vw || c->drawable_h < vh)) {
            void* drawable = c->drawable;
            void* sdl_ctx = c->sdl;
            bool was_current = (tls_current_hglrc == handle);
            c->creating = true;
            mew4g_mutex_unlock(&g_context_lock);
#if MEW4G_WGL_POOLED_DRAWABLES
            // The drawable is shared with the other seats, so it may already
            // have been grown by another context: grow it, never shrink it.
            ui_bridge_grow_window(drawable, vw, vh);
#else
            void* grown = resize_drawable(drawable, sdl_ctx, vw, vh, was_current);
#endif
            mew4g_mutex_lock(&g_context_lock);
            if (c->drawable == drawable) {
#if !MEW4G_WGL_POOLED_DRAWABLES
                if (grown != drawable)
                    c->drawable = grown;
#endif
                if (c->drawable_w < vw)
                    c->drawable_w = vw;
                if (c->drawable_h < vh)
                    c->drawable_h = vh;
            }
            c->creating = false;
            mew4g_cond_broadcast(&g_context_cond);
            mew4g_mutex_unlock(&g_context_lock);
            continue;
        }

        if (!c->created) {
            WglShareGroup* group = &g_share_groups[c->group];
            // The first context in a group also creates its shared anchor.
            // Serialize that per group so two concurrent make-current calls
            // cannot create (and leak) separate anchors.
            if (!group->anchor && group->creating) {
                mew4g_cond_wait(&g_context_cond, &g_context_lock);
                mew4g_mutex_unlock(&g_context_lock);
                continue;
            }

            // Creation runs on the SDL main thread. Release this thread's old
            // binding first; a failure leaves it non-current, as WGL
            // specifies.
            if (tls_current_hglrc)
                drop_current_locked();

            c->creating = true;
            // Reserve the context for the creator while the anchor and
            // context are built on the main thread.
            c->owner = self;
            c->owner_window = window;
            bool owns_group_creation = !group->anchor;
            if (owns_group_creation)
                group->creating = true;
            CreateContextArgs a = {};
            a.window = window;
            a.req_w = vw;
            a.req_h = vh;
            a.major = c->major;
            a.minor = c->minor;
            a.profile = c->profile;
            a.flags = c->flags;
            a.anchor = group->anchor;
            a.anchor_drawable = group->anchor_drawable;
            mew4g_mutex_unlock(&g_context_lock);

            ui_bridge_call(create_context_main, &a);

            mew4g_mutex_lock(&g_context_lock);
            c->creating = false;
            if (owns_group_creation)
                group->creating = false;
            mew4g_cond_broadcast(&g_context_cond);
            // Adopt the anchor only together with a created context;
            // create_context_main clears both when it has to discard them.
            if (a.out_anchor && a.out_context && !group->anchor) {
                group->anchor = a.out_anchor;
                group->anchor_drawable = a.anchor_drawable;
            }
            if (!a.out_context) {
                drop_current_locked();
                mew4g_mutex_unlock(&g_context_lock);
                teb_set_last_error(ERROR_INVALID_PARAMETER);
                LOG_ERROR("wglMakeCurrent: failed to create OpenGL context");
                return FALSE_;
            }
            c->sdl = a.out_context;
            c->drawable = a.drawable;
            c->drawable_w = a.drawable_w;
            c->drawable_h = a.drawable_h;
            c->created = true;
            mew4g_mutex_unlock(&g_context_lock);
            continue;
        }

        if (gl_context_make_current(c->drawable, c->sdl) != 0) {
            drop_current_locked();
            mew4g_mutex_unlock(&g_context_lock);
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            LOG_ERROR("wglMakeCurrent(%08x, %p) failed", hdc, handle);
            return FALSE_;
        }
        // The host call replaces this thread's previous binding.
        for (u32 i = 0; i < kMaxWglContexts; i++) {
            WglContext* prev = &g_wgl_contexts[i];
            if (prev != c && prev->used && prev->owner == self) {
                prev->owner = 0;
                prev->owner_window = nullptr;
            }
        }
        c->owner = self;
        c->owner_window = window;
        tls_current_hdc = (void*)(uptr)hdc;
        tls_current_hglrc = handle;
        mew4g_mutex_unlock(&g_context_lock);
        return TRUE_;
    }
}

BOOL MEW4GAPI wglShareLists(void* ctx1, void* ctx2) {
    mew4g_mutex_lock(&g_context_lock);
    WglContext* a = ctx1 ? context_from_handle_locked(ctx1) : nullptr;
    WglContext* b = ctx2 ? context_from_handle_locked(ctx2) : nullptr;
    BOOL ok = FALSE_;
    GroupCleanup cleanup;
    memset(&cleanup, 0, sizeof(cleanup));
    // WGL: the destination must not have been used yet, and a context can be
    // shared only once. The source may be current or already created; the
    // group's anchor makes that irrelevant.
    if (a && b && a != b && !b->created && !b->creating && !b->shared_once &&
        g_share_groups[a->group].used) {
        u32 old_group = b->group;
        if (old_group != a->group) {
            group_release_locked(old_group, &cleanup);
            b->group = a->group;
            g_share_groups[a->group].refs++;
        }
        b->shared_once = true;
        ok = TRUE_;
    }
    mew4g_mutex_unlock(&g_context_lock);
    group_cleanup_run(&cleanup);
    LOG_DEBUG("wglShareLists(%p, %p) -> %d", ctx1, ctx2, ok ? 1 : 0);
    return ok;
}

// Every WGL context renders on its own hidden drawable, so no window surface
// is ever current on two threads and the guest context never leaves its
// private drawable. On SwapBuffers, the guest thread snapshots its backbuffer
// into a shared texture (`present_tex`), inserts a GLsync fence (or glFinish
// fallback), and dispatches presentation to the SDL main thread. The main
// thread binds the share group's anchor context to the visible window, waits
// on the fence, blits the shared texture onto FBO 0, and calls
// gl_context_swap on the window-owning thread as required.
static i32 g_swap_interval = 1;
static u32 g_applied_swap_window_id = 0;
static i32 g_applied_swap_interval = -9999;

static constexpr GLenum kGlSyncGpuCommandsComplete = 0x9117;
static constexpr GLuint64 kGlTimeoutIgnored = 0xFFFFFFFFFFFFFFFFull;

struct PresentMainArgs {
    void* visible;
    void* anchor;
    void* anchor_drawable;
    u32* anchor_read_fbo;
    u32 tex;
    GLsync fence;
    i32 sw;
    i32 sh;
    i32 dx;
    i32 dy;
    i32 dw;
    i32 dh;
    i32 pw;
    i32 ph;
    bool skipped;
};

static void* present_on_main(void* p) {
    PresentMainArgs* a = (PresentMainArgs*)p;
    // Skip swapping minimized, occluded, or guest-hidden windows: on Wayland,
    // compositors stop sending frame callbacks for invisible surfaces, so
    // SDL_GL_SwapWindow on the main thread would stall event pumping and
    // deadlock alt-tab recovery.
    if (!a->visible || !ui_bridge_window_presentable(a->visible)) {
        if (a->fence && a->anchor && a->anchor_drawable &&
            gl_context_make_current(a->anchor_drawable, a->anchor) == 0) {
            mew4g_glDeleteSync(a->fence);
            gl_context_make_current(nullptr, nullptr);
        }
        a->skipped = true;
        return nullptr;
    }
    if (!a->anchor || !a->tex) {
        gl_context_swap(a->visible);
        return nullptr;
    }
    if (gl_context_make_current(a->visible, a->anchor) != 0) {
        if (a->fence && a->anchor_drawable &&
            gl_context_make_current(a->anchor_drawable, a->anchor) == 0) {
            mew4g_glDeleteSync(a->fence);
            gl_context_make_current(nullptr, nullptr);
        }
        return nullptr;
    }

    // Apply the swap interval per visible window (even for the default
    // interval): eglSwapInterval is per-surface, and SDL's Wayland backend
    // requires SDL_GL_SetSwapInterval on the visible surface so it sets
    // eglSwapInterval(0) and paces swaps with its own non-deadlocking frame
    // callback wait instead of letting eglSwapBuffers block indefinitely.
    i32 interval = __atomic_load_n(&g_swap_interval, __ATOMIC_ACQUIRE);
    u32 window_id = SDL_GetWindowID((SDL_Window*)a->visible);
    if (window_id != g_applied_swap_window_id || interval != g_applied_swap_interval) {
        gl_context_set_swap_interval(interval);
        g_applied_swap_window_id = window_id;
        g_applied_swap_interval = interval;
    }

    if (a->fence) {
        mew4g_glWaitSync(a->fence, 0, kGlTimeoutIgnored);
        mew4g_glDeleteSync(a->fence);
    }

    u32 read_fbo = *a->anchor_read_fbo;
    if (!read_fbo) {
        mew4g_glGenFramebuffers(1, &read_fbo);
        *a->anchor_read_fbo = read_fbo;
    }
    if (read_fbo) {
        mew4g_glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
        mew4g_glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                  GL_TEXTURE_2D, a->tex, 0);
        mew4g_glReadBuffer(GL_COLOR_ATTACHMENT0);
        mew4g_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        mew4g_glDrawBuffer(GL_BACK);
        if (a->dx > 0 || a->dy > 0 || a->dw < a->pw || a->dh < a->ph) {
            mew4g_glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            mew4g_glClear(GL_COLOR_BUFFER_BIT);
        }
        mew4g_glBlitFramebuffer(0, 0, a->sw, a->sh,
                             a->dx, a->dy, a->dx + a->dw, a->dy + a->dh,
                             GL_COLOR_BUFFER_BIT, GL_LINEAR);
        // Detach the shared texture so deleting it on the guest context can
        // reclaim its storage immediately.
        mew4g_glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                  GL_TEXTURE_2D, 0, 0);
        mew4g_glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    }

    gl_context_swap(a->visible);
    gl_context_make_current(nullptr, nullptr);
    return nullptr;
}

static void wgl_present(void* visible) {
    if (!visible)
        return;
    if (!tls_current_hglrc) {
        PresentMainArgs args = {};
        args.visible = visible;
        ui_bridge_call(present_on_main, &args);
        if (args.skipped)
            time_sleep_ns(16000000ull);
        else
            frame_limit_wait();
        return;
    }

    mew4g_mutex_lock(&g_context_lock);
    WglContext* c = context_from_handle_locked(tls_current_hglrc);
    void* sdl_context = c ? c->sdl : nullptr;
    void* drawable = c ? c->drawable : nullptr;
    u32 group_idx = c ? c->group : kMaxShareGroups;
    void* anchor = (group_idx < kMaxShareGroups) ? g_share_groups[group_idx].anchor : nullptr;
    void* anchor_drawable =
        (group_idx < kMaxShareGroups) ? g_share_groups[group_idx].anchor_drawable : nullptr;
    u32* anchor_read_fbo =
        (group_idx < kMaxShareGroups) ? &g_share_groups[group_idx].anchor_read_fbo : nullptr;
    u32 fbo = c ? c->present_fbo : 0;
    u32 tex = c ? c->present_tex : 0;
    i32 tex_w = c ? c->present_w : 0;
    i32 tex_h = c ? c->present_h : 0;
    i32 drawable_w = c ? c->drawable_w : 0;
    i32 drawable_h = c ? c->drawable_h : 0;
    mew4g_mutex_unlock(&g_context_lock);
    if (!c || !sdl_context || !drawable || !anchor || !anchor_read_fbo)
        return;

    i32 pw = 0, ph = 0;
    ui_bridge_window_pixel_size(visible, &pw, &ph);
    if (pw <= 0 || ph <= 0)
        return;

    // The guest swap chain renders at its requested size into the private
    // drawable. Desktop fullscreen keeps the monitor at its native mode, so
    // scale the logical frame over the visible drawable.
    //
    // The guest client is the area that actually holds the frame: WineD3D
    // derives its back buffer and its present rectangle from GetClientRect,
    // and while a display mode is active the client tracks the mode (see
    // apply_display_mode_client_size in user32.cpp). Prefer it over the mode:
    // when the window is larger than the requested mode, the window contains a
    // complete upscaled frame, and sampling only the mode region would show a
    // zoomed-in crop.
    bool fullscreen = ui_bridge_window_is_fullscreen(visible);
    i32 sw = 0, sh = 0;
    if (!user32_window_client_size(visible, &sw, &sh)) {
        sw = pw;
        sh = ph;
    }

    // A fullscreen switch or resolution change does not necessarily make the
    // context current again, so grow the drawable to the guest size here;
    // otherwise the frame is clipped to the old drawable and presented
    // magnified.
#if MEW4G_WGL_POOLED_DRAWABLES
    // A pooled drawable is shared with other seats, so this context's recorded
    // size can be stale; grow the window without shrinking it and sample its
    // real pixel size.
    i32 old_drawable_w = drawable_w, old_drawable_h = drawable_h;
    ui_bridge_grow_window(drawable, sw, sh);
    ui_bridge_window_pixel_size(drawable, &drawable_w, &drawable_h);
    if (drawable_w != old_drawable_w || drawable_h != old_drawable_h) {
        gl_context_make_current(drawable, sdl_context);
        mew4g_mutex_lock(&g_context_lock);
        if (c->drawable == drawable) {
            c->drawable_w = drawable_w;
            c->drawable_h = drawable_h;
        }
        mew4g_mutex_unlock(&g_context_lock);
    }
#else
    if (drawable_w < sw || drawable_h < sh) {
        i32 new_w = drawable_w < sw ? sw : drawable_w;
        i32 new_h = drawable_h < sh ? sh : drawable_h;
        void* grown = resize_drawable(drawable, sdl_context, new_w, new_h, true);
        mew4g_mutex_lock(&g_context_lock);
        if (c->drawable == drawable) {
            if (grown != drawable)
                c->drawable = grown;
            c->drawable_w = new_w;
            c->drawable_h = new_h;
        }
        mew4g_mutex_unlock(&g_context_lock);
        drawable = grown;
        drawable_w = new_w;
        drawable_h = new_h;
    }
#endif
    if (sw > drawable_w)
        sw = drawable_w;
    if (sh > drawable_h)
        sh = drawable_h;
    if (sw <= 0 || sh <= 0)
        return;

    i32 dx = 0, dy = 0, dw = pw, dh = ph;
    if (fullscreen && MEW4G_FULLSCREEN_SCALING == MEW4G_FULLSCREEN_SCALING_LETTERBOX) {
        if ((i64)sw * ph > (i64)pw * sh) {
            dh = (i32)((i64)pw * sh / sw);
            dy = (ph - dh) / 2;
        } else if ((i64)sw * ph < (i64)pw * sh) {
            dw = (i32)((i64)ph * sw / sh);
            dx = (pw - dw) / 2;
        }
    }

    {
        static bool logged = false;
        static u32 presents = 0;
        // Log the first frame that actually scales (the window may still be
        // resizing on the first present), or an early windowed frame.
        if (!__atomic_load_n(&logged, __ATOMIC_RELAXED) &&
            (pw != sw || ph != sh || __atomic_add_fetch(&presents, 1, __ATOMIC_RELAXED) > 60)) {
            if (!__atomic_exchange_n(&logged, true, __ATOMIC_RELAXED)) {
                LOG_DEBUG("wgl: present %dx%d -> %dx%d (visible %dx%d, %s)", sw, sh, dw,
                          dh, pw, ph, fullscreen ? "fullscreen" : "windowed");
            }
        }
    }

    // Everything below runs in the guest's context, so preserve the state the
    // game/WineD3D tracks (FBO, texture, PBO bindings, scissor, color mask,
    // sRGB, rasterizer discard).
    GLint prev_read = 0, prev_draw = 0, prev_tex = 0, prev_pbo = 0;
    // Draw/read buffer selection is state too: a game that set GL_NONE or
    // GL_FRONT must get it back after the present blit.
    GLint prev_read_buffer = GL_BACK, prev_draw_buffer = GL_BACK;
    GLint prev_fbo0_read_buffer = GL_BACK;
    bool touched_fbo0_read_buffer = false;
    mew4g_glGetIntegerv(GL_READ_BUFFER, &prev_read_buffer);
    mew4g_glGetIntegerv(GL_DRAW_BUFFER, &prev_draw_buffer);
    mew4g_glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev_read);
    mew4g_glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prev_draw);
    mew4g_glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    mew4g_glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &prev_pbo);
    GLboolean scissor = mew4g_glIsEnabled(GL_SCISSOR_TEST);
    if (scissor)
        mew4g_glDisable(GL_SCISSOR_TEST);
    GLboolean srgb = mew4g_glIsEnabled(GL_FRAMEBUFFER_SRGB);
    if (srgb)
        mew4g_glDisable(GL_FRAMEBUFFER_SRGB);
    GLboolean rast_discard = mew4g_glIsEnabled(GL_RASTERIZER_DISCARD);
    if (rast_discard)
        mew4g_glDisable(GL_RASTERIZER_DISCARD);
    GLboolean color_mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
    mew4g_glGetBooleanv(GL_COLOR_WRITEMASK, color_mask);
    if (!(color_mask[0] && color_mask[1] && color_mask[2] && color_mask[3]))
        mew4g_glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    GLsync fence = nullptr;
    bool ready_to_present = false;

    if (fbo && tex && (tex_w != sw || tex_h != sh)) {
        if (prev_pbo)
            mew4g_glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        mew4g_glBindTexture(GL_TEXTURE_2D, tex);
        mew4g_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, sw, sh, 0, GL_RGBA,
                        GL_UNSIGNED_BYTE, nullptr);
        tex_w = sw;
        tex_h = sh;
    } else if (!fbo || !tex) {
        mew4g_glGenFramebuffers(1, &fbo);
        mew4g_glGenTextures(1, &tex);
        if (!fbo || !tex) {
            if (fbo)
                mew4g_glDeleteFramebuffers(1, &fbo);
            if (tex)
                mew4g_glDeleteTextures(1, &tex);
            fbo = tex = 0;
            goto restore;
        }
        if (prev_pbo)
            mew4g_glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        mew4g_glBindTexture(GL_TEXTURE_2D, tex);
        mew4g_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, sw, sh, 0, GL_RGBA,
                        GL_UNSIGNED_BYTE, nullptr);
        mew4g_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
        mew4g_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                  GL_TEXTURE_2D, tex, 0);
        if (mew4g_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            static bool warned = false;
            if (!__atomic_exchange_n(&warned, true, __ATOMIC_RELAXED))
                LOG_WARN("wgl: present snapshot FBO incomplete; presenting unscaled");
            mew4g_glDeleteFramebuffers(1, &fbo);
            mew4g_glDeleteTextures(1, &tex);
            fbo = tex = 0;
            goto restore;
        }
        tex_w = sw;
        tex_h = sh;
    }
    {
        mew4g_mutex_lock(&g_context_lock);
        if (c->present_fbo == 0 || c->present_fbo == fbo) {
            c->present_fbo = fbo;
            c->present_tex = tex;
            c->present_w = tex_w;
            c->present_h = tex_h;
        }
        mew4g_mutex_unlock(&g_context_lock);
    }

    // Snapshot the private drawable's default framebuffer into the shared
    // texture, then synchronize so the anchor context on the main thread sees
    // the completed blit.
    mew4g_glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    if (prev_read != 0)
        mew4g_glGetIntegerv(GL_READ_BUFFER, &prev_fbo0_read_buffer);
    else
        prev_fbo0_read_buffer = prev_read_buffer;
    touched_fbo0_read_buffer = true;
    mew4g_glReadBuffer(GL_BACK);
    mew4g_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    mew4g_glBlitFramebuffer(0, 0, sw, sh, 0, 0, sw, sh,
                         GL_COLOR_BUFFER_BIT, GL_NEAREST);

    fence = mew4g_glFenceSync(kGlSyncGpuCommandsComplete, 0);
    if (fence)
        mew4g_glFlush();
    else
        mew4g_glFinish();
    ready_to_present = true;

restore:
    if (touched_fbo0_read_buffer) {
        mew4g_glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        mew4g_glReadBuffer((GLenum)prev_fbo0_read_buffer);
    }
    mew4g_glBindFramebuffer(GL_READ_FRAMEBUFFER, prev_read);
    mew4g_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prev_draw);
    if (prev_read != 0)
        mew4g_glReadBuffer((GLenum)prev_read_buffer);
    // Only restore single draw buffer on FBO 0; calling glDrawBuffer on a
    // custom MRT FBO would reset GL_DRAW_BUFFER1..N to GL_NONE.
    if (prev_draw == 0)
        mew4g_glDrawBuffer((GLenum)prev_draw_buffer);
    mew4g_glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
    if (prev_pbo)
        mew4g_glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)prev_pbo);
    mew4g_glColorMask(color_mask[0], color_mask[1], color_mask[2], color_mask[3]);
    if (rast_discard)
        mew4g_glEnable(GL_RASTERIZER_DISCARD);
    if (srgb)
        mew4g_glEnable(GL_FRAMEBUFFER_SRGB);
    if (scissor)
        mew4g_glEnable(GL_SCISSOR_TEST);

    PresentMainArgs args = {};
    args.visible = visible;
    if (ready_to_present) {
        args.anchor = anchor;
        args.anchor_drawable = anchor_drawable;
        args.anchor_read_fbo = anchor_read_fbo;
        args.tex = tex;
        args.fence = fence;
        args.sw = sw;
        args.sh = sh;
        args.dx = dx;
        args.dy = dy;
        args.dw = dw;
        args.dh = dh;
        args.pw = pw;
        args.ph = ph;
    }
    ui_bridge_call(present_on_main, &args);
    if (args.skipped)
        time_sleep_ns(16000000ull);
    else
        frame_limit_wait();
}

BOOL MEW4GAPI wglSwapBuffers(u32 hdc) {
    HostCallFp fp;
    void* window = hdc_window(hdc);
    if (!window)
        return FALSE_;
    if (MEW4G_GL_READBACK) {
        static u32 n = 0;
        u32 cur = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
        if (cur <= 8 || (cur % 300) == 0) {
            typedef void (*ReadPixelsFn)(i32, i32, i32, i32, u32, u32, void*);
            ReadPixelsFn rp = (ReadPixelsFn)sdl_gl_getprocaddress("glReadPixels");
            unsigned char px[4] = {0, 0, 0, 0};
            if (rp) {
#ifdef MEW4G_STATIC_MUSL
                sdl_host_enter();
#endif
                rp(640, 360, 1, 1, 0x1908 /*GL_RGBA*/, 0x1401 /*GL_UNSIGNED_BYTE*/, px);
#ifdef MEW4G_STATIC_MUSL
                sdl_host_leave();
#endif
            }
            LOG_DEBUG("wgl: swap #%u center=%02x%02x%02x%02x", cur, px[0], px[1], px[2], px[3]);
        }
    }
    // wgl_present moves the context to the visible window, blits the snapshot
    // and swaps there, then restores the private drawable.
    wgl_present(window);
    ui_bridge_present_window(window);
    return TRUE_;
}

BOOL MEW4GAPI SwapBuffers(u32 hdc) {
    return wglSwapBuffers(hdc);
}

// WGL extension entry points served through wglGetProcAddress in addition to
// the GL dispatch table.
struct WglExtEntry {
    const char* name;
    void* fn;
};
// Names in the same order as g_wgl_exts; a hash probe selects the function.
static constexpr const char* kWglExtNames[] = {
    "wglCreateContextAttribsARB",
    "wglChoosePixelFormatARB",
    "wglGetPixelFormatAttribivARB",
    "wglGetPixelFormatAttribfvARB",
    "wglGetExtensionsStringARB",
    "wglGetExtensionsStringEXT",
    "wglSwapIntervalEXT",
    "wglGetSwapIntervalEXT",
    "wglSetPixelFormatWINE",
    "wglMakeContextCurrentARB",
    "wglGetCurrentReadDCARB",
    "wglSwapBuffers",
};
static const WglExtEntry g_wgl_exts[] = {
    {"wglCreateContextAttribsARB", (void*)(uptr)&wglCreateContextAttribsARB},
    {"wglChoosePixelFormatARB", (void*)(uptr)&wglChoosePixelFormatARB},
    {"wglGetPixelFormatAttribivARB", (void*)(uptr)&wglGetPixelFormatAttribivARB},
    {"wglGetPixelFormatAttribfvARB", (void*)(uptr)&wglGetPixelFormatAttribfvARB},
    {"wglGetExtensionsStringARB", (void*)(uptr)&wglGetExtensionsStringARB},
    {"wglGetExtensionsStringEXT", (void*)(uptr)&wglGetExtensionsStringEXT},
    {"wglSwapIntervalEXT", (void*)(uptr)&wglSwapIntervalEXT},
    {"wglGetSwapIntervalEXT", (void*)(uptr)&wglGetSwapIntervalEXT},
    {"wglSetPixelFormatWINE", (void*)(uptr)&wglSetPixelFormatWINE},
    {"wglMakeContextCurrentARB", (void*)(uptr)&wglMakeContextCurrentARB},
    {"wglGetCurrentReadDCARB", (void*)(uptr)&wglGetCurrentDC},
    // WineD3D looks the present entry point up through wglGetProcAddress
    // rather than importing it, even though it is a plain WGL 1.0 export.
    {"wglSwapBuffers", (void*)(uptr)&wglSwapBuffers},
};
static_assert(ARRAY_SIZE(kWglExtNames) == ARRAY_SIZE(g_wgl_exts),
              "WGL extension name and function tables must match");
static constexpr auto g_wgl_ext_map =
    mew4g_static_map_build<false, ARRAY_SIZE(kWglExtNames), 32>(kWglExtNames);

void* MEW4GAPI wglGetProcAddress(const char* name) {
    HostCallFp fp;
    if (!name)
        return nullptr;
    u32 index;
    if (mew4g_static_map_get<false>(g_wgl_ext_map, kWglExtNames, name,
                                    &index))
        return g_wgl_exts[index].fn;
    if (!mew4g_static_map_get<false>(g_gl_symbol_map, glsymbol_names, name,
                                     &index))
        return nullptr;
    // Fetch the host entry point now: this is the point where the guest asks
    // for it and the caller's context is current.
    void* real = gl_prepare_entry(&glsymbol_map[index]);
    // wglGetProcAddress reports NULL for entry points the host library cannot
    // provide; a wrapper for a missing function is not usable.
    if (!real)
        return nullptr;
    return glsymbol_map[index].stdcall_proc;
}

static constexpr u32 kMaxPixelFormats = 64;
static uptr g_pf_keys[kMaxPixelFormats];
static i32 g_pf_vals[kMaxPixelFormats];
static u32 g_pf_next;

static uptr pf_key_for_hdc(u32 hdc) {
    void* win = hdc ? hdc_window(hdc) : nullptr;
    return win ? (uptr)win : (uptr)hdc;
}

static i32 pf_get(u32 hdc) {
    uptr key = pf_key_for_hdc(hdc);
    if (!key)
        return 0;
    mew4g_mutex_lock(&g_context_lock);
    i32 val = 0;
    for (u32 i = 0; i < kMaxPixelFormats; i++) {
        if (g_pf_keys[i] == key) {
            val = g_pf_vals[i];
            break;
        }
    }
    mew4g_mutex_unlock(&g_context_lock);
    return val;
}

static void pf_set(u32 hdc, i32 format) {
    uptr key = pf_key_for_hdc(hdc);
    if (!key)
        return;
    mew4g_mutex_lock(&g_context_lock);
    u32 free_slot = kMaxPixelFormats;
    for (u32 i = 0; i < kMaxPixelFormats; i++) {
        if (g_pf_keys[i] == key) {
            g_pf_vals[i] = format;
            mew4g_mutex_unlock(&g_context_lock);
            return;
        }
        if (g_pf_keys[i] == 0 && free_slot == kMaxPixelFormats)
            free_slot = i;
    }
    if (free_slot == kMaxPixelFormats)
        free_slot = g_pf_next++ % kMaxPixelFormats; // evict instead of wedging
    g_pf_keys[free_slot] = key;
    g_pf_vals[free_slot] = format;
    mew4g_mutex_unlock(&g_context_lock);
}

i32 MEW4GAPI wglChoosePixelFormat(u32 hdc, const PIXELFORMATDESCRIPTOR* pfd) {
    (void)hdc;
    (void)pfd;
    return 1;
}

i32 MEW4GAPI wglDescribePixelFormat(u32 hdc, i32 format, u32 size,
                                  PIXELFORMATDESCRIPTOR* pfd) {
    (void)hdc;
    if (format != 1)
        return 0;
    if (size >= sizeof(PIXELFORMATDESCRIPTOR))
        fill_pfd(pfd);
    return 1;
}

i32 MEW4GAPI wglGetPixelFormat(u32 hdc) {
    return pf_get(hdc);
}

BOOL MEW4GAPI wglSetPixelFormat(u32 hdc, i32 format, const PIXELFORMATDESCRIPTOR* pfd) {
    (void)pfd;
    if (format <= 0)
        return FALSE_;
    pf_set(hdc, format);
    return TRUE_;
}

BOOL MEW4GAPI wglSetPixelFormatWINE(u32 hdc, i32 format, const void* pfd) {
    (void)pfd;
    if (format <= 0)
        return FALSE_;
    pf_set(hdc, format);
    return TRUE_;
}

i32 MEW4GAPI ChoosePixelFormat(u32 hdc, const PIXELFORMATDESCRIPTOR* pfd) {
    return wglChoosePixelFormat(hdc, pfd);
}

i32 MEW4GAPI DescribePixelFormat(u32 hdc, i32 format, u32 size,
                               PIXELFORMATDESCRIPTOR* pfd) {
    return wglDescribePixelFormat(hdc, format, size, pfd);
}

i32 MEW4GAPI GetPixelFormat(u32 hdc) {
    return wglGetPixelFormat(hdc);
}

BOOL MEW4GAPI SetPixelFormat(u32 hdc, i32 format, const PIXELFORMATDESCRIPTOR* pfd) {
    return wglSetPixelFormat(hdc, format, pfd);
}

void* MEW4GAPI wglCreateContextAttribsARB(u32 hdc, void* share, const int* attribs) {
    if (!hdc_window(hdc)) {
        LOG_ERROR("wgl: HDC %08x has no SDL window", hdc);
        return nullptr;
    }
    int major = 2, minor = 0, profile = 2, flags = 0;
    bool profile_set = false;
    if (attribs) {
        for (u32 i = 0; attribs[i] != 0; i += 2) {
            int key = attribs[i];
            int value = attribs[i + 1];
            if (key == (int)WGL_CONTEXT_MAJOR_VERSION_ARB_)
                major = value;
            else if (key == (int)WGL_CONTEXT_MINOR_VERSION_ARB_)
                minor = value;
            else if (key == (int)WGL_CONTEXT_PROFILE_MASK_ARB_) {
                if (value & WGL_CONTEXT_CORE_PROFILE_BIT_ARB_) {
                    profile = 1;
                    profile_set = true;
                } else if (value & WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB_) {
                    profile = 2;
                    profile_set = true;
                }
            } else if (key == (int)WGL_CONTEXT_FLAGS_ARB_)
                flags = value;
        }
    }
    if (!profile_set && (major > 3 || (major == 3 && minor >= 2)))
        profile = 1;

    mew4g_mutex_lock(&g_context_lock);
    WglContext* base = share ? context_from_handle_locked(share) : nullptr;
    if (share && !base) {
        mew4g_mutex_unlock(&g_context_lock);
        LOG_ERROR("wglCreateContextAttribsARB: invalid share context %p", share);
        return nullptr;
    }
    u32 group = base ? base->group : group_alloc_locked();
    WglContext* c = nullptr;
    if (group < kMaxShareGroups && g_share_groups[group].used) {
        if (base)
            g_share_groups[group].refs++;
        c = context_alloc_locked(group, major, minor, profile, flags, base != nullptr);
        if (!c) {
            if (base)
                g_share_groups[group].refs--;
            else
                memset(&g_share_groups[group], 0, sizeof(g_share_groups[group]));
        }
    }
    mew4g_mutex_unlock(&g_context_lock);

    if (!c)
        LOG_ERROR("wgl: out of context handles");
    LOG_DEBUG("wglCreateContextAttribsARB(%d.%d profile=%d) -> %p (deferred)", major,
              minor, profile, c);
    return c;
}

BOOL MEW4GAPI wglChoosePixelFormatARB(u32 hdc, const int* attribs, const float* values,
                                    u32 count, int* formats, u32* num_formats) {
    (void)hdc;
    (void)values;
    // Only pixel format 1 exists (RGBA, double-buffered, no stereo/MSAA).
    // Report no match instead of format 1 when the guest requires something
    // we cannot provide; otherwise it renders against the wrong visual.
    if (attribs) {
        for (u32 i = 0; attribs[i] != 0; i += 2) {
            int attr = attribs[i];
            int val = attribs[i + 1];
            if ((attr == 0x2012 && val != 0) ||
                (attr == 0x2041 && val != 0) ||
                (attr == 0x2042 && val != 0) ||
                (attr == 0x2013 && val != 0x202B)) {
                if (num_formats)
                    *num_formats = 0;
                return TRUE_;
            }
        }
    }
    // A count query (nMaxFormats == 0, piFormats == NULL) still reports the
    // number of matching formats.
    if (num_formats)
        *num_formats = 1;
    if (formats && count)
        formats[0] = 1;
    return TRUE_;
}

static int pixel_attrib(int attrib) {
    switch (attrib) {
    case 0x2000: return 1;       // WGL_NUMBER_PIXEL_FORMATS_ARB
    case 0x2001: return 1;       // WGL_DRAW_TO_WINDOW_ARB
    case 0x2002: return 0;       // WGL_DRAW_TO_BITMAP_ARB
    case 0x2003: return 0x2027;  // WGL_ACCELERATION_ARB: FULL_ACCELERATION
    case 0x2004: return 0;       // WGL_NEED_PALETTE_ARB
    case 0x2005: return 0;       // WGL_NEED_SYSTEM_PALETTE_ARB
    case 0x2006: return 0;       // WGL_SWAP_LAYER_BUFFERS_ARB
    case 0x2007: return 0x2029;  // WGL_SWAP_METHOD_ARB: WGL_SWAP_COPY_ARB
    case 0x2008: return 0;       // WGL_NUMBER_OVERLAYS_ARB
    case 0x2009: return 0;       // WGL_NUMBER_UNDERLAYS_ARB
    case 0x200A: return 0;       // WGL_TRANSPARENT_ARB
    case 0x200F: return 1;       // WGL_SUPPORT_GDI_ARB
    case 0x2010: return 1;       // WGL_SUPPORT_OPENGL_ARB
    case 0x2011: return 1;       // WGL_DOUBLE_BUFFER_ARB
    case 0x2012: return 0;       // WGL_STEREO_ARB
    case 0x2013: return 0x202B;  // WGL_PIXEL_TYPE_ARB: WGL_TYPE_RGBA_ARB
    case 0x2014: return 32;      // WGL_COLOR_BITS_ARB
    case 0x2015: return 8;       // WGL_RED_BITS_ARB
    case 0x2016: return 16;      // WGL_RED_SHIFT_ARB
    case 0x2017: return 8;       // WGL_GREEN_BITS_ARB
    case 0x2018: return 8;       // WGL_GREEN_SHIFT_ARB
    case 0x2019: return 8;       // WGL_BLUE_BITS_ARB
    case 0x201A: return 0;       // WGL_BLUE_SHIFT_ARB
    case 0x201B: return 8;       // WGL_ALPHA_BITS_ARB
    case 0x201C: return 24;      // WGL_ALPHA_SHIFT_ARB
    case 0x201D: return 0;       // WGL_ACCUM_BITS_ARB
    case 0x2022: return 24;      // WGL_DEPTH_BITS_ARB
    case 0x2023: return 8;       // WGL_STENCIL_BITS_ARB
    case 0x2024: return 0;       // WGL_AUX_BUFFERS_ARB
    case 0x2041: return 0;       // WGL_SAMPLE_BUFFERS_ARB
    case 0x2042: return 0;       // WGL_SAMPLES_ARB
    case 0x20A9: return 0;       // WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB
    default: return 0;
    }
}

static bool pixel_format_query_valid(i32 format, u32 count, const int* attribs) {
    if (format == 1)
        return true;
    // WGL_NUMBER_PIXEL_FORMATS_ARB (0x2000) is a DC-level query; callers like
    // WineD3D pass iPixelFormat == 0 to ask how many pixel formats exist.
    if (count == 0)
        return false;
    for (u32 i = 0; i < count; i++) {
        if (attribs[i] != 0x2000)
            return false;
    }
    return true;
}

BOOL MEW4GAPI wglGetPixelFormatAttribivARB(u32 hdc, i32 format, i32 layer,
                                         u32 count, const int* attribs, int* values) {
    (void)hdc;
    (void)layer;
    if (!attribs || !values || !pixel_format_query_valid(format, count, attribs))
        return FALSE_;
    for (u32 i = 0; i < count; i++)
        values[i] = pixel_attrib(attribs[i]);
    return TRUE_;
}

BOOL MEW4GAPI wglGetPixelFormatAttribfvARB(u32 hdc, i32 format, i32 layer,
                                         u32 count, const int* attribs, float* values) {
    (void)hdc;
    (void)layer;
    if (!attribs || !values || !pixel_format_query_valid(format, count, attribs))
        return FALSE_;
    for (u32 i = 0; i < count; i++)
        values[i] = (float)pixel_attrib(attribs[i]);
    return TRUE_;
}

const char* MEW4GAPI wglGetExtensionsStringARB(u32 hdc) {
    (void)hdc;
    return "WGL_ARB_create_context WGL_ARB_create_context_profile "
           "WGL_ARB_pixel_format "
           "WGL_EXT_swap_control WGL_WINE_pixel_format_passthrough";
}

const char* MEW4GAPI wglGetExtensionsStringEXT(void) {
    return wglGetExtensionsStringARB(0);
}

struct SwapIntervalMainArgs {
    void* visible;
    void* anchor;
    i32 interval;
};

static void* set_swap_interval_main(void* p) {
    SwapIntervalMainArgs* a = (SwapIntervalMainArgs*)p;
    if (!a->visible || !a->anchor || !ui_bridge_window_alive(a->visible))
        return nullptr;
    if (gl_context_make_current(a->visible, a->anchor) == 0) {
        gl_context_set_swap_interval(a->interval);
        g_applied_swap_window_id = SDL_GetWindowID((SDL_Window*)a->visible);
        g_applied_swap_interval = a->interval;
        gl_context_make_current(nullptr, nullptr);
    }
    return nullptr;
}

BOOL MEW4GAPI wglSwapIntervalEXT(i32 interval) {
    HostCallFp fp;
    if (!tls_current_hglrc)
        return FALSE_;
    __atomic_store_n(&g_swap_interval, interval, __ATOMIC_RELEASE);
    mew4g_mutex_lock(&g_context_lock);
    WglContext* c = context_from_handle_locked(tls_current_hglrc);
    void* visible = c ? c->owner_window : nullptr;
    void* anchor = (c && c->group < kMaxShareGroups) ? g_share_groups[c->group].anchor : nullptr;
    mew4g_mutex_unlock(&g_context_lock);
    if (visible && anchor) {
        SwapIntervalMainArgs args = {visible, anchor, interval};
        ui_bridge_call(set_swap_interval_main, &args);
    }
    return TRUE_;
}

i32 MEW4GAPI wglGetSwapIntervalEXT(void) {
    return __atomic_load_n(&g_swap_interval, __ATOMIC_ACQUIRE);
}

BOOL MEW4GAPI wglMakeContextCurrentARB(u32 draw_hdc, u32 read_hdc, void* ctx) {
    if (draw_hdc != read_hdc) {
        teb_set_last_error(50); // ERROR_NOT_SUPPORTED
        return FALSE_;
    }
    return wglMakeCurrent(draw_hdc, ctx);
}

} // extern "C"

void opengl32_thread_detach(void) {
    if (!tls_current_hglrc)
        return;
    HostCallFp fp;
    mew4g_mutex_lock(&g_context_lock);
    if (tls_current_hglrc)
        drop_current_locked();
    mew4g_mutex_unlock(&g_context_lock);
}

static const ModuleExport g_wgl_exports[] = {
    {"wglCreateContext", 0, (void*)(uptr)&wglCreateContext, nullptr},
    {"wglDeleteContext", 0, (void*)(uptr)&wglDeleteContext, nullptr},
    {"wglGetCurrentContext", 0, (void*)(uptr)&wglGetCurrentContext, nullptr},
    {"wglGetCurrentDC", 0, (void*)(uptr)&wglGetCurrentDC, nullptr},
    {"wglGetProcAddress", 0, (void*)(uptr)&wglGetProcAddress, nullptr},
    {"wglMakeCurrent", 0, (void*)(uptr)&wglMakeCurrent, nullptr},
    {"wglShareLists", 0, (void*)(uptr)&wglShareLists, nullptr},
    {"wglSwapBuffers", 0, (void*)(uptr)&wglSwapBuffers, nullptr},
    {"wglGetPixelFormat", 0, (void*)(uptr)&wglGetPixelFormat, nullptr},
    {"wglSetPixelFormat", 0, (void*)(uptr)&wglSetPixelFormat, nullptr},
    {"wglDescribePixelFormat", 0, (void*)(uptr)&wglDescribePixelFormat, nullptr},
    {"wglChoosePixelFormat", 0, (void*)(uptr)&wglChoosePixelFormat, nullptr},
    {"wglSwapIntervalEXT", 0, (void*)(uptr)&wglSwapIntervalEXT, nullptr},
    {"wglGetSwapIntervalEXT", 0, (void*)(uptr)&wglGetSwapIntervalEXT, nullptr},
    {"wglGetExtensionsStringARB", 0, (void*)(uptr)&wglGetExtensionsStringARB, nullptr},
    {"wglCreateContextAttribsARB", 0, (void*)(uptr)&wglCreateContextAttribsARB, nullptr},
    {"wglChoosePixelFormatARB", 0, (void*)(uptr)&wglChoosePixelFormatARB, nullptr},
    {"wglGetPixelFormatAttribivARB", 0, (void*)(uptr)&wglGetPixelFormatAttribivARB, nullptr},
    {"wglGetPixelFormatAttribfvARB", 0, (void*)(uptr)&wglGetPixelFormatAttribfvARB, nullptr},
    {"wglSetPixelFormatWINE", 0, (void*)(uptr)&wglSetPixelFormatWINE, nullptr},
    {"wglMakeContextCurrentARB", 0, (void*)(uptr)&wglMakeContextCurrentARB, nullptr},
};

void opengl32_init(void) {
    const u32 wgl_count = (u32)ARRAY_SIZE(g_wgl_exports);
    const u32 total = wgl_count + glsymbol_count;
    ModuleExport* combined =
        (ModuleExport*)malloc((usize)total * sizeof(ModuleExport));
    if (!combined)
        return;
    memcpy(combined, g_wgl_exports, (usize)wgl_count * sizeof(ModuleExport));
    for (u32 i = 0; i < glsymbol_count; i++) {
        combined[wgl_count + i].name = glsymbol_map[i].name;
        combined[wgl_count + i].ordinal = 0;
        combined[wgl_count + i].fn = glsymbol_map[i].stdcall_proc;
        combined[wgl_count + i].forwarder = nullptr;
    }
    Module* m = module_register_builtin("opengl32.dll", combined, total, 0, nullptr);
    free(combined);
    if (!m)
        return;
    Module* gdi = module_find("gdi32.dll");
    if (gdi) {
        module_set_export_fn(gdi, "ChoosePixelFormat", (void*)(uptr)&ChoosePixelFormat);
        module_set_export_fn(gdi, "DescribePixelFormat", (void*)(uptr)&DescribePixelFormat);
        module_set_export_fn(gdi, "GetPixelFormat", (void*)(uptr)&GetPixelFormat);
        module_set_export_fn(gdi, "SetPixelFormat", (void*)(uptr)&SetPixelFormat);
        module_set_export_fn(gdi, "SwapBuffers", (void*)(uptr)&SwapBuffers);
    }
    LOG_DEBUG("opengl32: installed WGL + %u GL wrappers", glsymbol_count);
}
