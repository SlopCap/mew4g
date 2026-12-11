#pragma once

#include "core/common.h"

bool ui_bridge_init(void);
bool ui_bridge_is_main_thread(void);
void ui_bridge_assert_main_thread(const char* what);
// Stop accepting new cross-thread calls and unblock any already queued. Call
// on the main thread before joining guest threads so teardown cannot deadlock.
void ui_bridge_begin_shutdown(void);
void ui_bridge_shutdown(void);
void ui_bridge_pump(void);

// Block the SDL/main thread until a queued UI call arrives, an SDL event
// arrives, or timeout_ms expires. Used by the main loop instead of sleeping.
void ui_bridge_wait(int timeout_ms);

// Wake a main thread blocked in ui_bridge_wait() (safe from guest threads).
void ui_bridge_wake(void);

// Runs fn(arg) on the SDL/main thread and returns its result. Must be called
// from a guest thread. Calls from the main thread execute directly.
void* ui_bridge_call(void* (*fn)(void*), void* arg);

void ui_bridge_set_event_handler(void (*handler)(void* sdl_event));
bool ui_bridge_sdl_ready(void);
bool ui_bridge_ensure_sdl(void);
i32 ui_bridge_display_width(void);
i32 ui_bridge_display_height(void);
// Advertised fullscreen display modes: the modes SDL reports, merged with the
// feasible-resolution list from config.h when MEW4G_FEASIBLE_RESOLUTIONS is set
// (duplicate sizes collapse into one entry, largest area first). Fallback
// entries only appear when they fit within the current display. Index 0 is not
// guaranteed to be the current mode; use the width/height helpers for that.
i32 ui_bridge_display_mode_count(void);
bool ui_bridge_display_mode(i32 index, i32* width, i32* height, i32* refresh, i32* bpp);

// Window/message-box primitives. These marshal to the SDL/main thread and
// self-check affinity, so callers never touch SDL windowing APIs directly.
void* ui_bridge_create_window(const char* title, i32 x, i32 y, i32 w, i32 h,
                              bool show);
// Window that is painted with plain GDI (no Vulkan/OpenGL surface).
void* ui_bridge_create_software_window(const char* title, i32 x, i32 y, i32 w, i32 h,
                                       bool show, bool borderless);
// Hidden OpenGL window used as a private drawable for a WGL context. Every
// WGL context renders into its own drawable, so a window surface is only ever
// current on one thread (required by EGL, harmless under GLX).
void* ui_bridge_create_gl_drawable(i32 w, i32 h);
// Pooled hidden drawables (MEW4G_WGL_POOLED_DRAWABLES). A drawable has
// MEW4G_WGL_POOL_SEATS seats; acquire returns one with a free seat and creates
// a new hidden window on the main thread when every seat is taken. Release
// frees the seat but keeps the window for reuse. Both marshal to the main
// thread and are only used by the WGL drawable pool.
void* ui_bridge_acquire_gl_drawable(i32 w, i32 h);
void ui_bridge_release_gl_drawable(void* sdl_window);
// Grow a window to at least w x h pixels without ever shrinking it.
void ui_bridge_grow_window(void* sdl_window, i32 w, i32 h);
// Main-thread-only liveness check for an SDL_Window* passed from a guest
// thread that may have raced with DestroyWindow.
bool ui_bridge_window_alive(void* sdl_window);
// Main-thread-only check: true when the window is alive and can be swapped
// without blocking on an occluded/minimized/hidden compositor surface.
bool ui_bridge_window_presentable(void* sdl_window);
// Window geometry queries, marshalled to the main thread.
void ui_bridge_window_pixel_size(void* sdl_window, i32* w, i32* h);
bool ui_bridge_window_is_fullscreen(void* sdl_window);
// Blit an ARGB8888 pixel buffer into a software window.
bool ui_bridge_present_pixels(void* sdl_window, const void* pixels, i32 w, i32 h);
void ui_bridge_destroy_window(void* sdl_window);
void ui_bridge_set_window_position(void* sdl_window, i32 x, i32 y);
void ui_bridge_set_window_size(void* sdl_window, i32 w, i32 h);
// Mirror a Win32 window style: WS_POPUP without caption/thick frame is
// borderless and non-resizable; WS_THICKFRAME is resizable.
void ui_bridge_set_window_border(void* sdl_window, bool bordered, bool resizable);
// Fullscreen for the guest's swap chain. This always uses desktop fullscreen:
// the monitor keeps its current mode and the window covers it. width/height
// are the guest's logical render size, which the GL present path scales from.
bool ui_bridge_set_window_fullscreen(void* sdl_window, bool fullscreen,
                                     i32 width, i32 height, i32 refresh);
// Reveal a window that is about to own a 3D swap chain. Wayland needs the
// surface role (xdg_surface) before the first buffer is committed; deferring
// the reveal to the first present is too late for Vulkan, where the WSI
// commits during vkQueuePresentKHR. Software windows keep the deferred show.
void ui_bridge_reveal_swapchain_window(void* sdl_window);
void ui_bridge_set_window_title(void* sdl_window, const char* title);
u32 ui_bridge_window_id(void* sdl_window);
bool ui_bridge_show_window(void* sdl_window, bool visible);
// Called after a D3D present so a window created hidden becomes visible with
// its first real frame instead of an empty one.
bool ui_bridge_present_window(void* sdl_window);
// Ask the window manager for input focus (used by SetForegroundWindow and
// SetActiveWindow). Ignored while the window is still hidden.
void ui_bridge_focus_window(void* sdl_window);
i32 ui_bridge_message_box(u32 type, const char* caption, const char* text);

// Native file dialog. Marshals the dialog to the SDL/main thread and blocks
// the calling (guest) thread until the user accepts or cancels. Paths are
// host paths. Returns true and writes the chosen path to out when a file was
// selected; out_filter receives the selected filter index (-1 if unknown).
struct UiFileDialogRequest {
    bool save;       // save dialog; ignored when folder is set
    bool folder;     // folder picker instead of a file picker
    bool allow_many; // let the user select several files (open dialog only)
    void* sdl_window;
    const char* title;
    const char* default_location;
    const char* const* filter_names;
    const char* const* filter_patterns;
    i32 filter_count;
};

// Runs one dialog and returns the number of selected paths (0 = cancel or
// error). Each path is written NUL-terminated into paths[i] (capacity
// UI_FILE_DIALOG_PATH). out_filter receives the selected filter index
// (-1 if unknown).
constexpr usize UI_FILE_DIALOG_PATH = 1024;
constexpr i32 UI_FILE_DIALOG_MAX_PATHS = 64;
i32 ui_bridge_file_dialog(const UiFileDialogRequest* request,
                          char paths[][UI_FILE_DIALOG_PATH], i32 max_paths,
                          i32* out_filter);

// Cursor visibility and relative-mouse capture. Games that draw their own
// cursor disable the system cursor, and mouselook needs SDL's relative mode
// (which also grabs and hides the pointer). Both marshal to the main thread.
bool ui_bridge_set_cursor_visible(bool visible);
// Create, select and destroy monochrome SDL cursors on the UI thread.
void* ui_bridge_create_cursor(const u8* data, const u8* mask, i32 w, i32 h,
                              i32 hot_x, i32 hot_y);
void* ui_bridge_create_color_cursor(const u32* pixels, i32 w, i32 h, i32 pitch,
                                    i32 hot_x, i32 hot_y);
void ui_bridge_select_cursor(void* cursor);
void ui_bridge_destroy_cursor(void* cursor);
bool ui_bridge_set_relative_mouse(void* sdl_window, bool relative);
// Enable SDL text input for a window; the guest's WM_CHAR text comes from
// SDL_EVENT_TEXT_INPUT, which SDL3 does not send unless the window asks.
bool ui_bridge_start_text_input(void* sdl_window);
// Guest SetCursorPos/mouse_event: move the real pointer to a window-relative
// point so the next SDL motion event does not snap the guest cursor back.
void ui_bridge_warp_mouse(void* sdl_window, i32 x, i32 y);
// Host pointer position in the same window-relative space as SDL motion
// events. Used to re-derive the guest cursor when the client size changes
// under a stationary pointer. Returns false if the position is unavailable.
bool ui_bridge_mouse_position(void* sdl_window, float* x, float* y);
// Guest ClipCursor: confine the pointer to a window-relative rect. active=false
// clears any previous barrier.
void ui_bridge_set_mouse_rect(void* sdl_window, i32 left, i32 top,
                              i32 right, i32 bottom, bool active);
// Decode a host PNG or BMP image into a malloc'd ARGB8888 pixel buffer.
bool ui_bridge_load_image_argb(const char* host_path, u32** pixels_out,
                               u32* width_out, u32* height_out);
// Encode a tightly packed ARGB8888 pixel buffer into a host PNG or BMP file.
bool ui_bridge_save_image_argb(const char* host_path, const u32* pixels,
                               u32 width, u32 height, bool png);
