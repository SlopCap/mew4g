#include "bridge/ui_bridge.h"
#include "bridge/gfx_backend.h"
#include "bridge/gl_context.h"
#include "config.h"
#include "core/sdl_thread.h"
#include "core/guest_thread.h"
#include "bridge/gamepad.h"
#ifdef MEW4G_STATIC_MUSL
#include "bridge/host_thread.h"
#endif
#include "core/log.h"
#include "core/time.h"

#include <SDL3/SDL.h>
#include <pthread.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "core/sync.h"

struct UiCall {
    void* (*fn)(void*);
    void* arg;
    void* result;
    bool done;
    mew4g_mutex_t lock;
    mew4g_cond_t cond;
};

static constexpr u32 kQueueCap = 128;
static UiCall* g_queue[kQueueCap];
static u32 g_head = 0;
static u32 g_tail = 0;
static u32 g_count = 0;
static mew4g_mutex_t g_queue_lock = MEW4G_MUTEX_INITIALIZER;
static mew4g_cond_t g_queue_cond = MEW4G_COND_INITIALIZER;
static unsigned long long g_main_thread_id;
static bool g_init = false;
// Protected by g_queue_lock; shutdown closes admission before draining.
static bool g_accepting = false;
static bool g_sdl = false;
// Serialize SDL_PushEvent with SDL_Quit during shutdown.
static mew4g_mutex_t g_sdl_wake_lock = MEW4G_MUTEX_INITIALIZER;
static void (*g_event_handler)(void*) = nullptr;
static i32 g_width = 1024;
static i32 g_height = 768;
static SDL_DisplayID g_primary_display = 0;
static bool g_primary_override = false;
static i32 g_primary_x = 0, g_primary_y = 0;
static u32 g_wake_event_type = 0;

// Per-window presentation state. Every window is created hidden: the guest's
// ShowWindow only records the intent, and the window is actually shown when
// the first frame is swapped (renderer present for GDI windows, D3D present
// for the game window). Showing a window before its first frame is drawn is
// what produced the empty white/black window at startup.
struct UiWindowState {
    SDL_Window* window;
    SDL_Renderer* renderer;
    SDL_Texture* texture;
    i32 tex_w;
    i32 tex_h;
    bool pending_visible;
    bool software; // painted by the guest, no 3D swap chain
    // Fullscreen the guest asked for. SDL's WINDOW_FULLSCREEN flag only
    // reflects it once the window system has completed the transition
    // (Wayland applies it on a later configure), so the request is what
    // decides how the guest's frame is presented.
    bool fullscreen_requested;
    // Set once SDL reports ENTER_FULLSCREEN (or WINDOW_FULLSCREEN after sync)
    // so a stale LEAVE_FULLSCREEN from an earlier exit cannot cancel a newer
    // in-flight fullscreen request on asynchronous compositors like Wayland.
    bool fullscreen_confirmed;
    // Cap retries when a compositor/WM repeatedly rejects fullscreen with
    // LEAVE_FULLSCREEN so we cannot spin forever.
    u8 fullscreen_retries;
    // True when an async window geometry/state request is in flight and must
    // be synchronized with SDL_SyncWindow() before swapchain creation or
    // pixel-size queries.
    bool sync_pending;
    // Latest windowed presentation state. Window systems apply geometry and
    // decoration changes asynchronously and ignore geometry entirely while a
    // fullscreen transition is in flight, so each item stays pending until
    // SDL accepts it on a windowed window.
    bool bordered, resizable, border_pending;
    bool size_pending, position_pending;
    i32 windowed_w, windowed_h, windowed_x, windowed_y;
    UiWindowState* next;
};

// Only touched on the SDL main thread. States are individually allocated so a
// long-lived window's pointer stays valid while another window is created.
static UiWindowState* g_window_states;

static UiWindowState* window_state(SDL_Window* window, bool create) {
    if (!window)
        return nullptr;
    for (UiWindowState* st = g_window_states; st; st = st->next) {
        if (st->window == window)
            return st;
    }
    if (!create)
        return nullptr;
    UiWindowState* st = (UiWindowState*)calloc(1, sizeof(*st));
    if (!st)
        return nullptr;
    st->window = window;
    st->next = g_window_states;
    g_window_states = st;
    return st;
}

static void window_state_destroy(SDL_Window* window) {
    for (UiWindowState** link = &g_window_states; *link; link = &(*link)->next) {
        UiWindowState* st = *link;
        if (st->window != window)
            continue;
        if (st->texture)
            SDL_DestroyTexture(st->texture);
        if (st->renderer)
            SDL_DestroyRenderer(st->renderer);
        *link = st->next;
        free(st);
        return;
    }
}

// A window counts as fullscreen as soon as the guest asked for it: SDL flips
// its own flag only after the window system completes the transition, and
// trusting that flag made every asynchronous transition look windowed.
static bool window_is_fullscreen(const UiWindowState* st) {
    return st->fullscreen_requested ||
           (SDL_GetWindowFlags(st->window) & SDL_WINDOW_FULLSCREEN);
}

// Synchronize pending asynchronous window state changes with the compositor
// (e.g. Wayland xdg_toplevel configure). No-op on synchronous backends.
// Returns false if SDL_SyncWindow failed or timed out.
static bool window_sync(SDL_Window* win, UiWindowState* st) {
    if (!win)
        return false;
    bool ok = SDL_SyncWindow(win);
    if (!ok)
        LOG_DEBUG("bridge: SDL_SyncWindow failed: %s", SDL_GetError());
    if (st)
        st->sync_pending = false;
    return ok;
}

// Apply the saved windowed state on the SDL thread. Only touch a window that
// is actually windowed: SDL treats size and position as requests the window
// system may still be applying, and a geometry or decoration change issued
// while fullscreen (or while the enter request was still in flight) cancelled
// the fullscreen the guest asked for. Items stay pending when a call fails so
// the next show, request or leave-fullscreen event retries them.
static float display_pixel_density(SDL_DisplayID display) {
    const SDL_DisplayMode* dm = display ? SDL_GetCurrentDisplayMode(display) : nullptr;
    return (dm && dm->pixel_density > 0.0f) ? dm->pixel_density : 1.0f;
}

static float window_pixel_density(SDL_Window* win) {
    if (win) {
        float d = SDL_GetWindowPixelDensity(win);
        if (d > 0.0f)
            return d;
        SDL_DisplayID disp = SDL_GetDisplayForWindow(win);
        if (disp)
            return display_pixel_density(disp);
    }
    return display_pixel_density(g_primary_display);
}

static i32 px_to_pts(i32 px, float density) {
    if (px <= 0 || density <= 0.0f || density == 1.0f)
        return px;
    i32 pts = (i32)((double)px / (double)density + 0.5);
    return pts > 0 ? pts : 1;
}

static i32 pts_to_px(i32 pts, float density) {
    if (pts <= 0 || density <= 0.0f || density == 1.0f)
        return pts;
    i32 px = (i32)((double)pts * (double)density + 0.5);
    return px > 0 ? px : 1;
}

static bool set_window_pixel_size(SDL_Window* win, i32 pw, i32 ph) {
    float density = window_pixel_density(win);
    return SDL_SetWindowSize(win, px_to_pts(pw, density), px_to_pts(ph, density));
}

static bool window_reconcile_windowed(UiWindowState* st) {
    if (!st || window_is_fullscreen(st))
        return false;
    SDL_Window* win = st->window;
    // Geometry/decorations requested while a window is hidden can be ignored
    // by Wayland until the surface is mapped. Keep them pending and apply
    // them in window_show_now() once the window is visible.
    if (SDL_GetWindowFlags(win) & SDL_WINDOW_HIDDEN)
        return false;
    bool changed = false;
    if (st->border_pending) {
        if (SDL_SetWindowBordered(win, st->bordered) &&
            SDL_SetWindowResizable(win, st->resizable)) {
            st->border_pending = false;
            changed = true;
        } else {
            LOG_WARN("bridge: setting window decorations failed: %s", SDL_GetError());
        }
    }
    if (st->position_pending) {
        if (SDL_SetWindowPosition(win, st->windowed_x, st->windowed_y)) {
            st->position_pending = false;
            changed = true;
        } else {
            LOG_WARN("bridge: setting window position failed: %s", SDL_GetError());
        }
    }
    if (st->size_pending) {
        if (set_window_pixel_size(win, st->windowed_w, st->windowed_h)) {
            st->size_pending = false;
            changed = true;
        } else {
            LOG_WARN("bridge: setting window size failed: %s", SDL_GetError());
        }
    }
    if (changed)
        st->sync_pending = true;
    return changed;
}

static bool window_apply_fullscreen(UiWindowState* st, bool* out_ok = nullptr) {
    if (out_ok)
        *out_ok = true;
    SDL_Window* window = st->window;
    // Already claimed or applied by another fullscreen path (DXVK's WSI,
    // WineD3D's own transition); re-requesting it would send a duplicate
    // fullscreen request to the compositor.
    if (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) {
        st->fullscreen_confirmed = true;
        return false;
    }
    SDL_SetWindowAspectRatio(window, 0.0f, 0.0f);
    if (g_primary_override && SDL_GetDisplayForWindow(window) != g_primary_display)
        SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED_DISPLAY(g_primary_display),
                              SDL_WINDOWPOS_CENTERED_DISPLAY(g_primary_display));
    if (!SDL_SetWindowFullscreen(window, true)) {
        LOG_ERROR("bridge: desktop fullscreen failed: %s", SDL_GetError());
        if (out_ok)
            *out_ok = false;
        return false;
    }
    st->sync_pending = true;
    return true;
}

static bool window_show_now(SDL_Window* window) {
    UiWindowState* st = window_state(window, true);
    if (st)
        st->pending_visible = false;
    if (!SDL_ShowWindow(window)) {
        LOG_WARN("bridge: SDL_ShowWindow failed: %s", SDL_GetError());
        if (st)
            st->pending_visible = true;
        return false;
    }
    if (st)
        st->sync_pending = true;
    // The first fullscreen request must be made after SDL_ShowWindow: SDL
    // otherwise records the hidden window as fullscreen without sending a
    // usable request to Wayland when the surface is eventually mapped.
    if (st && !st->software && st->fullscreen_requested) {
        st->fullscreen_retries = 0;
        window_apply_fullscreen(st);
    } else if (st && !st->software &&
               (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN)) {
        // A leave-fullscreen request made while the window was hidden may not
        // have taken effect yet on Wayland; finish it before re-applying the
        // pending windowed geometry.
        if (SDL_SetWindowFullscreen(window, false)) {
            st->sync_pending = true;
            st->fullscreen_confirmed = false;
        } else {
            LOG_WARN("bridge: leaving fullscreen failed: %s", SDL_GetError());
        }
    }
    // Map + configure the window before the caller returns. The first D3D
    // present creates its Vulkan surface/swap chain right after this; if the
    // map is still in flight the surface size can change under the swap chain
    // and the recreate randomly fails at startup.
    bool synced = window_sync(window, st);
    // A request made before the surface existed can still be dropped while the
    // window is being mapped; retry once the window is on screen, then apply
    // whatever windowed state the guest changed meanwhile, and sync again if
    // anything was re-issued so Wayland finishes configuring before return.
    // Skip the second sync if the first already timed out on an unresponsive WM.
    bool reissued = false;
    if (st && !st->software && st->fullscreen_requested)
        reissued |= window_apply_fullscreen(st);
    reissued |= window_reconcile_windowed(st);
    if (reissued && synced)
        window_sync(window, st);
    else if (st)
        st->sync_pending = false;
    if (st)
        st->fullscreen_confirmed = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
    // A game window that appears without input focus silently drops all
    // keyboard input until the user clicks it. Windows gives the freshly
    // shown foreground window focus, so do the same (the window manager may
    // still refuse, but SDL turns that into a FOCUS_GAINED event when it
    // works).
    SDL_SetWindowFocusable(window, true);
    if (!SDL_RaiseWindow(window))
        LOG_DEBUG("bridge: SDL_RaiseWindow failed: %s", SDL_GetError());
    return true;
}

struct UiFocusWindowCall {
    void* window;
};

bool ui_bridge_window_alive(void* sdl_window) {
    ui_bridge_assert_main_thread("ui_bridge_window_alive");
    return window_state((SDL_Window*)sdl_window, false) != nullptr;
}

bool ui_bridge_window_presentable(void* sdl_window) {
    ui_bridge_assert_main_thread("ui_bridge_window_presentable");
    if (!sdl_window)
        return false;
    SDL_Window* win = (SDL_Window*)sdl_window;
    UiWindowState* st = window_state(win, false);
    if (!st)
        return false;
    SDL_WindowFlags flags = SDL_GetWindowFlags(win);
    if (flags & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED))
        return false;
    // Allow the first swap on a hidden window that is about to be revealed by
    // ui_bridge_present_window(), but skip swaps on windows hidden by the guest.
    if ((flags & SDL_WINDOW_HIDDEN) && !st->pending_visible)
        return false;
    return true;
}

static void* ui_focus_window_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_focus_window");
    UiFocusWindowCall* call = (UiFocusWindowCall*)p;
    if (!call->window || !ui_bridge_ensure_sdl())
        return nullptr;
    SDL_Window* win = (SDL_Window*)call->window;
    if (!window_state(win, false))
        return nullptr;
    // Never reveal a window the guest is still keeping hidden.
    if (SDL_GetWindowFlags(win) & SDL_WINDOW_HIDDEN)
        return nullptr;
    if (!(SDL_GetWindowFlags(win) & SDL_WINDOW_INPUT_FOCUS)) {
        SDL_SetWindowFocusable(win, true);
        SDL_RaiseWindow(win);
    }
    return (void*)1;
}

void ui_bridge_focus_window(void* sdl_window) {
    if (!sdl_window)
        return;
    UiFocusWindowCall call = {sdl_window};
    ui_bridge_call(ui_focus_window_main, &call);
}

bool ui_bridge_init(void) {
    g_main_thread_id = mew4g_thread_current_id();
    mew4g_mutex_lock(&g_queue_lock);
    g_head = g_tail = g_count = 0;
    g_accepting = true;
    __atomic_store_n(&g_init, true, __ATOMIC_RELEASE);
    mew4g_mutex_unlock(&g_queue_lock);
    LOG_DEBUG("bridge: initialized");
    return true;
}

bool ui_bridge_is_main_thread(void) {
    return __atomic_load_n(&g_init, __ATOMIC_ACQUIRE) &&
           mew4g_thread_current_id() == g_main_thread_id;
}

void ui_bridge_assert_main_thread(const char* what) {
    if (!ui_bridge_is_main_thread()) {
        LOG_ERROR("SDL/main-thread violation in %s", what ? what : "(unknown)");
        abort();
    }
}

static void refresh_primary_display_metrics(void) {
    if (!g_primary_override)
        g_primary_display = SDL_GetPrimaryDisplay();
    SDL_Rect bounds = {};
    if (g_primary_override && SDL_GetDisplayBounds(g_primary_display, &bounds)) {
        g_primary_x = bounds.x;
        g_primary_y = bounds.y;
    }
    const SDL_DisplayMode* dm = SDL_GetCurrentDisplayMode(g_primary_display);
    if (dm && dm->w > 0 && dm->h > 0) {
        float density = dm->pixel_density > 0.0f ? dm->pixel_density : 1.0f;
        __atomic_store_n(&g_width, pts_to_px(dm->w, density), __ATOMIC_RELEASE);
        __atomic_store_n(&g_height, pts_to_px(dm->h, density), __ATOMIC_RELEASE);
    }
}

bool ui_bridge_ensure_sdl(void) {
    if (__atomic_load_n(&g_sdl, __ATOMIC_ACQUIRE))
        return true;
    if (mew4g_thread_current_id() != g_main_thread_id) {
        LOG_ERROR("bridge: SDL attempted from non-main thread");
        return false;
    }
#if MEW4G_KEEP_FULLSCREEN_ON_FOCUS_LOSS
    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        LOG_ERROR("bridge: SDL_Init failed: %s", SDL_GetError());
        return false;
    }
    g_primary_display = SDL_GetPrimaryDisplay();
    g_primary_override = false;
    g_primary_x = g_primary_y = 0;
    const char* requested = getenv("MEW4G_PRIMARY_DISPLAY");
    if (requested && *requested) {
        char* end = nullptr;
        errno = 0;
        long index = strtol(requested, &end, 10);
        int count = 0;
        SDL_DisplayID* displays = SDL_GetDisplays(&count);
        if (!errno && end != requested && !*end && index >= 0 && index < count && displays) {
            g_primary_display = displays[index];
            g_primary_override = true;
            LOG_INFO("bridge: primary display set to SDL index %ld", index);
        } else {
            LOG_WARN("bridge: invalid MEW4G_PRIMARY_DISPLAY '%s'; using SDL primary", requested);
        }
        SDL_free(displays);
    }
    refresh_primary_display_metrics();
    g_wake_event_type = SDL_RegisterEvents(1);
    __atomic_store_n(&g_sdl, true, __ATOMIC_RELEASE);
    LOG_INFO("bridge: SDL initialized (%dx%d, video=%s)", ui_bridge_display_width(),
             ui_bridge_display_height(), SDL_GetCurrentVideoDriver());
    return true;
}

void ui_bridge_set_event_handler(void (*handler)(void* sdl_event)) {
    g_event_handler = handler;
}

bool ui_bridge_sdl_ready(void) {
    return __atomic_load_n(&g_sdl, __ATOMIC_ACQUIRE);
}

// Called from DXVK's SDL WSI on the main thread.
extern "C" u32 mew4g_sdl_primary_display(void) {
    return ui_bridge_ensure_sdl() ? (u32)g_primary_display : 0;
}

extern "C" int mew4g_sdl_primary_override(void) {
    return ui_bridge_ensure_sdl() && g_primary_override;
}

i32 ui_bridge_display_width(void) {
    return __atomic_load_n(&g_width, __ATOMIC_ACQUIRE);
}

i32 ui_bridge_display_height(void) {
    return __atomic_load_n(&g_height, __ATOMIC_ACQUIRE);
}

#if MEW4G_FEASIBLE_RESOLUTIONS
// Common desktop resolutions not every display reports. They are merged with
// the modes SDL reports so the guest sees the real modes plus these fallbacks.
// A fallback is only advertised when it fits within the current display and no
// real mode already covers that size.
struct FeasibleResolution {
    i32 w, h;
};
static constexpr FeasibleResolution kFeasibleResolutions[] = {
    {3840, 2160}, // 4K UHD
    {2560, 1440}, // 1440p
    {1920, 1200}, // 16:10
    {1920, 1080}, // 1080p
    {1680, 1050}, // 16:10
    {1600, 900},  // 16:9
    {1440, 900},  // 16:10
    {1366, 768},  // 16:9 HD
    {1280, 1024}, // 5:4
    {1280, 800},  // 16:10
    {1280, 720},  // 720p
    {1024, 768},  // 4:3
    {800, 600},   // 4:3
    {640, 480}    // 4:3
};

struct AdvertisedResolution {
    i32 width, height;
    u32 refresh_num, refresh_den;
    i32 refresh_hz;
    i32 bpp;
};

static constexpr i32 kMaxAdvertisedResolutions =
    (i32)(sizeof(kFeasibleResolutions) / sizeof(kFeasibleResolutions[0])) + 128;

static mew4g_mutex_t g_advertised_lock = MEW4G_MUTEX_INITIALIZER;
static AdvertisedResolution g_advertised_modes[kMaxAdvertisedResolutions];
static i32 g_advertised_mode_count = 0;
static SDL_DisplayID g_advertised_display = 0;
static bool g_advertised_valid = false;

static bool feasible_resolution_fits(const FeasibleResolution& r, i32 max_w, i32 max_h) {
    return r.w <= max_w && r.h <= max_h;
}

static void mode_refresh_rational(const SDL_DisplayMode* mode, u32* num, u32* den, i32* hz) {
#if MEW4G_FORCE_60HZ_MODES
    (void)mode;
    *num = 60000u;
    *den = 1000u;
    *hz = 60;
    return;
#else
    if (mode && mode->refresh_rate_numerator > 0 && mode->refresh_rate_denominator > 0) {
        *num = (u32)mode->refresh_rate_numerator;
        *den = (u32)mode->refresh_rate_denominator;
        *hz = (i32)((double)*num / (double)*den + 0.5);
        if (*hz <= 0)
            *hz = 60;
        return;
    }
    if (mode && mode->refresh_rate > 0.0f) {
        *num = (u32)(mode->refresh_rate * 1000.0f + 0.5f);
        *den = 1000u;
        *hz = (i32)(mode->refresh_rate + 0.5f);
        if (*hz <= 0)
            *hz = 60;
        return;
    }
    *num = 60000u;
    *den = 1000u;
    *hz = 60;
#endif
}

// Append one resolution. Real modes deduplicate by (width, height, refresh_hz)
// so distinct refresh rates are preserved; fallback modes deduplicate by
// (width, height) so they only fill in sizes missing from the display's list.
static void advertised_resolution_add(AdvertisedResolution* list, i32* count, i32 width,
                                      i32 height, u32 refresh_num, u32 refresh_den,
                                      i32 refresh_hz, i32 bpp, bool match_refresh) {
    if (width <= 0 || height <= 0)
        return;
    for (i32 i = 0; i < *count; ++i) {
        if (list[i].width == width && list[i].height == height &&
            (!match_refresh || list[i].refresh_hz == refresh_hz))
            return;
    }
    if (*count >= kMaxAdvertisedResolutions)
        return;
    list[*count] = {width, height, refresh_num, refresh_den, refresh_hz, bpp};
    ++*count;
}

static bool advertised_resolution_before(const AdvertisedResolution& a,
                                         const AdvertisedResolution& b) {
    i64 area_a = (i64)a.width * (i64)a.height;
    i64 area_b = (i64)b.width * (i64)b.height;
    if (area_a != area_b)
        return area_a > area_b;
    if (a.width != b.width)
        return a.width > b.width;
    return a.refresh_hz > b.refresh_hz;
}

// Build the advertised mode list: the real display modes (physical pixels,
// preserving distinct refresh rates), guaranteed current desktop mode, and
// feasible fallbacks, sorted largest area first. Must run on the main thread.
static i32 collect_advertised_resolutions(SDL_DisplayID display, AdvertisedResolution* list) {
    i32 count = 0;
    int mode_count = 0;
    SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(display, &mode_count);
    if (modes) {
        for (int i = 0; i < mode_count; ++i) {
            const SDL_DisplayMode* mode = modes[i];
            if (!mode)
                continue;
            float density = mode->pixel_density > 0.0f ? mode->pixel_density : 1.0f;
            i32 pw = pts_to_px(mode->w, density);
            i32 ph = pts_to_px(mode->h, density);
            u32 num = 60000u, den = 1000u;
            i32 hz = 60;
            mode_refresh_rational(mode, &num, &den, &hz);
            advertised_resolution_add(list, &count, pw, ph, num, den, hz, 32, true);
        }
        SDL_free(modes); // one allocation for the whole array
    }
    u32 cur_num = 60000u, cur_den = 1000u;
    i32 cur_hz = 60;
    i32 max_w = ui_bridge_display_width();
    i32 max_h = ui_bridge_display_height();
    if (const SDL_DisplayMode* current = SDL_GetCurrentDisplayMode(display)) {
        mode_refresh_rational(current, &cur_num, &cur_den, &cur_hz);
        if (current->w > 0 && current->h > 0) {
            float density = current->pixel_density > 0.0f ? current->pixel_density : 1.0f;
            max_w = pts_to_px(current->w, density);
            max_h = pts_to_px(current->h, density);
        }
    }
    // Always expose the current desktop resolution even if SDL returned 0 modes
    // and the native size is not in kFeasibleResolutions (e.g. ultrawide).
    advertised_resolution_add(list, &count, max_w, max_h, cur_num, cur_den, cur_hz, 32, true);
    for (const FeasibleResolution& r : kFeasibleResolutions)
        if (feasible_resolution_fits(r, max_w, max_h))
            advertised_resolution_add(list, &count, r.w, r.h, cur_num, cur_den, cur_hz, 32, false);
    for (i32 i = 1; i < count; ++i) {
        AdvertisedResolution item = list[i];
        i32 j = i;
        while (j > 0 && advertised_resolution_before(item, list[j - 1])) {
            list[j] = list[j - 1];
            --j;
        }
        list[j] = item;
    }
    return count;
}

static void* ui_refresh_advertised_modes_main(void* p) {
    (void)p;
    ui_bridge_assert_main_thread("ui_refresh_advertised_modes");
    if (!ui_bridge_ensure_sdl())
        return nullptr;
    AdvertisedResolution tmp[kMaxAdvertisedResolutions];
    i32 count = collect_advertised_resolutions(g_primary_display, tmp);
    mew4g_mutex_lock(&g_advertised_lock);
    memcpy(g_advertised_modes, tmp, (usize)count * sizeof(AdvertisedResolution));
    g_advertised_mode_count = count;
    g_advertised_display = g_primary_display;
    g_advertised_valid = true;
    mew4g_mutex_unlock(&g_advertised_lock);
    return nullptr;
}

static bool ensure_advertised_modes_cached(void) {
    mew4g_mutex_lock(&g_advertised_lock);
    bool valid = g_advertised_valid && g_advertised_display == g_primary_display;
    mew4g_mutex_unlock(&g_advertised_lock);
    if (valid)
        return true;
    if (ui_bridge_is_main_thread())
        ui_refresh_advertised_modes_main(nullptr);
    else
        ui_bridge_call(ui_refresh_advertised_modes_main, nullptr);
    mew4g_mutex_lock(&g_advertised_lock);
    valid = g_advertised_valid;
    mew4g_mutex_unlock(&g_advertised_lock);
    return valid;
}
#else
static void* ui_display_mode_count_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_display_mode_count");
    i32* out = (i32*)p;
    *out = 0;
    if (!ui_bridge_ensure_sdl())
        return nullptr;
    int count = 0;
    SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(g_primary_display, &count);
    SDL_free(modes); // one allocation for the whole array
    *out = count;
    return nullptr;
}
#endif

i32 ui_bridge_display_mode_count(void) {
#if MEW4G_FEASIBLE_RESOLUTIONS
    if (!ensure_advertised_modes_cached())
        return 0;
    mew4g_mutex_lock(&g_advertised_lock);
    i32 count = g_advertised_mode_count;
    mew4g_mutex_unlock(&g_advertised_lock);
    return count;
#else
    i32 count = 0;
    if (ui_bridge_is_main_thread()) {
        ui_display_mode_count_main(&count);
        return count;
    }
    ui_bridge_call(ui_display_mode_count_main, &count);
    return count;
#endif
}

#if !MEW4G_FEASIBLE_RESOLUTIONS
struct UiDisplayModeCall {
    i32 index;
    i32 width;
    i32 height;
    i32 refresh;
    i32 bpp;
    bool result;
};

static void* ui_display_mode_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_display_mode");
    UiDisplayModeCall* call = (UiDisplayModeCall*)p;
    call->result = false;
    if (!ui_bridge_ensure_sdl() || call->index < 0)
        return nullptr;
    int count = 0;
    SDL_DisplayMode** modes =
        SDL_GetFullscreenDisplayModes(g_primary_display, &count);
    if (!modes || call->index >= count) {
        SDL_free(modes);
        return nullptr;
    }
    const SDL_DisplayMode* mode = modes[call->index];
    if (mode) {
        float density = mode->pixel_density > 0.0f ? mode->pixel_density : 1.0f;
        call->width = pts_to_px(mode->w, density);
        call->height = pts_to_px(mode->h, density);
#if MEW4G_FORCE_60HZ_MODES
        call->refresh = 60;
#else
        call->refresh = mode->refresh_rate > 0.0f ? (i32)(mode->refresh_rate + 0.5f) : 60;
#endif
        call->bpp = 32;
        call->result = true;
    }
    SDL_free(modes);
    return call->result ? (void*)1 : nullptr;
}
#endif

bool ui_bridge_display_mode(i32 index, i32* width, i32* height, i32* refresh, i32* bpp) {
#if MEW4G_FEASIBLE_RESOLUTIONS
    if (index < 0 || !ensure_advertised_modes_cached())
        return false;
    mew4g_mutex_lock(&g_advertised_lock);
    bool ok = index < g_advertised_mode_count;
    AdvertisedResolution m = ok ? g_advertised_modes[index] : AdvertisedResolution{};
    mew4g_mutex_unlock(&g_advertised_lock);
    if (!ok)
        return false;
    if (width) *width = m.width;
    if (height) *height = m.height;
    if (refresh) *refresh = m.refresh_hz;
    if (bpp) *bpp = m.bpp;
    return true;
#else
    UiDisplayModeCall call = {index, 0, 0, 0, 0, false};
    if (ui_bridge_is_main_thread())
        ui_display_mode_main(&call);
    else
        ui_bridge_call(ui_display_mode_main, &call);
    if (call.result) {
        if (width) *width = call.width;
        if (height) *height = call.height;
        if (refresh) *refresh = call.refresh;
        if (bpp) *bpp = call.bpp;
    }
    return call.result;
#endif
}

extern "C" int mew4g_sdl_force_60hz(void) {
    return MEW4G_FORCE_60HZ_MODES ? 1 : 0;
}

// Called from DXVK's SDL3 WSI (getDisplayMode) so D3D8/9/10/11/DXGI see the
// same merged feasible-resolution list as user32!EnumDisplaySettings*.
// Returns 1 if index is valid, 0 if out of range, -1 to fall back to raw SDL.
extern "C" int mew4g_sdl_display_mode(u32 display_id, u32 index,
                                      i32* width, i32* height,
                                      u32* refresh_num, u32* refresh_den,
                                      u32* bpp) {
#if MEW4G_FEASIBLE_RESOLUTIONS
    if (!ensure_advertised_modes_cached())
        return -1;
    mew4g_mutex_lock(&g_advertised_lock);
    if (display_id != (u32)g_advertised_display) {
        mew4g_mutex_unlock(&g_advertised_lock);
        return -1;
    }
    if (index >= (u32)g_advertised_mode_count) {
        mew4g_mutex_unlock(&g_advertised_lock);
        return 0;
    }
    AdvertisedResolution m = g_advertised_modes[index];
    mew4g_mutex_unlock(&g_advertised_lock);
    if (width) *width = m.width;
    if (height) *height = m.height;
    if (refresh_num) *refresh_num = m.refresh_num;
    if (refresh_den) *refresh_den = m.refresh_den;
    if (bpp) *bpp = (u32)m.bpp;
    return 1;
#else
    (void)display_id; (void)index; (void)width; (void)height;
    (void)refresh_num; (void)refresh_den; (void)bpp;
    return -1;
#endif
}

void* ui_bridge_call(void* (*fn)(void*), void* arg) {
    if (!__atomic_load_n(&g_init, __ATOMIC_ACQUIRE) || !fn)
        return nullptr;
    if (mew4g_thread_current_id() == g_main_thread_id)
        return fn(arg);
    // SDL's audio and native dialog threads may call back into the guest. A
    // shutdown that joins one of them must not run a queued callback that can
    // synchronously call back to this main thread.
    if (guest_thread_process_exited())
        return nullptr;

    UiCall call;
    memset(&call, 0, sizeof(call));
    call.fn = fn;
    call.arg = arg;
    mew4g_mutex_init(&call.lock, 0);
    mew4g_cond_init(&call.cond);

    mew4g_mutex_lock(&g_queue_lock);
    while (g_count == kQueueCap && g_accepting && !guest_thread_process_exited()) {
        // Pumping happens on the main thread; the guest must wait for room.
        mew4g_cond_timedwait_ms(&g_queue_cond, &g_queue_lock, 10);
    }
    if (!g_accepting || guest_thread_process_exited()) {
        mew4g_mutex_unlock(&g_queue_lock);
        mew4g_cond_destroy(&call.cond);
        mew4g_mutex_destroy(&call.lock);
        return nullptr;
    }
    g_queue[g_tail] = &call;
    g_tail = (g_tail + 1) % kQueueCap;
    g_count++;
    mew4g_cond_signal(&g_queue_cond);
    mew4g_mutex_unlock(&g_queue_lock);
    ui_bridge_wake();

    mew4g_mutex_lock(&call.lock);
    while (!call.done)
        mew4g_cond_wait(&call.cond, &call.lock);
    void* result = call.result;
    mew4g_mutex_unlock(&call.lock);
    mew4g_mutex_destroy(&call.lock);
    mew4g_cond_destroy(&call.cond);
    return result;
}

static void run_one(UiCall* call) {
    void* result = call->fn(call->arg);
    mew4g_mutex_lock(&call->lock);
    call->result = result;
    call->done = true;
    mew4g_cond_signal(&call->cond);
    mew4g_mutex_unlock(&call->lock);
}



struct UiCreateWindowCall {
    const char* title;
    i32 x;
    i32 y;
    i32 w;
    i32 h;
    bool show;
    bool software;
    bool borderless;
    void* window;
};

static void* ui_create_window_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_create_window");
    UiCreateWindowCall* call = (UiCreateWindowCall*)p;
    if (!ui_bridge_ensure_sdl())
        return nullptr;
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (call->software) {
        // Plain GDI windows (the startup splash) are presented through an SDL
        // renderer, so they must not own a Vulkan surface.
    } else if (gfx_backend_is_opengl()) {
        // WineD3D renders through WGL. DXVK asks for its Vulkan surface
        // explicitly through SDL_Vulkan_CreateSurface, so the Vulkan path
        // keeps the plain window it has always used.
        flags |= SDL_WINDOW_OPENGL;
    }
    if (call->borderless)
        flags |= SDL_WINDOW_BORDERLESS;
    // Always start hidden; ShowWindow only records intent and the first
    // swapped frame reveals the window.
    flags |= SDL_WINDOW_HIDDEN;
    // The window's EGL/GLX surface is configured at creation from the current
    // GL attributes. Use the same format as the hidden WGL drawables so a
    // context can be made current on this window when presenting.
    if (flags & SDL_WINDOW_OPENGL)
        gl_context_prepare_window();
    float density = display_pixel_density(g_primary_display);
    SDL_Window* window = SDL_CreateWindow(
        call->title && call->title[0] ? call->title : "mew4g",
        px_to_pts(call->w, density), px_to_pts(call->h, density), flags);
    if (!window) {
        LOG_ERROR("bridge: SDL_CreateWindow failed: %s", SDL_GetError());
        return nullptr;
    }
    UiWindowState* st = window_state(window, true);
    if (!st) {
        LOG_ERROR("bridge: no presentation state available for window");
        SDL_DestroyWindow(window);
        return nullptr;
    }
    st->pending_visible = call->show;
    st->software = call->software;
    i32 x = call->x == (i32)0x80000000 ? SDL_WINDOWPOS_UNDEFINED : call->x;
    i32 y = call->y == (i32)0x80000000 ? SDL_WINDOWPOS_UNDEFINED : call->y;
    if (g_primary_override) {
        x = SDL_WINDOWPOS_ISUNDEFINED(x) ? SDL_WINDOWPOS_CENTERED_DISPLAY(g_primary_display) : x + g_primary_x;
        y = SDL_WINDOWPOS_ISUNDEFINED(y) ? SDL_WINDOWPOS_CENTERED_DISPLAY(g_primary_display) : y + g_primary_y;
    }
    if (!SDL_WINDOWPOS_ISUNDEFINED(x) || !SDL_WINDOWPOS_ISUNDEFINED(y))
        SDL_SetWindowPosition(window, x, y);
    // Text characters reach the guest through SDL's text input events, which
    // SDL3 keeps switched off until the window enables them.
    ui_bridge_start_text_input(window);
    call->window = window;
    return window;
}

void* ui_bridge_create_window(const char* title, i32 x, i32 y, i32 w, i32 h,
                              bool show) {
    UiCreateWindowCall call = {title, x, y, w, h, show, false, false, nullptr};
    ui_bridge_call(ui_create_window_main, &call);
    return call.window;
}

void* ui_bridge_create_software_window(const char* title, i32 x, i32 y, i32 w, i32 h,
                                       bool show, bool borderless) {
    UiCreateWindowCall call = {title, x, y, w, h, show, true, borderless, nullptr};
    ui_bridge_call(ui_create_window_main, &call);
    return call.window;
}

struct UiGlDrawableCall {
    i32 w;
    i32 h;
    void* window;
};

static void* ui_create_gl_drawable_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_create_gl_drawable");
    UiGlDrawableCall* call = (UiGlDrawableCall*)p;
    if (!ui_bridge_ensure_sdl())
        return nullptr;
    SDL_Window* window = SDL_CreateWindow(
        "mew4g GL drawable", call->w > 0 ? call->w : 64,
        call->h > 0 ? call->h : 64,
        SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    if (!window) {
        LOG_ERROR("bridge: SDL_CreateWindow(GL drawable) failed: %s", SDL_GetError());
        return nullptr;
    }
    // A private drawable never presents itself, so it does not need a
    // UiWindowState. Registering one made every WGL context and share anchor
    // consume a slot of the fixed window-state table next to the game's real
    // windows. A game that keeps several windows alive (splash, the window a
    // resolution switch is about to replace, one set per D3D device rebuild)
    // could exhaust those slots; WGL context creation then failed silently and
    // the share group was left holding a destroyed anchor.
    call->window = window;
    return window;
}

void* ui_bridge_create_gl_drawable(i32 w, i32 h) {
    UiGlDrawableCall call = {w, h, nullptr};
    ui_bridge_call(ui_create_gl_drawable_main, &call);
    return call.window;
}

// Pooled hidden GL drawables. A slot is one SDL_WINDOW_OPENGL window with
// MEW4G_WGL_POOL_SEATS seats. The table is only touched on the main thread, so
// it needs no lock of its own. Windows are never shown, and a window whose
// seats are all released stays around so the next context can reuse it.
struct UiGlDrawableSlot {
    SDL_Window* window;
    u32 used;
};

static UiGlDrawableSlot g_gl_drawable_slots[64];

struct UiGlDrawableSeatCall {
    i32 w;
    i32 h;
    void* window;
};

static void* ui_acquire_gl_drawable_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_acquire_gl_drawable");
    UiGlDrawableSeatCall* call = (UiGlDrawableSeatCall*)p;
    if (!ui_bridge_ensure_sdl())
        return nullptr;
    static_assert(MEW4G_WGL_POOL_SEATS >= 1, "a pooled drawable needs a seat");
    i32 w = call->w > 0 ? call->w : 64;
    i32 h = call->h > 0 ? call->h : 64;
    for (UiGlDrawableSlot& slot : g_gl_drawable_slots) {
        if (!slot.window || slot.used >= MEW4G_WGL_POOL_SEATS)
            continue;
        i32 cw = 0, ch = 0;
        if (SDL_GetWindowSizeInPixels(slot.window, &cw, &ch) &&
            (cw < w || ch < h)) {
            if (SDL_SetWindowSize(slot.window, cw > w ? cw : w, ch > h ? ch : h))
                SDL_SyncWindow(slot.window);
        }
        slot.used++;
        call->window = slot.window;
        LOG_DEBUG("bridge: GL drawable %p seat %u/%u", (void*)slot.window,
                  slot.used, (u32)MEW4G_WGL_POOL_SEATS);
        return slot.window;
    }
    for (UiGlDrawableSlot& slot : g_gl_drawable_slots) {
        if (slot.window)
            continue;
        SDL_Window* window = SDL_CreateWindow(
            "mew4g GL drawable pool", w, h,
            SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
        if (!window) {
            LOG_ERROR("bridge: SDL_CreateWindow(GL drawable pool) failed: %s",
                      SDL_GetError());
            return nullptr;
        }
        slot.window = window;
        slot.used = 1;
        call->window = window;
        LOG_DEBUG("bridge: new GL drawable %p (%dx%d, %u seats)",
                  (void*)window, w, h, (u32)MEW4G_WGL_POOL_SEATS);
        return window;
    }
    LOG_ERROR("bridge: out of GL drawable slots");
    return nullptr;
}

void* ui_bridge_acquire_gl_drawable(i32 w, i32 h) {
    UiGlDrawableSeatCall call = {w, h, nullptr};
    ui_bridge_call(ui_acquire_gl_drawable_main, &call);
    return call.window;
}

static void* ui_release_gl_drawable_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_release_gl_drawable");
    SDL_Window* window = (SDL_Window*)p;
    for (UiGlDrawableSlot& slot : g_gl_drawable_slots) {
        if (slot.window != window)
            continue;
        if (slot.used)
            slot.used--;
        LOG_DEBUG("bridge: GL drawable %p seats in use %u", (void*)window,
                  slot.used);
        return nullptr;
    }
    return nullptr;
}

void ui_bridge_release_gl_drawable(void* sdl_window) {
    if (!sdl_window)
        return;
    ui_bridge_call(ui_release_gl_drawable_main, sdl_window);
}

struct UiGrowWindowCall {
    void* window;
    i32 w;
    i32 h;
};

static void* ui_grow_window_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_grow_window");
    UiGrowWindowCall* call = (UiGrowWindowCall*)p;
    if (!call->window)
        return nullptr;
    SDL_Window* win = (SDL_Window*)call->window;
    i32 cw = 0, ch = 0;
    if (!SDL_GetWindowSizeInPixels(win, &cw, &ch))
        return nullptr;
    if (call->w > cw || call->h > ch) {
        if (set_window_pixel_size(win, call->w > cw ? call->w : cw,
                                  call->h > ch ? call->h : ch))
            SDL_SyncWindow(win);
    }
    return nullptr;
}

void ui_bridge_grow_window(void* sdl_window, i32 w, i32 h) {
    if (!sdl_window)
        return;
    UiGrowWindowCall call = {sdl_window, w, h};
    ui_bridge_call(ui_grow_window_main, &call);
}

struct UiWindowInfoCall {
    void* window;
    i32 w;
    i32 h;
    bool fullscreen;
};

static void* ui_window_info_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_window_info");
    UiWindowInfoCall* call = (UiWindowInfoCall*)p;
    if (!call->window)
        return nullptr;
    SDL_Window* win = (SDL_Window*)call->window;
    UiWindowState* st = window_state(win, false);
    if (st && st->sync_pending && !(SDL_GetWindowFlags(win) & SDL_WINDOW_HIDDEN))
        window_sync(win, st);
    i32 w = 0, h = 0;
    if (!SDL_GetWindowSizeInPixels(win, &w, &h) || w <= 0 || h <= 0) {
        w = h = 0;
    }
    call->w = w;
    call->h = h;
    call->fullscreen = st ? window_is_fullscreen(st)
                          : (SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN) != 0;
    return nullptr;
}

void ui_bridge_window_pixel_size(void* sdl_window, i32* w, i32* h) {
    UiWindowInfoCall call = {sdl_window, 0, 0, false};
    if (sdl_window)
        ui_bridge_call(ui_window_info_main, &call);
    if (w)
        *w = call.w;
    if (h)
        *h = call.h;
}

bool ui_bridge_window_is_fullscreen(void* sdl_window) {
    UiWindowInfoCall call = {sdl_window, 0, 0, false};
    if (sdl_window)
        ui_bridge_call(ui_window_info_main, &call);
    return call.fullscreen;
}

struct UiPresentPixelsCall {
    void* window;
    const void* pixels;
    i32 w;
    i32 h;
    bool result;
};

static void* ui_present_pixels_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_present_pixels");
    UiPresentPixelsCall* call = (UiPresentPixelsCall*)p;
    if (!ui_bridge_ensure_sdl() || !call->window || !call->pixels)
        return nullptr;
    SDL_Window* win = (SDL_Window*)call->window;
    UiWindowState* st = window_state(win, false);
    // Never attach an SDL_Renderer to a window that owns a 3D swap chain.
    if (!st || !st->software)
        return nullptr;
    if (!st->renderer) {
        st->renderer = SDL_CreateRenderer(win, nullptr);
        if (!st->renderer)
            st->renderer = SDL_CreateRenderer(win, "software");
        if (!st->renderer) {
            LOG_DEBUG("bridge: SDL_CreateRenderer failed: %s", SDL_GetError());
            return nullptr;
        }
        LOG_DEBUG("bridge: splash renderer=%s", SDL_GetRendererName(st->renderer));
    }
    if (!st->texture || st->tex_w != call->w || st->tex_h != call->h) {
        if (st->texture)
            SDL_DestroyTexture(st->texture);
        st->texture = SDL_CreateTexture(st->renderer, SDL_PIXELFORMAT_ARGB8888,
                                        SDL_TEXTUREACCESS_STREAMING, call->w, call->h);
        if (!st->texture) {
            LOG_DEBUG("bridge: SDL_CreateTexture failed: %s", SDL_GetError());
            return nullptr;
        }
        st->tex_w = call->w;
        st->tex_h = call->h;
    }
    if (!SDL_UpdateTexture(st->texture, nullptr, call->pixels, call->w * 4)) {
        LOG_DEBUG("bridge: SDL_UpdateTexture failed: %s", SDL_GetError());
        return nullptr;
    }
    // Map the window at swap time: the first frame is already in the
    // backbuffer, so the window never appears empty.
    if (st->pending_visible && !window_show_now(win))
        return nullptr;
    if (st->sync_pending && !(SDL_GetWindowFlags(win) & SDL_WINDOW_HIDDEN))
        window_sync(win, st);
    // Fullscreen in letterbox mode keeps the guest aspect ratio and centres
    // the frame, leaving bars on the sides or top/bottom as needed.
    SDL_FRect dst;
    const SDL_FRect* dst_rect = nullptr;
    if (MEW4G_FULLSCREEN_SCALING == MEW4G_FULLSCREEN_SCALING_LETTERBOX &&
        window_is_fullscreen(st)) {
        int ww = 0, wh = 0;
        SDL_GetWindowSizeInPixels(win, &ww, &wh);
        if (ww > 0 && wh > 0) {
            float src_aspect = (float)call->w / (float)call->h;
            float dst_aspect = (float)ww / (float)wh;
            dst.x = 0.0f;
            dst.y = 0.0f;
            dst.w = (float)ww;
            dst.h = (float)wh;
            if (src_aspect > dst_aspect) {
                dst.h = (float)ww / src_aspect;
                dst.y = ((float)wh - dst.h) * 0.5f;
            } else if (src_aspect < dst_aspect) {
                dst.w = (float)wh * src_aspect;
                dst.x = ((float)ww - dst.w) * 0.5f;
            }
            dst_rect = &dst;
        }
    }
    if (!SDL_RenderClear(st->renderer) ||
        !SDL_RenderTexture(st->renderer, st->texture, nullptr, dst_rect) ||
        !SDL_RenderPresent(st->renderer)) {
        LOG_DEBUG("bridge: SDL renderer present failed: %s", SDL_GetError());
        return nullptr;
    }
    call->result = true;
    return (void*)1;
}

bool ui_bridge_present_pixels(void* sdl_window, const void* pixels, i32 w, i32 h) {
    if (!sdl_window || !pixels || w <= 0 || h <= 0 || w > 0x7fffffff / 4)
        return false;
    UiPresentPixelsCall call = {sdl_window, pixels, w, h, false};
    ui_bridge_call(ui_present_pixels_main, &call);
    return call.result;
}

struct UiWindowCall {
    void* window;
    i32 a;
    i32 b;
    const char* text;
};

static void* ui_destroy_window_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_destroy_window");
    UiWindowCall* call = (UiWindowCall*)p;
    if (call->window) {
        window_state_destroy((SDL_Window*)call->window);
        SDL_DestroyWindow((SDL_Window*)call->window);
    }
    return nullptr;
}

void ui_bridge_destroy_window(void* sdl_window) {
    if (!sdl_window)
        return;
    UiWindowCall call = {sdl_window, 0, 0, nullptr};
    ui_bridge_call(ui_destroy_window_main, &call);
}

static void* ui_set_window_position_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_set_window_position");
    UiWindowCall* call = (UiWindowCall*)p;
    if (call->window) {
        SDL_Window* win = (SDL_Window*)call->window;
        UiWindowState* st = window_state(win, false);
        i32 x = call->a + (g_primary_override ? g_primary_x : 0);
        i32 y = call->b + (g_primary_override ? g_primary_y : 0);
        if (st) {
            st->windowed_x = x;
            st->windowed_y = y;
            st->position_pending = true;
            window_reconcile_windowed(st);
        } else if (!SDL_SetWindowPosition(win, x, y)) {
            LOG_WARN("bridge: setting window position failed: %s", SDL_GetError());
        }
    }
    return nullptr;
}

void ui_bridge_set_window_position(void* sdl_window, i32 x, i32 y) {
    if (!sdl_window)
        return;
    UiWindowCall call = {sdl_window, x, y, nullptr};
    ui_bridge_call(ui_set_window_position_main, &call);
}

static void* ui_set_window_size_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_set_window_size");
    UiWindowCall* call = (UiWindowCall*)p;
    if (call->window) {
        SDL_Window* win = (SDL_Window*)call->window;
        UiWindowState* st = window_state(win, false);
        if (st) {
            st->windowed_w = call->a;
            st->windowed_h = call->b;
            st->size_pending = true;
            window_reconcile_windowed(st);
        } else if (!set_window_pixel_size(win, call->a, call->b)) {
            LOG_WARN("bridge: setting window size failed: %s", SDL_GetError());
        }
    }
    return nullptr;
}

void ui_bridge_set_window_size(void* sdl_window, i32 w, i32 h) {
    if (!sdl_window)
        return;
    UiWindowCall call = {sdl_window, w, h, nullptr};
    ui_bridge_call(ui_set_window_size_main, &call);
}

typedef struct {
    void* window;
    bool bordered;
    bool resizable;
} UiWindowBorderCall;

static void* ui_set_window_border_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_set_window_border");
    UiWindowBorderCall* call = (UiWindowBorderCall*)p;
    if (call->window) {
        SDL_Window* win = (SDL_Window*)call->window;
        // Preserve the latest requested decorations even when SDL or DXVK
        // still owns fullscreen; apply them after the compositor exits it.
        UiWindowState* st = window_state(win, false);
        if (st) {
            st->bordered = call->bordered;
            st->resizable = call->resizable;
            st->border_pending = true;
            window_reconcile_windowed(st);
        } else if (!(SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN)) {
            SDL_SetWindowBordered(win, call->bordered);
            SDL_SetWindowResizable(win, call->resizable);
        }
    }
    return nullptr;
}

void ui_bridge_set_window_border(void* sdl_window, bool bordered, bool resizable) {
    if (!sdl_window)
        return;
    UiWindowBorderCall call = {sdl_window, bordered, resizable};
    ui_bridge_call(ui_set_window_border_main, &call);
}

typedef struct {
    void* window;
    bool fullscreen;
    i32 w, h, refresh;
    bool result;
} UiWindowFullscreenCall;

static void* ui_set_window_fullscreen_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_set_window_fullscreen");
    UiWindowFullscreenCall* call = (UiWindowFullscreenCall*)p;
    if (!call->window)
        return nullptr;
    SDL_Window* win = (SDL_Window*)call->window;
    UiWindowState* st = window_state(win, false);
    if (!st) {
        // The private GL drawables have no presentation state and are never
        // driven by guest window messages, but keep the direct path working.
        if (!SDL_SetWindowFullscreen(win, call->fullscreen)) {
            LOG_WARN("bridge: setting fullscreen failed: %s", SDL_GetError());
            return nullptr;
        }
        call->result = true;
        return (void*)1;
    }
    // GDI windows (the startup splash) keep their own size and never enter
    // fullscreen, no matter what the guest's display mode asks for.
    if (st->software) {
        st->fullscreen_requested = false;
        st->fullscreen_confirmed = false;
        if (!SDL_SetWindowFullscreen(win, false))
            LOG_WARN("bridge: leaving fullscreen failed: %s", SDL_GetError());
        SDL_SetWindowAspectRatio(win, 0.0f, 0.0f);
        if (!(SDL_GetWindowFlags(win) & SDL_WINDOW_HIDDEN))
            window_sync(win, st);
        if (window_reconcile_windowed(st) && !(SDL_GetWindowFlags(win) & SDL_WINDOW_HIDDEN))
            window_sync(win, st);
        call->result = true;
        return (void*)1;
    }
#if MEW4G_KEEP_FULLSCREEN_ON_FOCUS_LOSS
    // Desktop fullscreen never takes exclusive display ownership, so keep
    // the SDL window fullscreen when an unfocused game drops out of
    // fullscreen on Alt-Tab / focus loss. Explicit in-game switches to
    // windowed mode happen while the window has input focus.
    if (!call->fullscreen && st->fullscreen_requested &&
        !(SDL_GetWindowFlags(win) & (SDL_WINDOW_INPUT_FOCUS | SDL_WINDOW_HIDDEN))) {
        call->result = true;
        return (void*)1;
    }
#endif
    st->fullscreen_requested = call->fullscreen;
    st->fullscreen_retries = 0;
    if (!call->fullscreen) {
        st->fullscreen_confirmed = false;
        bool ok = SDL_SetWindowFullscreen(win, false);
        if (!ok)
            LOG_WARN("bridge: leaving fullscreen failed: %s", SDL_GetError());
        else
            st->sync_pending = true;
        SDL_SetWindowAspectRatio(win, 0.0f, 0.0f);
        // On visible windows, synchronize the fullscreen exit before applying
        // the saved windowed geometry so Wayland finishes leaving fullscreen
        // and the next swapchain query sees the true windowed pixel size.
        if (!(SDL_GetWindowFlags(win) & SDL_WINDOW_HIDDEN))
            window_sync(win, st);
        if (window_reconcile_windowed(st) && !(SDL_GetWindowFlags(win) & SDL_WINDOW_HIDDEN))
            window_sync(win, st);
        call->result = ok;
        return ok ? (void*)1 : nullptr;
    }
    // Desktop fullscreen only: the guest mode is a render size, never a
    // request to change the monitor's mode. Defer the SDL call while the
    // window is hidden so Wayland gets its first fullscreen request on the
    // mapped surface, from window_show_now().
    if (SDL_GetWindowFlags(win) & SDL_WINDOW_HIDDEN) {
        call->result = true;
        return (void*)1;
    }
    bool ok = true;
    if (window_apply_fullscreen(st, &ok)) {
        window_sync(win, st);
        st->fullscreen_confirmed = (SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN) != 0;
    }
    call->result = ok;
    return ok ? (void*)1 : nullptr;
}

bool ui_bridge_set_window_fullscreen(void* sdl_window, bool fullscreen,
                                     i32 width, i32 height, i32 refresh) {
    if (!sdl_window)
        return false;
    UiWindowFullscreenCall call = {sdl_window, fullscreen, width, height, refresh, false};
    ui_bridge_call(ui_set_window_fullscreen_main, &call);
    return call.result;
}

static void* ui_reveal_swapchain_window_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_reveal_swapchain_window");
    SDL_Window* win = (SDL_Window*)p;
    UiWindowState* st = window_state(win, false);
    if (!win || (st && st->software))
        return nullptr;
    if (SDL_GetWindowFlags(win) & SDL_WINDOW_HIDDEN) {
        window_show_now(win);
    } else if (st && st->sync_pending) {
        window_sync(win, st);
    }
    return nullptr;
}

void ui_bridge_reveal_swapchain_window(void* sdl_window) {
    if (!sdl_window)
        return;
    if (ui_bridge_is_main_thread())
        ui_reveal_swapchain_window_main(sdl_window);
    else
        ui_bridge_call(ui_reveal_swapchain_window_main, sdl_window);
}

static void* ui_set_window_title_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_set_window_title");
    UiWindowCall* call = (UiWindowCall*)p;
    if (call->window)
        SDL_SetWindowTitle((SDL_Window*)call->window,
                           call->text ? call->text : "");
    return nullptr;
}

void ui_bridge_set_window_title(void* sdl_window, const char* title) {
    if (!sdl_window)
        return;
    UiWindowCall call = {sdl_window, 0, 0, title};
    ui_bridge_call(ui_set_window_title_main, &call);
}

static void* ui_window_id_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_window_id");
    UiWindowCall* call = (UiWindowCall*)p;
    return (void*)(uptr)(call->window ? SDL_GetWindowID((SDL_Window*)call->window) : 0);
}

u32 ui_bridge_window_id(void* sdl_window) {
    if (!sdl_window)
        return 0;
    UiWindowCall call = {sdl_window, 0, 0, nullptr};
    return (u32)(uptr)ui_bridge_call(ui_window_id_main, &call);
}

struct UiShowWindowCall {
    void* window;
    bool visible;
    bool result;
};

static void* ui_show_window_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_show_window");
    UiShowWindowCall* call = (UiShowWindowCall*)p;
    if (!call->window) {
        call->result = false;
        return nullptr;
    }
    SDL_Window* win = (SDL_Window*)call->window;
    UiWindowState* st = window_state(win, true);
    if (call->visible) {
        // Defer the real ShowWindow until the first frame is presented.
        if (st && (SDL_GetWindowFlags(win) & SDL_WINDOW_HIDDEN))
            st->pending_visible = true;
    } else {
        if (st)
            st->pending_visible = false;
        if (!SDL_HideWindow(win))
            LOG_WARN("bridge: SDL_HideWindow failed: %s", SDL_GetError());
    }
    call->result = true;
    return (void*)1;
}

struct UiPresentWindowCall {
    void* window;
    bool result;
};

static void* ui_present_window_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_present_window");
    UiPresentWindowCall* call = (UiPresentWindowCall*)p;
    if (!ui_bridge_ensure_sdl() || !call->window)
        return nullptr;
    SDL_Window* win = (SDL_Window*)call->window;
    UiWindowState* st = window_state(win, true);
    if (st && st->pending_visible && !window_show_now(win))
        return nullptr;
    call->result = true;
    return (void*)1;
}

// The D3D swap chain calls this after the first present. It is the "swap" for
// windows whose content is not drawn through the SDL renderer.
bool ui_bridge_present_window(void* sdl_window) {
    if (!sdl_window)
        return false;
    UiPresentWindowCall call = {sdl_window, false};
    return ui_bridge_call(ui_present_window_main, &call) && call.result;
}

bool ui_bridge_show_window(void* sdl_window, bool visible) {
    if (!sdl_window)
        return false;
    if (ui_bridge_is_main_thread()) {
        UiShowWindowCall call = {sdl_window, visible, false};
        ui_show_window_main(&call);
        return call.result;
    }
    UiShowWindowCall call = {sdl_window, visible, false};
    return ui_bridge_call(ui_show_window_main, &call) && call.result;
}

struct UiCursorVisibleCall {
    bool visible;
    bool result;
};

static void* ui_cursor_visible_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_set_cursor_visible");
    UiCursorVisibleCall* call = (UiCursorVisibleCall*)p;
    if (!ui_bridge_ensure_sdl())
        return nullptr;
    call->result = call->visible ? SDL_ShowCursor() : SDL_HideCursor();
    LOG_DEBUG("ui_bridge: cursor %s -> %d", call->visible ? "show" : "hide",
              call->result);
    return (void*)1;
}

bool ui_bridge_set_cursor_visible(bool visible) {
    if (ui_bridge_is_main_thread()) {
        UiCursorVisibleCall call = {visible, false};
        ui_cursor_visible_main(&call);
        return call.result;
    }
    UiCursorVisibleCall call = {visible, false};
    return ui_bridge_call(ui_cursor_visible_main, &call) && call.result;
}

struct UiCursorCall {
    const u8* data;
    const u8* mask;
    i32 w, h, x, y, pitch_bytes;
    void* cursor;
    int operation;
};

static void* ui_cursor_main(void* p) {
    ui_bridge_assert_main_thread("ui_cursor_main");
    UiCursorCall* c = (UiCursorCall*)p;
    if (!ui_bridge_ensure_sdl()) return nullptr;
    if (c->operation == 0)
        c->cursor = SDL_CreateCursor(c->data, c->mask, c->w, c->h, c->x, c->y);
    else if (c->operation == 1)
        SDL_SetCursor(c->cursor ? (SDL_Cursor*)c->cursor : SDL_GetDefaultCursor());
    else if (c->operation == 2)
        SDL_DestroyCursor((SDL_Cursor*)c->cursor);
    else {
        SDL_Surface* surface = SDL_CreateSurfaceFrom(c->w, c->h, SDL_PIXELFORMAT_ARGB8888,
                                                      (void*)c->data, c->pitch_bytes);
        if (surface) {
            c->cursor = SDL_CreateColorCursor(surface, c->x, c->y);
            SDL_DestroySurface(surface);
        }
    }
    return (void*)1;
}

void* ui_bridge_create_cursor(const u8* data, const u8* mask, i32 w, i32 h,
                              i32 hot_x, i32 hot_y) {
    if (!data || !mask || w <= 0 || h <= 0)
        return nullptr;
    UiCursorCall call = {data, mask, w, h, hot_x, hot_y, 0, nullptr, 0};
    if (ui_bridge_is_main_thread()) ui_cursor_main(&call);
    else ui_bridge_call(ui_cursor_main, &call);
    return call.cursor;
}

void* ui_bridge_create_color_cursor(const u32* pixels, i32 w, i32 h, i32 pitch,
                                    i32 hot_x, i32 hot_y) {
    if (!pixels || w <= 0 || h <= 0 || pitch < w || pitch > 0x7fffffff / 4)
        return nullptr;
    UiCursorCall call = {(const u8*)pixels, nullptr,
                         w, h, hot_x, hot_y, pitch * 4, nullptr, 3};
    if (ui_bridge_is_main_thread()) ui_cursor_main(&call);
    else ui_bridge_call(ui_cursor_main, &call);
    return call.cursor;
}

void ui_bridge_select_cursor(void* cursor) {
    UiCursorCall call = {nullptr, nullptr, 0, 0, 0, 0, 0, cursor, 1};
    if (ui_bridge_is_main_thread()) ui_cursor_main(&call);
    else ui_bridge_call(ui_cursor_main, &call);
}

void ui_bridge_destroy_cursor(void* cursor) {
    if (!cursor) return;
    UiCursorCall call = {nullptr, nullptr, 0, 0, 0, 0, 0, cursor, 2};
    if (ui_bridge_is_main_thread()) ui_cursor_main(&call);
    else ui_bridge_call(ui_cursor_main, &call);
}

struct UiRelativeMouseCall {
    void* window;
    bool relative;
    bool result;
};

static void* ui_relative_mouse_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_set_relative_mouse");
    UiRelativeMouseCall* call = (UiRelativeMouseCall*)p;
    if (!ui_bridge_ensure_sdl() || !window_state((SDL_Window*)call->window, false))
        return nullptr;
    call->result = SDL_SetWindowRelativeMouseMode((SDL_Window*)call->window,
                                                  call->relative);
    LOG_DEBUG("ui_bridge: relative mouse %s -> %d (driver=%s)",
              call->relative ? "on" : "off", call->result,
              SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "?");
    return (void*)1;
}

struct UiTextInputCall {
    void* window;
    bool result;
};

static void* ui_start_text_input_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_start_text_input");
    UiTextInputCall* call = (UiTextInputCall*)p;
    if (!call->window || !ui_bridge_ensure_sdl() ||
        !window_state((SDL_Window*)call->window, false))
        return nullptr;
    call->result = SDL_StartTextInput((SDL_Window*)call->window);
    if (!call->result)
        LOG_DEBUG("bridge: SDL_StartTextInput failed: %s", SDL_GetError());
    return (void*)1;
}

// SDL3 delivers no text input events until a window asks for them. The guest's
// text characters (WM_CHAR) come from those events, so every window enables
// them; SDL starts the platform side of it when the window has focus.
bool ui_bridge_start_text_input(void* sdl_window) {
    if (!sdl_window)
        return false;
    UiTextInputCall call = {sdl_window, false};
    if (ui_bridge_is_main_thread()) {
        ui_start_text_input_main(&call);
        return call.result;
    }
    return ui_bridge_call(ui_start_text_input_main, &call) && call.result;
}

bool ui_bridge_set_relative_mouse(void* sdl_window, bool relative) {
    if (!sdl_window)
        return false;
    if (ui_bridge_is_main_thread()) {
        UiRelativeMouseCall call = {sdl_window, relative, false};
        ui_relative_mouse_main(&call);
        return call.result;
    }
    UiRelativeMouseCall call = {sdl_window, relative, false};
    return ui_bridge_call(ui_relative_mouse_main, &call) && call.result;
}

struct UiWarpMouseCall {
    void* window;
    i32 x;
    i32 y;
};

static void* ui_warp_mouse_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_warp_mouse");
    UiWarpMouseCall* call = (UiWarpMouseCall*)p;
    if (call->window && window_state((SDL_Window*)call->window, false))
        SDL_WarpMouseInWindow((SDL_Window*)call->window, (float)call->x, (float)call->y);
    return nullptr;
}

void ui_bridge_warp_mouse(void* sdl_window, i32 x, i32 y) {
    if (!sdl_window)
        return;
    UiWarpMouseCall call = {sdl_window, x, y};
    ui_bridge_call(ui_warp_mouse_main, &call);
}

struct UiMousePosCall {
    void* window;
    float x, y;
    bool ok;
};

static void* ui_mouse_pos_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_mouse_position");
    UiMousePosCall* call = (UiMousePosCall*)p;
    if (!call->window || !window_state((SDL_Window*)call->window, false))
        return nullptr;
    if (SDL_GetMouseFocus() == (SDL_Window*)call->window) {
        // Same space as SDL_EVENT_MOUSE_MOTION: relative to the window.
        SDL_GetMouseState(&call->x, &call->y);
    } else {
        // SDL_GetMouseState is relative to whichever window has focus; derive
        // the position for ours from the desktop pointer instead. A window
        // system that cannot report the global pointer leaves the guest's
        // last position untouched.
        float gx = 0, gy = 0;
        int wx = 0, wy = 0;
        SDL_GetGlobalMouseState(&gx, &gy);
        if (!SDL_GetWindowPosition((SDL_Window*)call->window, &wx, &wy))
            return nullptr;
        call->x = gx - (float)wx;
        call->y = gy - (float)wy;
    }
    call->ok = true;
    return nullptr;
}

bool ui_bridge_mouse_position(void* sdl_window, float* x, float* y) {
    if (!sdl_window)
        return false;
    UiMousePosCall call = {sdl_window, 0, 0, false};
    ui_bridge_call(ui_mouse_pos_main, &call);
    if (x)
        *x = call.x;
    if (y)
        *y = call.y;
    return call.ok;
}

struct UiMouseRectCall {
    void* window;
    bool active;
    SDL_Rect rect;
};

static void* ui_set_mouse_rect_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_set_mouse_rect");
    UiMouseRectCall* call = (UiMouseRectCall*)p;
    if (!call->window || !window_state((SDL_Window*)call->window, false))
        return nullptr;
    bool ok = SDL_SetWindowMouseRect((SDL_Window*)call->window,
                                     call->active ? &call->rect : nullptr);
    if (!ok)
        LOG_DEBUG("bridge: SDL_SetWindowMouseRect failed: %s", SDL_GetError());
    return nullptr;
}

void ui_bridge_set_mouse_rect(void* sdl_window, i32 left, i32 top,
                              i32 right, i32 bottom, bool active) {
    if (!sdl_window)
        return;
    UiMouseRectCall call = {};
    call.window = sdl_window;
    i64 w = (i64)right - (i64)left;
    i64 h = (i64)bottom - (i64)top;
    if (active && w > 0 && h > 0 && w <= 0x7fffffff && h <= 0x7fffffff) {
        call.active = true;
        call.rect = {left, top, (int)w, (int)h};
    } else {
        call.active = false;
    }
    ui_bridge_call(ui_set_mouse_rect_main, &call);
}

struct UiMessageBoxCall {
    u32 type;
    const char* caption;
    const char* text;
};

static void* ui_message_box_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_message_box");
    UiMessageBoxCall* call = (UiMessageBoxCall*)p;
    if (!ui_bridge_ensure_sdl())
        return (void*)(uptr)1;
    Uint32 flags = SDL_MESSAGEBOX_INFORMATION;
    u32 icon = call->type & 0xF0;
    if (icon == 0x10)
        flags = SDL_MESSAGEBOX_ERROR;
    else if (icon == 0x30)
        flags = SDL_MESSAGEBOX_WARNING;
    else if (icon == 0x40)
        flags = SDL_MESSAGEBOX_INFORMATION;
    SDL_ShowSimpleMessageBox(flags, call->caption ? call->caption : "mew4g",
                             call->text ? call->text : "", nullptr);
    return (void*)(uptr)1;
}

i32 ui_bridge_message_box(u32 type, const char* caption, const char* text) {
    UiMessageBoxCall call = {type, caption, text};
    ui_bridge_call(ui_message_box_main, &call);
    return 1;
}

// --- Native file dialogs ---------------------------------------------------
//
// SDL's dialog API is asynchronous and may invoke the completion callback from
// another thread, so the guest thread that called GetOpenFileName blocks on a
// condition variable while the main thread keeps pumping events. Filter
// strings must stay alive until the callback runs, hence the copies kept in
// the state instead of pointers into the caller's request.

struct UiFileDialogState {
    mew4g_mutex_t lock;
    mew4g_cond_t cond;
    i32 refs;
    bool done;
    bool selected;
    i32 selected_filter;
    i32 path_count;
    char paths[UI_FILE_DIALOG_MAX_PATHS][UI_FILE_DIALOG_PATH];
    SDL_DialogFileFilter filters[16];
    i32 filter_count;
    char filter_names[16][128];
    char filter_patterns[16][256];
};

static void ui_file_dialog_release(UiFileDialogState* st) {
    mew4g_mutex_lock(&st->lock);
    i32 left = --st->refs;
    mew4g_mutex_unlock(&st->lock);
    if (left == 0) {
        mew4g_mutex_destroy(&st->lock);
        mew4g_cond_destroy(&st->cond);
        free(st);
    }
}

static void SDLCALL ui_file_dialog_callback(void* userdata, const char* const* filelist,
                                            int filter) {
#ifdef MEW4G_STATIC_MUSL
    mew4g_host_thread_enter();
#endif
    UiFileDialogState* st = (UiFileDialogState*)userdata;
    mew4g_mutex_lock(&st->lock);
    if (!filelist) {
        LOG_WARN("bridge: file dialog failed: %s", SDL_GetError());
    } else if (!filelist[0]) {
        st->selected = false;
    } else {
        i32 n = 0;
        for (; n < UI_FILE_DIALOG_MAX_PATHS && filelist[n]; n++)
            snprintf(st->paths[n], sizeof(st->paths[n]), "%s", filelist[n]);
        st->path_count = n;
        st->selected = n > 0;
        st->selected_filter = filter;
    }
    st->done = true;
    mew4g_cond_signal(&st->cond);
    mew4g_mutex_unlock(&st->lock);
    ui_file_dialog_release(st);
#ifdef MEW4G_STATIC_MUSL
    mew4g_host_thread_leave();
    mew4g_host_thread_release();
#endif
}

struct UiFileDialogLaunch {
    const UiFileDialogRequest* request;
    UiFileDialogState* state;
    bool ran;
};

// The guest is blocked until the callback runs; never leave it waiting when
// the dialog cannot be started at all.
static void ui_file_dialog_fail(UiFileDialogState* st, const char* why) {
    LOG_WARN("bridge: file dialog not shown: %s",
             why && why[0] ? why : "unknown error");
    mew4g_mutex_lock(&st->lock);
    st->done = true;
    st->selected = false;
    mew4g_cond_signal(&st->cond);
    mew4g_mutex_unlock(&st->lock);
    ui_file_dialog_release(st);
}

static void* ui_file_dialog_main(void* p) {
    ui_bridge_assert_main_thread("ui_bridge_file_dialog");
    UiFileDialogLaunch* launch = (UiFileDialogLaunch*)p;
    launch->ran = true;
    UiFileDialogState* st = launch->state;
    const UiFileDialogRequest* r = launch->request;
    if (!ui_bridge_ensure_sdl()) {
        ui_file_dialog_fail(st, "SDL is not initialized");
        return nullptr;
    }
    SDL_PropertiesID props = SDL_CreateProperties();
    if (!props) {
        ui_file_dialog_fail(st, SDL_GetError());
        return nullptr;
    }
    if (r->title && r->title[0])
        SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, r->title);
    if (r->default_location && r->default_location[0])
        SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_LOCATION_STRING,
                              r->default_location);
    if (!r->folder && st->filter_count > 0) {
        SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER,
                               st->filters);
        SDL_SetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER,
                              st->filter_count);
    }
    if (r->sdl_window)
        SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER,
                               r->sdl_window);
    if (r->allow_many)
        SDL_SetBooleanProperty(props, SDL_PROP_FILE_DIALOG_MANY_BOOLEAN, true);
    SDL_FileDialogType type = r->folder
                                  ? SDL_FILEDIALOG_OPENFOLDER
                                  : (r->save ? SDL_FILEDIALOG_SAVEFILE
                                             : SDL_FILEDIALOG_OPENFILE);
    SDL_ShowFileDialogWithProperties(type, ui_file_dialog_callback, st, props);
    SDL_DestroyProperties(props);
    return (void*)1;
}

i32 ui_bridge_file_dialog(const UiFileDialogRequest* request,
                          char paths[][UI_FILE_DIALOG_PATH], i32 max_paths,
                          i32* out_filter) {
    if (!request || !paths || max_paths <= 0)
        return 0;
    if (out_filter)
        *out_filter = -1;
    // The dialog result arrives through the main thread's event pump, so the
    // caller must be a guest thread; blocking the main thread here would
    // deadlock.
    if (ui_bridge_is_main_thread()) {
        LOG_WARN("bridge: file dialog requested on the main thread");
        return 0;
    }

    UiFileDialogState* st = (UiFileDialogState*)calloc(1, sizeof(*st));
    if (!st)
        return 0;
    mew4g_mutex_init(&st->lock, 0);
    mew4g_cond_init(&st->cond);
    st->refs = 2; // one for this caller, one for the callback/fail path
    st->selected_filter = -1;
    i32 count = request->filter_count;
    if (count < 0)
        count = 0;
    if (count > (i32)ARRAY_SIZE(st->filters))
        count = (i32)ARRAY_SIZE(st->filters);
    for (i32 i = 0; i < count; i++) {
        const char* name = request->filter_names ? request->filter_names[i] : nullptr;
        const char* pattern = request->filter_patterns ? request->filter_patterns[i] : nullptr;
        snprintf(st->filter_names[i], sizeof(st->filter_names[i]), "%s",
                 name && name[0] ? name : "Files");
        snprintf(st->filter_patterns[i], sizeof(st->filter_patterns[i]), "%s",
                 pattern && pattern[0] ? pattern : "*");
        st->filters[i].name = st->filter_names[i];
        st->filters[i].pattern = st->filter_patterns[i];
    }
    st->filter_count = count;

    UiFileDialogLaunch launch = {request, st, false};
    ui_bridge_call(ui_file_dialog_main, &launch);
    if (!launch.ran)
        ui_file_dialog_fail(st, "UI bridge unavailable");

    mew4g_mutex_lock(&st->lock);
    while (!st->done) {
        if (guest_thread_process_exited()) {
            st->done = true;
            st->selected = false;
            break;
        }
        mew4g_cond_timedwait_ms(&st->cond, &st->lock, 50);
    }
    i32 selected = st->selected ? st->path_count : 0;
    if (selected > max_paths)
        selected = max_paths;
    for (i32 i = 0; i < selected; i++)
        snprintf(paths[i], UI_FILE_DIALOG_PATH, "%s", st->paths[i]);
    if (out_filter)
        *out_filter = st->selected_filter;
    mew4g_mutex_unlock(&st->lock);
    ui_file_dialog_release(st);
    return selected;
}

// SDL can deliver a configure that an older request produced after a newer
// one was already submitted. Forward only the geometry SDL currently reports;
// a superseded event would otherwise overwrite the guest's newer client size
// or position. SDL records a size/position request immediately (the window
// system applies it later), so this comparison also covers a request whose
// configure has not arrived yet, without swallowing real user resizes.
static bool ui_bridge_window_event(SDL_Event* event) {
    if (event->type != SDL_EVENT_WINDOW_RESIZED &&
        event->type != SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED &&
        event->type != SDL_EVENT_WINDOW_MOVED &&
        event->type != SDL_EVENT_WINDOW_ENTER_FULLSCREEN &&
        event->type != SDL_EVENT_WINDOW_LEAVE_FULLSCREEN)
        return true;
    SDL_Window* win = SDL_GetWindowFromID(event->window.windowID);
    UiWindowState* st = window_state(win, false);
    if (!st)
        return true;
    if (event->type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN) {
        st->fullscreen_confirmed = true;
        st->fullscreen_retries = 0;
        st->sync_pending = false;
        return true;
    }
    if (event->type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN) {
        st->sync_pending = false;
        // On asynchronous compositors (Wayland), a stale LEAVE_FULLSCREEN
        // from an earlier exit can arrive after the guest already requested
        // fullscreen again. Only clear fullscreen_requested when leaving a
        // confirmed fullscreen state (e.g. compositor shortcut) or when the
        // guest itself asked to leave. Cap retries so a WM that actively
        // rejects fullscreen cannot cause an infinite loop.
        if (st->fullscreen_requested && !st->fullscreen_confirmed) {
            if (st->fullscreen_retries < 2) {
                st->fullscreen_retries++;
                window_apply_fullscreen(st);
                return false;
            }
            LOG_WARN("bridge: compositor rejected fullscreen after %u retries; staying windowed",
                     (u32)st->fullscreen_retries);
        }
        st->fullscreen_confirmed = false;
        st->fullscreen_requested = false;
        st->fullscreen_retries = 0;
        window_reconcile_windowed(st);
        return true;
    }
    if (event->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
        st->sync_pending = false;
        return true;
    }
    // While fullscreen the window system owns the window geometry; user32
    // keeps the guest's logical client size for the mode.
    if (window_is_fullscreen(st))
        return false;
    bool size = event->type == SDL_EVENT_WINDOW_RESIZED;
    if (size)
        st->sync_pending = false;
    int x = 0, y = 0;
    bool ok = size ? SDL_GetWindowSize(win, &x, &y) : SDL_GetWindowPosition(win, &x, &y);
    if (ok && (x != event->window.data1 || y != event->window.data2))
        return false;
    if (size) {
        // SDL_EVENT_WINDOW_RESIZED carries logical window points; guest
        // Win32 client dimensions are in physical pixels.
        int pw = 0, ph = 0;
        if (SDL_GetWindowSizeInPixels(win, &pw, &ph) && pw > 0 && ph > 0) {
            event->window.data1 = pw;
            event->window.data2 = ph;
        } else {
            float density = window_pixel_density(win);
            event->window.data1 = pts_to_px(event->window.data1, density);
            event->window.data2 = pts_to_px(event->window.data2, density);
        }
    } else if (g_primary_override) {
        event->window.data1 -= g_primary_x;
        event->window.data2 -= g_primary_y;
    }
    return true;
}

static void ui_bridge_dispatch_event(SDL_Event* event) {
    if (event->type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED ||
        event->type == SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED ||
        event->type == SDL_EVENT_DISPLAY_CONTENT_SCALE_CHANGED ||
        event->type == SDL_EVENT_DISPLAY_ADDED ||
        event->type == SDL_EVENT_DISPLAY_REMOVED ||
        event->type == SDL_EVENT_DISPLAY_MOVED) {
        refresh_primary_display_metrics();
    }
    gamepad_on_sdl_event(event);
    bool forward = ui_bridge_window_event(event);
    if (g_event_handler && forward)
        g_event_handler(event);
}

void ui_bridge_wake(void) {
    mew4g_mutex_lock(&g_queue_lock);
    mew4g_cond_broadcast(&g_queue_cond);
    mew4g_mutex_unlock(&g_queue_lock);

    mew4g_mutex_lock(&g_sdl_wake_lock);
    if (__atomic_load_n(&g_sdl, __ATOMIC_ACQUIRE) && g_wake_event_type) {
        SDL_Event event = {};
        event.type = g_wake_event_type;
        SDL_PushEvent(&event);
    }
    mew4g_mutex_unlock(&g_sdl_wake_lock);
}

void ui_bridge_wait(int timeout_ms) {
    ui_bridge_assert_main_thread("ui_bridge_wait");
    if (timeout_ms < 0)
        timeout_ms = 0;

    mew4g_mutex_lock(&g_queue_lock);
    bool queued = g_count != 0;
    mew4g_mutex_unlock(&g_queue_lock);
    if (queued)
        return;

    if (__atomic_load_n(&g_sdl, __ATOMIC_ACQUIRE) && g_wake_event_type) {
        SDL_Event event;
        if (SDL_WaitEventTimeout(&event, timeout_ms)) {
            if (event.type != g_wake_event_type) {
                // SDL_WaitEventTimeout consumes this event; without the same
                // gamepad pre-pass ui_bridge_pump() does, gamepad/joystick
                // hotplug arriving while we sleep is silently lost.
                ui_bridge_dispatch_event(&event);
            }
        }
        return;
    }

    mew4g_mutex_lock(&g_queue_lock);
    if (!g_count)
        mew4g_cond_timedwait_ms(&g_queue_cond, &g_queue_lock, (u32)timeout_ms);
    mew4g_mutex_unlock(&g_queue_lock);
}

static void ui_bridge_poll_sdl_events(void) {
    if (!__atomic_load_n(&g_sdl, __ATOMIC_ACQUIRE))
        return;
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (g_wake_event_type && ev.type == g_wake_event_type)
            continue;
        ui_bridge_dispatch_event(&ev);
    }
}

void ui_bridge_pump(void) {
    if (!__atomic_load_n(&g_init, __ATOMIC_ACQUIRE))
        return;
    ui_bridge_assert_main_thread("ui_bridge_pump");

    // Pump SDL events first so window visibility/occlusion/focus flags are up
    // to date before queued presents run, and bound the call drain so steady
    // guest traffic cannot starve compositor event delivery.
    ui_bridge_poll_sdl_events();
    mew4g_mutex_lock(&g_queue_lock);
    u32 budget = g_count;
    mew4g_mutex_unlock(&g_queue_lock);

    while (budget--) {
        UiCall* call = nullptr;
        mew4g_mutex_lock(&g_queue_lock);
        if (g_count) {
            call = g_queue[g_head];
            g_head = (g_head + 1) % kQueueCap;
            g_count--;
            mew4g_cond_broadcast(&g_queue_cond);
        }
        mew4g_mutex_unlock(&g_queue_lock);
        if (!call)
            break;
        run_one(call);
    }

    ui_bridge_poll_sdl_events();
}

void ui_bridge_begin_shutdown(void) {
    if (!__atomic_load_n(&g_init, __ATOMIC_ACQUIRE))
        return;
    ui_bridge_assert_main_thread("ui_bridge_begin_shutdown");
    // Reject new calls before draining. Wake threads waiting for queue space;
    // queued calls are cancelled while their stack frames are still live so
    // guest_thread_join() cannot deadlock on a thread blocked in ui_bridge_call().
    mew4g_mutex_lock(&g_queue_lock);
    g_accepting = false;
    mew4g_cond_broadcast(&g_queue_cond);
    mew4g_mutex_unlock(&g_queue_lock);
    for (;;) {
        UiCall* call = nullptr;
        mew4g_mutex_lock(&g_queue_lock);
        if (g_count) {
            call = g_queue[g_head];
            g_head = (g_head + 1) % kQueueCap;
            g_count--;
        }
        mew4g_mutex_unlock(&g_queue_lock);
        if (!call)
            break;
        mew4g_mutex_lock(&call->lock);
        call->result = nullptr;
        call->done = true;
        mew4g_cond_signal(&call->cond);
        mew4g_mutex_unlock(&call->lock);
    }
}

void ui_bridge_shutdown(void) {
    if (__atomic_load_n(&g_init, __ATOMIC_ACQUIRE))
        ui_bridge_assert_main_thread("ui_bridge_shutdown");
    ui_bridge_begin_shutdown();
    mew4g_mutex_lock(&g_sdl_wake_lock);
    bool had_sdl = __atomic_load_n(&g_sdl, __ATOMIC_ACQUIRE);
    __atomic_store_n(&g_sdl, false, __ATOMIC_RELEASE);
    g_wake_event_type = 0;
    mew4g_mutex_unlock(&g_sdl_wake_lock);
    if (had_sdl) {
        for (UiGlDrawableSlot& slot : g_gl_drawable_slots) {
            if (slot.window)
                SDL_DestroyWindow(slot.window);
            slot.window = nullptr;
            slot.used = 0;
        }
        while (g_window_states) {
            UiWindowState* st = g_window_states;
            g_window_states = st->next;
            if (st->texture)
                SDL_DestroyTexture(st->texture);
            if (st->renderer)
                SDL_DestroyRenderer(st->renderer);
            if (st->window)
                SDL_DestroyWindow(st->window);
            free(st);
        }
        SDL_Quit();
    }
    __atomic_store_n(&g_init, false, __ATOMIC_RELEASE);
    LOG_DEBUG("bridge: shut down");
}

bool ui_bridge_load_image_argb(const char* host_path, u32** pixels_out,
                               u32* width_out, u32* height_out) {
    if (!host_path || !pixels_out || !width_out || !height_out)
        return false;
    *pixels_out = nullptr;
    *width_out = 0;
    *height_out = 0;
    SDL_Surface* src = SDL_LoadPNG(host_path);
    if (!src)
        src = SDL_LoadBMP(host_path);
    if (!src)
        return false;
    SDL_Surface* argb = SDL_ConvertSurface(src, SDL_PIXELFORMAT_ARGB8888);
    SDL_DestroySurface(src);
    if (!argb || argb->w <= 0 || argb->h <= 0) {
        if (argb)
            SDL_DestroySurface(argb);
        return false;
    }
    u32 w = (u32)argb->w;
    u32 h = (u32)argb->h;
    u32* pixels = (u32*)malloc((usize)w * (usize)h * sizeof(u32));
    if (!pixels) {
        SDL_DestroySurface(argb);
        return false;
    }
    const u8* rows = (const u8*)argb->pixels;
    for (u32 y = 0; y < h; y++)
        memcpy(pixels + (usize)y * w, rows + (usize)y * (usize)argb->pitch,
               (usize)w * sizeof(u32));
    SDL_DestroySurface(argb);
    *pixels_out = pixels;
    *width_out = w;
    *height_out = h;
    return true;
}

bool ui_bridge_save_image_argb(const char* host_path, const u32* pixels,
                               u32 width, u32 height, bool png) {
    if (!host_path || !pixels || !width || !height ||
        width > 0x7FFFFFFFu || height > 0x7FFFFFFFu)
        return false;
    SDL_Surface* surface =
        SDL_CreateSurface((int)width, (int)height, SDL_PIXELFORMAT_ARGB8888);
    if (!surface)
        return false;
    const u8* src = (const u8*)pixels;
    u8* dst = (u8*)surface->pixels;
    usize row_bytes = (usize)width * sizeof(u32);
    for (u32 y = 0; y < height; y++)
        memcpy(dst + (usize)y * (usize)surface->pitch, src + (usize)y * row_bytes,
               row_bytes);
    bool ok = png ? SDL_SavePNG(surface, host_path)
                  : SDL_SaveBMP(surface, host_path);
    SDL_DestroySurface(surface);
    return ok;
}
