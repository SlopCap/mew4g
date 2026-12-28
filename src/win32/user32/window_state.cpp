#include "internal.h"

#include "config.h"
#include "win32/user32.h"
#include "win32/crt_extras.h"
#include "win32/dinput8.h"
#include "win32/sockets.h"
#include "win32/win32.h"
#include "bridge/gfx_backend.h"
#include "bridge/ui_bridge.h"
#include "core/fp_state.h"
#include "core/frame_limit.h"
#include "core/guest_thread.h"
#include "core/handles.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/teb.h"
#include "core/unicode.h"
#include "core/time.h"
#include "core/wait_wake.h"
#include "module/module.h"
#include "pe/resource.h"
#include "win32/gdi/gdi.h"
#include "win32/thread.h"

#include <SDL3/SDL.h>
#include <pthread.h>
#include <strings.h>
#include <ctype.h>
#include <time.h>
#include <wctype.h>
#include "core/sync.h"



WindowClass g_classes[128];
mew4g_mutex_t g_classes_lock = MEW4G_MUTEX_INITIALIZER;
Window* g_windows[128];
u32 g_window_count = 0;
mew4g_mutex_t g_window_lock = MEW4G_MUTEX_INITIALIZER;
mew4g_mutex_t g_input_lock = MEW4G_MUTEX_INITIALIZER;

// WineD3D switches a swap chain to fullscreen by turning the window into a
// borderless popup and then changing the display mode. Mirror both onto the
// SDL window: the style decides borders/resizability when windowed, and an
// active CDS_FULLSCREEN mode (see ChangeDisplaySettingsEx) makes it desktop
// fullscreen. The requested mode is kept only as the logical render size for
// the GL present path.

GuestDisplayMode g_display_mode;

GuestDisplayMode display_mode_snapshot(void) {
    mew4g_mutex_lock(&g_window_lock);
    GuestDisplayMode dm = g_display_mode;
    mew4g_mutex_unlock(&g_window_lock);
    return dm;
}

// Chrome Engine applies a video-mode change by quitting: the video options
// screen marks a changed width/height as "restart required" and the deferred
// apply calls IGame::ExitGame, which posts WM_CLOSE to the game window so the
// launcher can start the game again in the new mode. Nothing in the game can
// relaunch itself (no CreateProcess/WinExec/ShellExecute anywhere), and here
// the mode is applied live by set_display_mode, so the restart is both
// unnecessary and fatal to the session. Remember when the guest last changed
// the display mode so PostMessageA can drop that particular WM_CLOSE.
u64 g_display_mode_changed_ns = 0;

// Keep the virtual non-client area consistent with AdjustWindowRect. SDL
// sizes its client area, whereas Win32 CreateWindowEx and SetWindowPos take
// the outer window size.
RECT window_frame(u32 style) {
    if (!(style & (WS_CAPTION_ | WS_THICKFRAME_)))
        return {0, 0, 0, 0};
    return {8, 23, 8, 8};
}

bool window_fullscreen_active(const Window* w) {
    return __atomic_load_n(&g_display_mode.active, __ATOMIC_ACQUIRE) ||
           (w && (w->guest_fullscreen || w->fullscreen_sized));
}

RECT window_frame(const Window* w) {
    return w->parent || window_fullscreen_active(w)
               ? RECT{0, 0, 0, 0} : window_frame(w->style);
}

i32 client_x(const Window* w) { return w->x + window_frame(w).left; }
i32 client_y(const Window* w) { return w->y + window_frame(w).top; }

i32 client_extent(i32 outer, i32 first, i32 last) {
    return outer > first + last ? outer - first - last : 1;
}

bool user32_active_display_mode(i32* w, i32* h) {
    GuestDisplayMode dm = display_mode_snapshot();
    if (!dm.active)
        return false;
    if (w)
        *w = dm.w;
    if (h)
        *h = dm.h;
    return dm.w > 0 && dm.h > 0;
}

static bool style_borderless(u32 style) {
    return (style & WS_POPUP_) && !(style & (WS_CAPTION_ | WS_THICKFRAME_));
}

// While a display mode is active SDL owns the window geometry and decorations.
void window_sync_border(void* sdl, u32 style) {
    if (!sdl || g_display_mode.active)
        return;
    bool borderless = style_borderless(style);
    ui_bridge_set_window_border(sdl, !borderless,
                                !borderless && (style & WS_THICKFRAME_));
}

static void window_sync_sdl(void* sdl, u32 style) {
    if (!sdl)
        return;
    if (g_display_mode.active)
        ui_bridge_set_window_fullscreen(sdl, true, g_display_mode.w,
                                        g_display_mode.h, g_display_mode.refresh);
    else
        window_sync_border(sdl, style);
}

void apply_cursor_clip(Window* w);
void release_cursor_clip(Window* w);

// WineD3D can skip ChangeDisplaySettings when the requested mode is already
// current. Its fullscreen setup instead issues a frame-changing, topmost
// SetWindowPos; its restore issues a frame change without moving or sizing.
// Track those calls from WineD3D itself, not the style or dimensions: both
// decorated and borderless windows can legitimately be windowed at any size.
void window_set_wined3d_fullscreen(Window* w, bool fullscreen) {
    if (!w || !w->sdl || w->software || w->parent || !gfx_backend_is_opengl())
        return;
    bool was_fullscreen = w->guest_fullscreen;
    w->guest_fullscreen = fullscreen;
    // The barrier only made sense over the fullscreen presented image. Leaving
    // fullscreen without a display mode to hand the window back to must not
    // leave that rect active: drop it and let the windowed state re-derive.
    if (was_fullscreen && !fullscreen && !g_display_mode.active)
        release_cursor_clip(w);
    if (!g_display_mode.active) {
        ui_bridge_set_window_fullscreen(w->sdl, fullscreen, w->w, w->h, 0);
        if (!fullscreen)
            window_sync_border(w->sdl, w->style);
    }
}

// A display mode owns fullscreen while active; otherwise WineD3D's explicit
// window setup owns it.
void window_sync_window(Window* w) {
    if (!w || !w->sdl)
        return;
    if (g_display_mode.active) {
        window_sync_sdl(w->sdl, w->style);
        return;
    }
    window_sync_border(w->sdl, w->style);
    if (w->guest_fullscreen)
        ui_bridge_set_window_fullscreen(w->sdl, true, w->w, w->h, 0);
}

// Desktop fullscreen maps the guest's display mode onto a monitor-sized SDL
// window, so SDL owns the window geometry. The guest client is a different
// thing: WineD3D derives both its back buffer and its present rectangle from
// GetClientRect, so the client has to describe the area the frame is rendered
// into, which for a fullscreen window is the display mode size. Keeping the
// pre-fullscreen size here made the GL present path scale a frame whose aspect
// ratio never changed - a game started at 4:3 stayed pillarboxed after
// switching to the monitor's native mode, because resizes are ignored while a
// mode is active.
void apply_display_mode_client_size(bool active, i32 mode_w, i32 mode_h) {
    u32 purge[128];
    u32 purge_n = 0;
    mew4g_mutex_lock(&g_window_lock);
    for (u32 i = 0; i < g_window_count; i++) {
        Window* win = g_windows[i];
        // GDI windows and child controls have no swap chain.
        if (!win || !win->sdl || win->software)
            continue;
        if (active) {
            if (!win->fullscreen_sized) {
                win->windowed_w = win->w;
                win->windowed_h = win->h;
                win->fullscreen_sized = true;
            }
            win->w = mode_w;
            win->h = mode_h;
            if (purge_n < ARRAY_SIZE(purge))
                purge[purge_n++] = win->handle;
        } else if (win->fullscreen_sized) {
            win->w = win->windowed_w;
            win->h = win->windowed_h;
            win->fullscreen_sized = false;
        }
    }
    mew4g_mutex_unlock(&g_window_lock);
    for (u32 i = 0; i < purge_n; i++)
        purge_queued_messages(purge[i], WM_SIZE);
}

Window* game_window(void);

// Snapshot the window list: the SDL calls below block on the main thread and
// must not be made while holding g_window_lock.
void sync_all_windows(void) {
    Window* wins[128];
    u32 n = 0;
    mew4g_mutex_lock(&g_window_lock);
    for (u32 i = 0; i < g_window_count && n < ARRAY_SIZE(g_windows); i++) {
        if (!g_windows[i])
            continue;
        wins[n++] = g_windows[i];
    }
    mew4g_mutex_unlock(&g_window_lock);
    for (u32 i = 0; i < n; i++)
        window_sync_window(wins[i]);
    // Fullscreen changed under the pointer: re-derive the barrier from the new
    // presentation rect (a display-mode switch does not necessarily resize the
    // SDL window).
    apply_cursor_clip(game_window());
}

// Leaving a display mode must drop SDL fullscreen before reapplying the
// windowed decorations.
void disable_fullscreen_all(void) {
    void* sdl[128];
    u32 n = 0;
    mew4g_mutex_lock(&g_window_lock);
    for (u32 i = 0; i < g_window_count && n < ARRAY_SIZE(g_windows); i++) {
        if (g_windows[i])
            sdl[n++] = g_windows[i]->sdl;
    }
    mew4g_mutex_unlock(&g_window_lock);
    for (u32 i = 0; i < n; i++)
        ui_bridge_set_window_fullscreen(sdl[i], false, 0, 0, 0);
}

// Windows queues posted messages to the thread that owns the target window
// (or to the posting thread for thread messages/PostQuitMessage). Keeping the
// owner with each entry matters: with one global queue the game's input
// thread could steal another window's WM_DESTROY, dispatch it on the wrong
// thread and leave the splash-screen thread blocked forever in GetMessage.

MsgQueue g_msgs = {};
Window* window_from_handle(u32 hwnd);

SentMessage* g_sent_messages;
// True while this thread is running a window procedure for a message another
// thread delivered with SendMessage.
thread_local u32 g_in_send_message = 0;

void dispatch_sent_messages(void) {
    u32 self = guest_thread_current_id();
    for (;;) {
        mew4g_mutex_lock(&g_msgs.lock);
        SentMessage** link = &g_sent_messages;
        while (*link && (*link)->target_thread != self) link = &(*link)->next;
        SentMessage* sent = *link;
        if (sent) {
            *link = sent->next;
            sent->next = nullptr;
            sent->in_queue = false;
        }
        mew4g_mutex_unlock(&g_msgs.lock);
        if (!sent) return;
        Window* w = window_from_handle(sent->hwnd);
        u32 result = 0;
        if (w && w->wndproc) {
            typedef u32(MEW4GAPI *WndProc)(u32, u32, u32, u32);
            GuestCallFp fp;
            g_in_send_message++;
            result = ((WndProc)(uptr)w->wndproc)(sent->hwnd, sent->message, sent->wp, sent->lp);
            g_in_send_message--;
        }
        mew4g_mutex_lock(&g_msgs.lock);
        sent->result = result;
        sent->done = true;
        bool should_free = sent->abandoned;
        mew4g_cond_broadcast(&g_msgs.cond);
        mew4g_mutex_unlock(&g_msgs.lock);
        if (should_free)
            free(sent);
    }
}
// Tick of the SDL event currently being handled on this thread. Messages
// posted from a handler are stamped with it so MSG.time reports when the input
// happened, not when the host thread queued it. Zero outside the handler, so
// guest PostMessage calls keep the plain post time.
thread_local u32 g_event_message_time = 0;
// Physical keyboard state, tracked asynchronously from SDL (the same place
// DirectInput and raw input see the transition). GetAsyncKeyState reads it, so
// a guest that polls without ever pumping its message queue still sees keys.
u8 g_key_down[256] = {};
// Queue state: what GetKeyState/GetKeyboardState report for the key messages
// this process has retrieved from the message queue. Windows updates its key
// state table when a thread takes a key message out of the queue, not when it
// dispatches it, so a peek-then-poll loop sees the transition before the
// window procedure runs. Windows keeps the table per thread; the queue here is
// shared, so this one is process-wide, and focus loss clears it outright
// (release_posted_keys) rather than relying on the posted key-ups being read.
u8 g_key_queue[256] = {};
// State as of the key messages already posted (repeat/stray checks).
u8 g_key_posted[256] = {};
// Same, per physical key. VK_SHIFT/CONTROL/MENU are shared by both sides, so
// a virtual-key check cannot tell LShift and RShift apart when both are held.
u8 g_dik_posted[256] = {};
u8 g_key_pressed[256] = {};
u8 g_key_toggle[256] = {};

// Keyboard hooks. The guest only needs to install and receive low-level or
// thread keyboard events; the hook handles are opaque values, so a small
// fixed table is enough and keeps them out of the general handle table.
KeyboardHook g_keyboard_hooks[16];


mew4g_mutex_t g_key_hook_lock = MEW4G_MUTEX_INITIALIZER;

// Returns nonzero when a hook swallowed the key. Windows calls hooks in the
// reverse order of installation; the first nonzero result stops the chain.
static u32 user32_call_keyboard_hook(i32 id, u32 wparam, u32 lparam) {
    u32 current = guest_thread_current_id();
    u32 procs[ARRAY_SIZE(g_keyboard_hooks)];
    u32 count = 0;
    mew4g_mutex_lock(&g_key_hook_lock);
    for (u32 i = ARRAY_SIZE(g_keyboard_hooks); i-- > 0;) {
        KeyboardHook* h = &g_keyboard_hooks[i];
        if (!h->used || h->id != id || !h->proc)
            continue;
        if (h->thread && h->thread != current)
            continue;
        procs[count++] = h->proc;
    }
    mew4g_mutex_unlock(&g_key_hook_lock);
    typedef u32(MEW4GAPI * HookProc)(i32, u32, u32);
    for (u32 i = 0; i < count; i++) {
        GuestCallFp fp;
        u32 r = ((HookProc)(uptr)procs[i])(0 /* HC_ACTION */, wparam, lparam);
        if (r)
            return r;
    }
    return 0;
}

// SDL delivers key transitions on the host UI thread, but a WH_KEYBOARD hook
// belongs to the thread that installed it and Windows calls it there. Queue
// the transition for that thread, which runs it the next time it pumps its
// message queue (pop_message/peek_message). Calling the guest procedure from
// the SDL thread instead skipped every thread-specific hook, so a game whose
// input state lives in its hook saw no keys at all.
PendingKeyHook g_pending_key_hooks[kPendingKeyHookCap];
u32 g_pending_key_hook_head = 0;
u32 g_pending_key_hook_count = 0;

void user32_queue_keyboard_hook(i32 id, u32 wp, u32 lp,
                                       const KBDLLHOOKSTRUCT_* ll,
                                       u32 fallback_thread) {
    // A process-wide hook (dwThreadId 0) runs on whichever thread receives
    // the input; the target window's owner is that thread here.
    mew4g_mutex_lock(&g_key_hook_lock);
    u32 target = 0;
    for (u32 i = 0; i < ARRAY_SIZE(g_keyboard_hooks); i++) {
        KeyboardHook* h = &g_keyboard_hooks[i];
        if (h->used && h->proc && h->id == id) {
            target = h->thread ? h->thread : fallback_thread;
            break;
        }
    }
    if (!target) {
        mew4g_mutex_unlock(&g_key_hook_lock);
        LOG_DEBUG("user32: key vk=%02x wp=%x with no keyboard hook installed",
                  ll ? ll->vkCode : (wp & 0xff), wp);
        return;
    }
    if (g_pending_key_hook_count >= kPendingKeyHookCap) {
        mew4g_mutex_unlock(&g_key_hook_lock);
        return; // the owning thread stopped pumping; don't stall input
    }
    u32 at = (g_pending_key_hook_head + g_pending_key_hook_count) % kPendingKeyHookCap;
    PendingKeyHook* e = &g_pending_key_hooks[at];
    memset(e, 0, sizeof(*e));
    e->id = id;
    e->wp = wp;
    e->lp = lp;
    e->target_thread = target;
    if (ll) {
        e->has_ll = true;
        e->vk = ll->vkCode;
        e->scan = ll->scanCode;
        e->flags = ll->flags;
        e->time = ll->time;
    }
    g_pending_key_hook_count++;
    mew4g_mutex_unlock(&g_key_hook_lock);
    LOG_DEBUG("user32: queued key hook id=%d vk=%02x wp=%x for thread %u", id,
              ll ? ll->vkCode : (wp & 0xff), wp, target);
}

static void user32_drain_keyboard_hooks(void) {
    u32 self = guest_thread_current_id();
    if (!self)
        return;
    PendingKeyHook batch[16];
    for (;;) {
        u32 n = 0, kept = 0;
        mew4g_mutex_lock(&g_key_hook_lock);
        for (u32 i = 0; i < g_pending_key_hook_count; i++) {
            u32 from = (g_pending_key_hook_head + i) % kPendingKeyHookCap;
            PendingKeyHook e = g_pending_key_hooks[from];
            if (e.target_thread == self && n < ARRAY_SIZE(batch)) {
                batch[n++] = e;
                continue;
            }
            u32 to = (g_pending_key_hook_head + kept) % kPendingKeyHookCap;
            g_pending_key_hooks[to] = e;
            kept++;
        }
        g_pending_key_hook_count = kept;
        mew4g_mutex_unlock(&g_key_hook_lock);
        if (!n)
            return;
        LOG_DEBUG("user32: draining %u key hook(s) on thread %u", n, self);
        // The guest procedure runs without the queue lock held: it may call
        // back into user32.
        for (u32 i = 0; i < n; i++) {
            if (batch[i].has_ll) {
                KBDLLHOOKSTRUCT_ ll = {};
                ll.vkCode = batch[i].vk;
                ll.scanCode = batch[i].scan;
                ll.flags = batch[i].flags;
                ll.time = batch[i].time;
                user32_call_keyboard_hook(batch[i].id, batch[i].wp, (u32)(uptr)&ll);
            } else {
                user32_call_keyboard_hook(batch[i].id, batch[i].wp, batch[i].lp);
            }
        }
    }
}

// Discard transitions queued for a thread that will never pump again.
static void discard_pending_key_hooks(u32 thread) {
    if (!thread)
        return;
    mew4g_mutex_lock(&g_key_hook_lock);
    u32 kept = 0;
    for (u32 i = 0; i < g_pending_key_hook_count; i++) {
        u32 from = (g_pending_key_hook_head + i) % kPendingKeyHookCap;
        PendingKeyHook e = g_pending_key_hooks[from];
        if (e.target_thread == thread)
            continue;
        u32 to = (g_pending_key_hook_head + kept) % kPendingKeyHookCap;
        g_pending_key_hooks[to] = e;
        kept++;
    }
    g_pending_key_hook_count = kept;
    mew4g_mutex_unlock(&g_key_hook_lock);
}

// Mouse position in guest *screen* coordinates (Win32 GetCursorPos semantics).
// SDL reports client-relative coordinates; motion handlers add the source
// client origin, and message lParam / ScreenToClient convert back to client.
// Protected by g_input_lock.
i32 g_cursor_x = 0;
i32 g_cursor_y = 0;

void cursor_get_pos(i32* x, i32* y) {
    mew4g_mutex_lock(&g_input_lock);
    if (x) *x = g_cursor_x;
    if (y) *y = g_cursor_y;
    mew4g_mutex_unlock(&g_input_lock);
}

void cursor_set_pos(i32 x, i32 y) {
    mew4g_mutex_lock(&g_input_lock);
    g_cursor_x = x;
    g_cursor_y = y;
    mew4g_mutex_unlock(&g_input_lock);
}

void cursor_add_clamped(i32 dx, i32 dy, i32 min_x, i32 min_y, i32 max_x,
                               i32 max_y, i32* out_x, i32* out_y) {
    mew4g_mutex_lock(&g_input_lock);
    g_cursor_x += dx;
    g_cursor_y += dy;
    if (g_cursor_x < min_x) g_cursor_x = min_x;
    if (g_cursor_y < min_y) g_cursor_y = min_y;
    if (max_x >= min_x && g_cursor_x > max_x) g_cursor_x = max_x;
    if (max_y >= min_y && g_cursor_y > max_y) g_cursor_y = max_y;
    if (out_x) *out_x = g_cursor_x;
    if (out_y) *out_y = g_cursor_y;
    mew4g_mutex_unlock(&g_input_lock);
}
AtomicWindowHandle g_capture_hwnd{0};
AtomicWindowHandle g_focus_hwnd{0};
bool g_focus_lost = false;
// Windows starts with a cursor display count of 0; ShowCursor(TRUE) makes it
// visible, ShowCursor(FALSE) hides it.
i32 g_cursor_show = 0;
thread_local u32 g_last_msg_time = 0;
thread_local u32 g_last_msg_pos = 0;
u32 g_last_input_time = 0;

void record_input_time(u32 tick) {
    __atomic_store_n(&g_last_input_time, tick, __ATOMIC_RELAXED);
}
u8 g_dik_state[256] = {};
u8 g_mouse_buttons[5] = {};
// --- Raw Input (WM_INPUT) ------------------------------------------------
//
// Alan Wake's input system registers the keyboard and mouse with
// RegisterRawInputDevices and reads everything from WM_INPUT; without it the
// game sees no keyboard at all. Windows hands wParam=RIM_INPUT and an
// HRAWINPUT handle whose contents GetRawInputData copies out. We synthesise
// packets from the SDL event stream and pass an opaque handle to each packet.
void post_message(u32 hwnd, u32 msg, u32 wp, u32 lp);
static void queue_raw_input(u32 target, u32 type, const void* body, u32 body_size, u32 device);

// More slots than the message queue, so a queued WM_INPUT cannot be
// overwritten by a normal burst of events before the guest reads it.





RawInputDevice32 g_raw_devices[kRawMaxDevices] = {};
u32 g_raw_device_count = 0;
u8 g_raw_packets[kRawMaxPackets][kRawPacketSize];
u32 g_raw_next = 0;
u32 g_raw_handle[kRawMaxPackets] = {};
// A packet stays pinned until it has been read and superseded, dispatched,
// or its owner is destroyed.
bool g_raw_queued[kRawMaxPackets] = {};
bool g_raw_pending[kRawMaxPackets] = {};
bool g_raw_inspected[kRawMaxPackets] = {};
bool g_raw_read[kRawMaxPackets] = {};
u32 g_raw_owner[kRawMaxPackets] = {};
u32 g_raw_window[kRawMaxPackets] = {};
u32 g_raw_id_seq = 1;
// Keep a read packet pinned through dispatch, or until the next removal by
// the same thread. An unread packet stays pinned until read or dispatched.
thread_local u32 g_current_raw_handle = 0;

// Caller holds g_input_lock.
bool raw_registered(u32 type) {
    u16 usage = type == kRawKeyboard ? 6 : 2;
    for (u32 i = 0; i < g_raw_device_count; i++)
        if (g_raw_devices[i].usage_page == 1 && g_raw_devices[i].usage == usage)
            return true;
    return false;
}

// RIDEV_NOLEGACY asks the system not to turn this device class into legacy
// messages (WM_KEY*/WM_CHAR for the keyboard, WM_MOUSE* for the mouse). The
// WM_INPUT packets are still delivered. The flag is the bit pair 0x10|0x20, so
// both must be set: 0x10 alone is RIDEV_EXCLUDE and only means something with
// RIDEV_PAGEONLY.
bool raw_legacy_suppressed(u32 type) {
    u16 usage = type == kRawKeyboard ? 6 : 2;
    bool suppressed = false;
    mew4g_mutex_lock(&g_input_lock);
    for (u32 i = 0; i < g_raw_device_count; i++) {
        if (g_raw_devices[i].usage_page == 1 && g_raw_devices[i].usage == usage &&
            (g_raw_devices[i].flags & 0x30) == 0x30) {
            suppressed = true;
            break;
        }
    }
    mew4g_mutex_unlock(&g_input_lock);
    return suppressed;
}

static void raw_emit(u32 type, const void* body, u32 body_size, u32 device) {
    u32 target = 0;
    mew4g_mutex_lock(&g_input_lock);
    bool registered = raw_registered(type);
    for (u32 i = 0; i < g_raw_device_count; i++) {
        u16 usage = type == kRawKeyboard ? 6 : 2;
        if (g_raw_devices[i].usage_page == 1 && g_raw_devices[i].usage == usage &&
            g_raw_devices[i].target)
            target = g_raw_devices[i].target;
    }
    mew4g_mutex_unlock(&g_input_lock);
    if (!registered)
        return;
    if (!target)
        target = (u32)g_focus_hwnd;
    if (!target)
        return;
    queue_raw_input(target, type, body, body_size, device);
}

void raw_emit_key(u32 vk, u8 dik, bool down) {
    RawKeyboard32 kb = {};
    kb.make_code = (u16)(dik & 0x7f);
    kb.flags = down ? 0 : 1; // RI_KEY_BREAK
    // Pause is E1 1D 45, not E0-prefixed; DIK 0xC5 shares bit 0x80 with E0 keys.
    if ((dik & 0x80) && dik != 0xC5)
        kb.flags |= 2; // RI_KEY_E0
    kb.vkey = (u16)vk;
    if (down)
        kb.message = vk == 0x12 ? WM_SYSKEYDOWN : WM_KEYDOWN;
    else
        kb.message = vk == 0x12 ? WM_SYSKEYUP : WM_KEYUP;
    raw_emit(kRawKeyboard, &kb, sizeof(kb), 0x4b42);
}

void raw_emit_mouse_move(i32 dx, i32 dy) {
    RawMouse32 m = {};
    m.flags = 0; // MOUSE_MOVE_RELATIVE
    m.last_x = dx;
    m.last_y = dy;
    raw_emit(kRawMouse, &m, sizeof(m), 0x4d4f);
}

void raw_emit_mouse_button(u16 flags) {
    RawMouse32 m = {};
    m.buttons = flags;
    raw_emit(kRawMouse, &m, sizeof(m), 0x4d4f);
}

// RAWMOUSE packs usButtonFlags in the low word and usButtonData (a signed
// wheel delta in multiples of WHEEL_DELTA) in the high word.
void raw_emit_mouse_wheel(i32 delta, bool horizontal) {
    if (!delta)
        return;
    RawMouse32 m = {};
    u32 flags = horizontal ? 0x0800 : 0x0400; // RI_MOUSE_HWHEEL / RI_MOUSE_WHEEL
    m.buttons = flags | ((u32)(u16)(i16)delta << 16);
    raw_emit(kRawMouse, &m, sizeof(m), 0x4d4f);
}
u32 g_cursor_handle = 0x7F00; // IDC_ARROW
u32 g_track_leave_hwnd = 0;   // TrackMouseEvent(TME_LEAVE) target
// Guest windows are often destroyed while their D3D swap chain is still
// alive; DXVK then calls into SDL with the window it was created for. Keep
// 3D windows until the runtime shuts down so device release runs against a
// live window (Windows' HWND outlives WM_DESTROY in the same way). Software
// windows (GDI, e.g. the splash screen) have no swap chain and are released on
// the next main-thread pump instead, so they do not linger on screen.
void* g_orphaned_sdl_windows[64];
u32 g_orphaned_sdl_count;
void* g_pending_sdl_windows[64];
u32 g_pending_sdl_window_count;
// Reclaim retired Window storage on the SDL thread after its event pump.
Window* g_retired_windows = nullptr;
bool g_mouse_relative = false;
// Set once the guest creates the DirectInput mouse device. Mouse motion is
// only queued as DInput events afterwards, so motion during loading does not
// turn into a view jump.
bool g_dinput_mouse = false;
// Games that use Raw Input (Alan Wake) never create a DirectInput mouse, but
// still need unbounded device deltas for mouselook once they hide the cursor.
// Keep this separate from g_dinput_mouse so raw-input motion is not also copied
// into the DirectInput event queue.
bool g_raw_mouse = false;
i32 g_mouse_dx = 0;
i32 g_mouse_dy = 0;
// Fractional SDL motion deltas are carried across events; truncating every
// one independently would swallow slow aiming movement.
float g_mouse_dx_acc = 0.0f;
float g_mouse_dy_acc = 0.0f;
// Same for the wheel, which SDL also reports as a float.
float g_mouse_wheel_acc = 0.0f;
float g_mouse_hwheel_acc = 0.0f;
// Wheel movement reported by the next DirectInput GetDeviceState (lZ). The
// buffered DIDEVICEOBJECTDATA queue is a separate view of the same input.
i32 g_mouse_wheel_pending = 0;

// Buffered DirectInput events (DIDEVICEOBJECTDATA) are queued per device inside
// dinput8: Windows buffers per device, not per device class, so two keyboards
// must not consume each other's events. The SDL event path only forwards each
// transition through user32_push_input_event().

// Defined below; used by ShowCursor/SetCursor and the relative-mouse mode.
void apply_cursor_visibility(void);
void apply_cursor_shape(u32 cursor);
bool cursor_is_visible(void);
void update_mouse_mode(void);

WinTimer g_timers[64];
mew4g_mutex_t g_timer_lock = MEW4G_MUTEX_INITIALIZER;
u32 g_next_timer_id = 1;

void msg_init(void) {
    g_msgs.head = g_msgs.tail = g_msgs.count = 0;
    mew4g_mutex_init(&g_msgs.lock, 0);
    mew4g_cond_init(&g_msgs.cond);
}

Window* window_from_handle(u32 hwnd);
Window* game_window(void);
extern "C" u32 MEW4GAPI SendMessageA(u32 hwnd, u32 msg, u32 wp, u32 lp);
void sync_cursor_from_host(Window* w);
void warp_cursor(i32 x, i32 y);

// The focused (else first visible top-level) window: what GetForegroundWindow
// and GetActiveWindow report. Returning the first window ever registered
// (g_windows[0]) handed games a window they had already destroyed or replaced
// - after a resolution switch the old window lingers in the list, and a splash
// screen is first for the whole session. The SDL event pump tracks the real
// focus in g_focus_hwnd.
u32 foreground_window(void) {
    u32 focused = g_focus_hwnd;
    if (focused && window_from_handle(focused))
        return focused;
    // Once SDL has explicitly reported focus loss (e.g. alt-tab to another app),
    // do not fall back to reporting the unfocused/minimized game window as the
    // foreground window: WineD3D/UE3 otherwise keep retrying fullscreen Reset()
    // at 60 Hz while alt-tabbed out.
    if (__atomic_load_n(&g_focus_lost, __ATOMIC_ACQUIRE))
        return 0;
    mew4g_mutex_lock(&g_window_lock);
    u32 fallback = 0;
    for (u32 i = 0; i < g_window_count; i++) {
        Window* w = g_windows[i];
        if (!w || w->parent || w->iconic)
            continue;
        if (!fallback)
            fallback = w->handle;
        if (w->visible) {
            fallback = w->handle;
            break;
        }
    }
    mew4g_mutex_unlock(&g_window_lock);
    return fallback;
}

u32 window_owner_thread(u32 hwnd) {
    if (!hwnd)
        return 0;
    u32 owner = 0;
    mew4g_mutex_lock(&g_window_lock);
    for (u32 i = 0; i < g_window_count; i++) {
        if (g_windows[i]->handle == hwnd) {
            owner = g_windows[i]->owner_thread;
            break;
        }
    }
    mew4g_mutex_unlock(&g_window_lock);
    return owner;
}

// Caller holds g_msgs.lock and has checked capacity.
static void queue_message_locked(u32 target_thread, u32 hwnd, u32 msg, u32 wp, u32 lp) {
    QueuedMsg* qm = &g_msgs.msgs[g_msgs.tail];
    memset(qm, 0, sizeof(*qm));
    qm->msg.hwnd = hwnd;
    qm->msg.message = msg;
    qm->msg.wParam = wp;
    qm->msg.lParam = lp;
    qm->msg.time = g_event_message_time ? g_event_message_time : time_get_tick_count();
    cursor_get_pos(&qm->msg.pt.x, &qm->msg.pt.y);
    qm->target_thread = target_thread;
    g_msgs.tail = (g_msgs.tail + 1) % ARRAY_SIZE(g_msgs.msgs);
    g_msgs.count++;
    mew4g_cond_broadcast(&g_msgs.cond);
}

void queue_message(u32 target_thread, u32 hwnd, u32 msg, u32 wp, u32 lp) {
    LOG_TRACE("user32: post target=%u hwnd=%08x msg=%04x", target_thread, hwnd, msg);
    if (msg == WM_QUIT)
        ws2_32_abort_pending();
    mew4g_mutex_lock(&g_msgs.lock);
    // Consecutive mouse motion messages are coalescible; do not let a high
    // polling-rate mouse fill the queue with obsolete cursor positions.
    bool coalesced = false;
    if (msg == WM_MOUSEMOVE && g_msgs.count) {
        u32 last = (g_msgs.tail + ARRAY_SIZE(g_msgs.msgs) - 1) % ARRAY_SIZE(g_msgs.msgs);
        QueuedMsg* previous = &g_msgs.msgs[last];
        if (previous->target_thread == target_thread && previous->msg.hwnd == hwnd &&
            previous->msg.message == WM_MOUSEMOVE) {
            previous->msg.wParam = wp;
            previous->msg.lParam = lp;
            previous->msg.time = g_event_message_time ? g_event_message_time : time_get_tick_count();
            cursor_get_pos(&previous->msg.pt.x, &previous->msg.pt.y);
            coalesced = true;
        }
    }
    if (!coalesced && g_msgs.count < ARRAY_SIZE(g_msgs.msgs))
        queue_message_locked(target_thread, hwnd, msg, wp, lp);
    else if (!coalesced)
        LOG_WARN("user32: message queue full, dropping msg=%04x hwnd=%08x", msg, hwnd);
    mew4g_mutex_unlock(&g_msgs.lock);
    if (!coalesced)
        wait_wake_signal();
}

static void queue_raw_input(u32 target, u32 type, const void* body, u32 body_size, u32 device) {
    u32 thread = window_owner_thread(target);
    if (!thread)
        return;
    mew4g_mutex_lock(&g_msgs.lock);
    // Merge consecutive raw mouse motion packets — both when WM_MOUSEMOVE is
    // interleaved ([WM_INPUT, WM_MOUSEMOVE]) and under RIDEV_NOLEGACY where
    // raw packets sit back-to-back ([WM_INPUT, WM_INPUT]). Never merge across
    // a button/key event or after the guest inspected the packet with PM_NOREMOVE.
    if (type == kRawMouse && body_size == sizeof(RawMouse32) && g_msgs.count >= 1) {
        const RawMouse32* motion = (const RawMouse32*)body;
        if (!motion->flags && !motion->buttons && !motion->raw_buttons) {
            u32 last = (g_msgs.tail + ARRAY_SIZE(g_msgs.msgs) - 1) % ARRAY_SIZE(g_msgs.msgs);
            QueuedMsg* tail_msg = &g_msgs.msgs[last];
            QueuedMsg* raw = nullptr;
            if (tail_msg->target_thread == thread && tail_msg->msg.hwnd == target &&
                tail_msg->msg.message == WM_INPUT &&
                (tail_msg->msg.lParam & kRawHandleTagMask) == kRawHandleTag) {
                raw = tail_msg;
            } else if (g_msgs.count >= 2 &&
                       tail_msg->target_thread == thread && tail_msg->msg.hwnd == target &&
                       tail_msg->msg.message == WM_MOUSEMOVE) {
                u32 prev = (last + ARRAY_SIZE(g_msgs.msgs) - 1) % ARRAY_SIZE(g_msgs.msgs);
                QueuedMsg* prev_msg = &g_msgs.msgs[prev];
                if (prev_msg->target_thread == thread && prev_msg->msg.hwnd == target &&
                    prev_msg->msg.message == WM_INPUT &&
                    (prev_msg->msg.lParam & kRawHandleTagMask) == kRawHandleTag) {
                    raw = prev_msg;
                }
            }
            if (raw) {
                u32 slot = raw->msg.lParam & (kRawMaxPackets - 1);
                mew4g_mutex_lock(&g_input_lock);
                RawInputHeader32* header = (RawInputHeader32*)(void*)g_raw_packets[slot];
                RawMouse32* old = (RawMouse32*)(void*)(g_raw_packets[slot] + 16);
                i64 x = (i64)old->last_x + motion->last_x;
                i64 y = (i64)old->last_y + motion->last_y;
                bool merge = g_raw_handle[slot] == raw->msg.lParam && g_raw_pending[slot] &&
                             !g_raw_inspected[slot] && header->type == kRawMouse && !old->flags &&
                             !old->buttons && !old->raw_buttons && x >= -2147483647ll - 1 &&
                             x <= 2147483647ll && y >= -2147483647ll - 1 && y <= 2147483647ll;
                if (merge) {
                    old->last_x = (i32)x;
                    old->last_y = (i32)y;
                }
                mew4g_mutex_unlock(&g_input_lock);
                if (merge) {
                    mew4g_mutex_unlock(&g_msgs.lock);
                    return;
                }
            }
        }
    }
    if (g_msgs.count == ARRAY_SIZE(g_msgs.msgs)) {
        mew4g_mutex_unlock(&g_msgs.lock);
        LOG_WARN("user32: message queue full, dropping raw input");
        return;
    }
    // Allocate only when there is room for the message. Otherwise a stalled
    // consumer would let dropped events overwrite packets still in its queue.
    mew4g_mutex_lock(&g_input_lock);
    u32 slot = g_raw_next % kRawMaxPackets;
    u32 scanned = 0;
    while (scanned < kRawMaxPackets && g_raw_queued[slot]) {
        slot = (slot + 1) % kRawMaxPackets;
        scanned++;
    }
    if (scanned == kRawMaxPackets) {
        mew4g_mutex_unlock(&g_input_lock);
        mew4g_mutex_unlock(&g_msgs.lock);
        LOG_WARN("user32: raw input packet capacity exhausted");
        return;
    }
    g_raw_next = (slot + 1) % kRawMaxPackets;
    g_raw_queued[slot] = true;
    g_raw_pending[slot] = true;
    g_raw_inspected[slot] = false;
    g_raw_read[slot] = false;
    g_raw_owner[slot] = thread;
    g_raw_window[slot] = target;
    u8* packet = g_raw_packets[slot];
    memset(packet, 0, kRawPacketSize);
    RawInputHeader32* header = (RawInputHeader32*)(void*)packet;
    header->type = type;
    header->size = 16 + body_size;
    header->device = device;
    header->wparam = 0; // RIM_INPUT
    memcpy(packet + 16, body, body_size);
    // Keep generation bits separate from both the tag and the slot index.
    u32 handle = kRawHandleTag | ((g_raw_id_seq & kRawSequenceMask) << kRawSlotBits) | slot;
    g_raw_id_seq++;
    g_raw_handle[slot] = handle;
    mew4g_mutex_unlock(&g_input_lock);
    queue_message_locked(thread, target, WM_INPUT, 0, handle);
    mew4g_mutex_unlock(&g_msgs.lock);
    wait_wake_signal();
}

void post_message(u32 hwnd, u32 msg, u32 wp, u32 lp) {
    // Window messages belong to the thread that created the window; thread
    // messages and PostQuitMessage belong to the posting thread. Posts made
    // from the host/SDL thread go to the primary guest thread.
    u32 target = window_owner_thread(hwnd);
    if (hwnd && !target)
        return; // the window was destroyed while an event was in flight
    if (!target)
        target = guest_thread_current_id();
    if (!target)
        target = guest_thread_main_id();
    queue_message(target, hwnd, msg, wp, lp);
}

void post_thread_message(u32 thread_id, u32 msg, u32 wp, u32 lp) {
    queue_message(thread_id, 0, msg, wp, lp);
}

// Drop queued messages of type `msg` for `hwnd` that have been superseded by a
// newer synchronous resize or fullscreen mode change (e.g. an async Wayland/SDL
// resize posted before SetWindowPos or DXVK fullscreen took effect).
void purge_queued_messages(u32 hwnd, u32 msg) {
    if (!hwnd)
        return;
    mew4g_mutex_lock(&g_msgs.lock);
    u32 cap = ARRAY_SIZE(g_msgs.msgs);
    u32 kept = 0;
    for (u32 i = 0; i < g_msgs.count; i++) {
        u32 src = (g_msgs.head + i) % cap;
        if (g_msgs.msgs[src].msg.hwnd == hwnd && g_msgs.msgs[src].msg.message == msg) {
            unpin_raw_message(g_msgs.msgs[src].msg);
            continue;
        }
        u32 dst = (g_msgs.head + kept) % cap;
        if (dst != src)
            g_msgs.msgs[dst] = g_msgs.msgs[src];
        kept++;
    }
    g_msgs.count = kept;
    g_msgs.tail = (g_msgs.head + kept) % cap;
    mew4g_mutex_unlock(&g_msgs.lock);
}

// Releasing a slot does not erase its bytes; repeated reads remain possible
// until that slot is eventually reused.
void unpin_raw_message(const MSG& msg) {
    if (msg.message != WM_INPUT || (msg.lParam & kRawHandleTagMask) != kRawHandleTag)
        return;
    u32 slot = msg.lParam & (kRawMaxPackets - 1);
    mew4g_mutex_lock(&g_input_lock);
    if (g_raw_handle[slot] == msg.lParam)
        g_raw_queued[slot] = false;
    mew4g_mutex_unlock(&g_input_lock);
}

bool message_matches(const QueuedMsg* qm, u32 thread_id, u32 filter_hwnd, u32 filter_min,
                            u32 filter_max) {
    if (qm->target_thread != thread_id)
        return false;
    bool hwnd_ok = !filter_hwnd || (filter_hwnd == 0xffffffffu ? !qm->msg.hwnd
                                                               : filter_hwnd == qm->msg.hwnd);
    bool range_ok = (filter_min == 0 && filter_max == 0) ||
                    (qm->msg.message >= filter_min && qm->msg.message <= filter_max);
    return hwnd_ok && range_ok;
}

// Side-specific virtual key for a DirectInput scan code (VK_LSHIFT..VK_RMENU).
u32 side_vk_from_scan(u32 dik) {
    switch (dik) {
    case 0x2A: return 0xA0; // LShift
    case 0x36: return 0xA1; // RShift
    case 0x1D: return 0xA2; // LCtrl
    case 0x9D: return 0xA3; // RCtrl (E0 1D)
    case 0x38: return 0xA4; // LAlt
    case 0xB8: return 0xA5; // RAlt (E0 38)
    default: return 0;
    }
}

// VK_SHIFT/VK_CONTROL/VK_MENU are down while either physical side is down.
// Windows moves the generic slot together with the side-specific one, so a
// release of one of two held sides must not clear the generic key; recompute
// it from both sides after every side transition.
void sync_generic_modifier(u8* table, u32 side) {
    u32 generic = 0, left = 0, right = 0;
    switch (side) {
    case 0xA0: case 0xA1: generic = 0x10; left = 0xA0; right = 0xA1; break;
    case 0xA2: case 0xA3: generic = 0x11; left = 0xA2; right = 0xA3; break;
    case 0xA4: case 0xA5: generic = 0x12; left = 0xA4; right = 0xA5; break;
    default: return; // not a modifier
    }
    table[generic] = (table[left] || table[right]) ? 1 : 0;
}

// VK_SHIFT/VK_CONTROL/VK_MENU must also report the press edge of either
// physical side; otherwise GetAsyncKeyState(generic) & 1 is never set.
void mark_generic_modifier_pressed(u32 side) {
    switch (side) {
    case 0xA0: case 0xA1: g_key_pressed[0x10] = 1; break;
    case 0xA2: case 0xA3: g_key_pressed[0x11] = 1; break;
    case 0xA4: case 0xA5: g_key_pressed[0x12] = 1; break;
    default: break;
    }
}

// Apply a key message to the queue state table. Called when the message is
// removed from the queue, which is when Windows updates GetKeyState: the
// window procedure has not seen it yet, but the caller's next poll has. The
// low bit of GetAsyncKeyState is not tracked here; that is the physical edge.
void apply_queued_key_state(const MSG& msg) {
    if (msg.message != WM_KEYDOWN && msg.message != WM_SYSKEYDOWN &&
        msg.message != WM_KEYUP && msg.message != WM_SYSKEYUP)
        return;
    bool down = msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN;
    bool repeat = down && (msg.lParam & (1u << 30));
    u32 vk = msg.wParam;
    // lParam carries the 7-bit scan code plus the E0 prefix as a separate bit.
    u32 dik = (msg.lParam >> 16) & 0xff;
    if (msg.lParam & (1u << 24))
        dik |= 0x80;
    mew4g_mutex_lock(&g_input_lock);
    if (vk < 256) {
        g_key_queue[vk] = down ? 1 : 0;
        if (down && !repeat && (vk == 0x14 || vk == 0x90 || vk == 0x91))
            g_key_toggle[vk] ^= 1;
    }
    u32 side = side_vk_from_scan(dik);
    if (side) {
        g_key_queue[side] = down ? 1 : 0;
        sync_generic_modifier(g_key_queue, side);
    }
    mew4g_mutex_unlock(&g_input_lock);
}

bool pop_message(MSG* out, u32 filter_hwnd, u32 filter_min, u32 filter_max) {
    u32 self = guest_thread_current_id();
    // Hooks this thread installed see key transitions before it drains the
    // messages those transitions posted, exactly as on Windows.
    user32_drain_keyboard_hooks();
    mew4g_mutex_lock(&g_msgs.lock);
    if (!g_msgs.count) {
        mew4g_mutex_unlock(&g_msgs.lock);
        return false;
    }
    // Find the first message matching the filter.
    u32 found = (u32)-1;
    for (u32 i = 0; i < g_msgs.count; i++) {
        u32 at = (g_msgs.head + i) % ARRAY_SIZE(g_msgs.msgs);
        if (message_matches(&g_msgs.msgs[at], self, filter_hwnd, filter_min, filter_max)) {
            found = at;
            break;
        }
    }
    if (found == (u32)-1) {
        mew4g_mutex_unlock(&g_msgs.lock);
        return false;
    }
    *out = g_msgs.msgs[found].msg;
    apply_queued_key_state(*out);
    if (g_current_raw_handle) {
        u32 old_slot = g_current_raw_handle & (kRawMaxPackets - 1);
        mew4g_mutex_lock(&g_input_lock);
        if (g_raw_handle[old_slot] == g_current_raw_handle && g_raw_read[old_slot])
            g_raw_queued[old_slot] = false;
        mew4g_mutex_unlock(&g_input_lock);
        g_current_raw_handle = 0;
    }
    if (out->message == WM_INPUT && (out->lParam & kRawHandleTagMask) == kRawHandleTag) {
        u32 slot = out->lParam & (kRawMaxPackets - 1);
        mew4g_mutex_lock(&g_input_lock);
        if (g_raw_handle[slot] == out->lParam) {
            g_raw_pending[slot] = false;
            g_current_raw_handle = out->lParam;
        }
        mew4g_mutex_unlock(&g_input_lock);
    }
    g_last_msg_time = out->time;
    g_last_msg_pos = (u32)(u16)out->pt.x | ((u32)(u16)out->pt.y << 16);
    // Compact the circular buffer.
    if (found == g_msgs.head) {
        g_msgs.head = (g_msgs.head + 1) % ARRAY_SIZE(g_msgs.msgs);
    } else {
        u32 i = found;
        while (i != g_msgs.head) {
            u32 prev = (i + ARRAY_SIZE(g_msgs.msgs) - 1) % ARRAY_SIZE(g_msgs.msgs);
            g_msgs.msgs[i] = g_msgs.msgs[prev];
            i = prev;
        }
        g_msgs.head = (g_msgs.head + 1) % ARRAY_SIZE(g_msgs.msgs);
    }
    g_msgs.count--;
    mew4g_mutex_unlock(&g_msgs.lock);
    return true;
}

// PeekMessage(PM_NOREMOVE) must leave the message in the queue, in place. The
// old implementation popped it and re-posted it at the tail, which reordered
// key/mouse messages and made a peek-then-remove pump see them twice.
bool peek_message(MSG* out, u32 filter_hwnd, u32 filter_min, u32 filter_max) {
    u32 self = guest_thread_current_id();
    user32_drain_keyboard_hooks();
    mew4g_mutex_lock(&g_msgs.lock);
    bool found = false;
    for (u32 i = 0; i < g_msgs.count; i++) {
        u32 at = (g_msgs.head + i) % ARRAY_SIZE(g_msgs.msgs);
        if (message_matches(&g_msgs.msgs[at], self, filter_hwnd, filter_min, filter_max)) {
            *out = g_msgs.msgs[at].msg;
            g_msgs.msgs[at].seen = true;
            // The caller can see this packet now, so it must stop changing:
            // coalescing later motion into it would make a PM_NOREMOVE peek
            // and the packet delivered for that message disagree. Reads are
            // marked by GetRawInputData as well.
            if (out->message == WM_INPUT && (out->lParam & kRawHandleTagMask) == kRawHandleTag) {
                u32 slot = out->lParam & (kRawMaxPackets - 1);
                mew4g_mutex_lock(&g_input_lock);
                if (g_raw_handle[slot] == out->lParam)
                    g_raw_inspected[slot] = true;
                mew4g_mutex_unlock(&g_input_lock);
            }
            found = true;
            break;
        }
    }
    mew4g_mutex_unlock(&g_msgs.lock);
    return found;
}

bool has_message(u32 filter_hwnd, u32 filter_min, u32 filter_max) {
    u32 self = guest_thread_current_id();
    mew4g_mutex_lock(&g_msgs.lock);
    bool found = false;
    for (u32 i = 0; i < g_msgs.count; i++) {
        u32 at = (g_msgs.head + i) % ARRAY_SIZE(g_msgs.msgs);
        if (message_matches(&g_msgs.msgs[at], self, filter_hwnd, filter_min, filter_max)) {
            found = true;
            break;
        }
    }
    mew4g_mutex_unlock(&g_msgs.lock);
    return found;
}

void register_window(Window* w) {
    mew4g_mutex_lock(&g_window_lock);
    if (g_window_count < ARRAY_SIZE(g_windows))
        g_windows[g_window_count++] = w;
    mew4g_mutex_unlock(&g_window_lock);
}

// Discard messages that can no longer be consumed, rather than leaving dead
// windows/threads to permanently occupy the shared queue.
void discard_messages(u32 hwnd, u32 thread) {
    discard_pending_key_hooks(thread);
    mew4g_mutex_lock(&g_msgs.lock);
    u32 kept = 0;
    for (u32 i = 0; i < g_msgs.count; i++) {
        u32 from = (g_msgs.head + i) % ARRAY_SIZE(g_msgs.msgs);
        QueuedMsg entry = g_msgs.msgs[from];
        if ((hwnd && entry.msg.hwnd == hwnd) || (thread && entry.target_thread == thread)) {
            unpin_raw_message(entry.msg);
            continue;
        }
        u32 to = (g_msgs.head + kept++) % ARRAY_SIZE(g_msgs.msgs);
        g_msgs.msgs[to] = entry;
    }
    g_msgs.count = kept;
    g_msgs.tail = (g_msgs.head + kept) % ARRAY_SIZE(g_msgs.msgs);
    mew4g_mutex_lock(&g_input_lock);
    for (u32 i = 0; i < kRawMaxPackets; i++) {
        if ((hwnd && g_raw_window[i] == hwnd) || (thread && g_raw_owner[i] == thread))
            g_raw_queued[i] = false;
    }
    mew4g_mutex_unlock(&g_input_lock);
    mew4g_mutex_unlock(&g_msgs.lock);
}

void unregister_window(Window* w) {
    mew4g_mutex_lock(&g_window_lock);
    for (u32 i = 0; i < g_window_count; i++) {
        if (g_windows[i] == w) {
            for (u32 j = i; j + 1 < g_window_count; j++)
                g_windows[j] = g_windows[j + 1];
            g_window_count--;
            break;
        }
    }
    mew4g_mutex_unlock(&g_window_lock);
}

Window* find_window_by_id(u32 id) {
    mew4g_mutex_lock(&g_window_lock);
    Window* found = nullptr;
    for (u32 i = 0; i < g_window_count; i++) {
        if (g_windows[i]->sdl_id == id) {
            found = g_windows[i];
            break;
        }
    }
    mew4g_mutex_unlock(&g_window_lock);
    return found;
}

extern "C" void user32_set_dxvk_fullscreen(void* sdl, bool fullscreen) {
    if (!sdl)
        return;
#if MEW4G_KEEP_FULLSCREEN_ON_FOCUS_LOSS
    if (!fullscreen && __atomic_load_n(&g_focus_lost, __ATOMIC_ACQUIRE))
        return;
#endif
    mew4g_mutex_lock(&g_window_lock);
    for (u32 i = 0; i < g_window_count; i++) {
        if (g_windows[i] && g_windows[i]->sdl == sdl) {
            g_windows[i]->guest_fullscreen = fullscreen;
            break;
        }
    }
    mew4g_mutex_unlock(&g_window_lock);
}

// Explicit guest style change back to a framed window: clear fullscreen
// tracking even if the hidden window already reported focus loss.
extern "C" void user32_force_clear_dxvk_fullscreen(void* sdl) {
    if (!sdl)
        return;
    mew4g_mutex_lock(&g_window_lock);
    for (u32 i = 0; i < g_window_count; i++) {
        if (g_windows[i] && g_windows[i]->sdl == sdl) {
            g_windows[i]->guest_fullscreen = false;
            g_windows[i]->fullscreen_sized = false;
            break;
        }
    }
    mew4g_mutex_unlock(&g_window_lock);
}

// DXVK's WSI supplies the requested guest mode without changing the host
// display. Keep cursor and Win32 client coordinates in that resolution.
extern "C" void mew4g_dxvk_window_mode(void* sdl, i32 width, i32 height) {
    Window* resized = nullptr;
    u32 purge_hwnd = 0;
    mew4g_mutex_lock(&g_window_lock);
    for (u32 i = 0; i < g_window_count; i++) {
        Window* win = g_windows[i];
        if (!win || win->sdl != sdl)
            continue;
        if (width > 0 && height > 0) {
            if (!win->fullscreen_sized) {
                win->windowed_w = win->w;
                win->windowed_h = win->h;
                win->fullscreen_sized = true;
                resized = win;
            }
            if (win->w != width || win->h != height)
                resized = win;
            win->w = width;
            win->h = height;
            purge_hwnd = win->handle;
        } else if (win->fullscreen_sized && !g_display_mode.active) {
#if MEW4G_KEEP_FULLSCREEN_ON_FOCUS_LOSS
            if (!__atomic_load_n(&g_focus_lost, __ATOMIC_ACQUIRE))
#endif
            {
                win->w = win->windowed_w;
                win->h = win->windowed_h;
                win->fullscreen_sized = false;
                resized = win;
            }
        }
        break;
    }
    mew4g_mutex_unlock(&g_window_lock);
    if (purge_hwnd)
        purge_queued_messages(purge_hwnd, WM_SIZE);
    // A guest clip rect is stored in guest pixels, so the host barrier derived
    // from it is only right for the resolution it was set in. DXVK reports the
    // new swap chain size on every present, so this only fires on a change.
    if (resized) {
        apply_cursor_clip(resized);
        sync_cursor_from_host(resized);
    }
}

bool user32_window_client_size(void* sdl, i32* w, i32* h) {
    i32 cw = 0, ch = 0;
    if (sdl) {
        mew4g_mutex_lock(&g_window_lock);
        for (u32 i = 0; i < g_window_count; i++) {
            Window* win = g_windows[i];
            if (win && win->sdl == sdl) {
                cw = win->w;
                ch = win->h;
                break;
            }
        }
        mew4g_mutex_unlock(&g_window_lock);
    }
    if (w)
        *w = cw;
    if (h)
        *h = ch;
    return cw > 0 && ch > 0;
}

Window* window_from_handle(u32 hwnd) {
    return (Window*)handle_get(hwnd, HANDLE_WINDOW);
}

// Windows hands out class atoms in the 0xC000..0xFFFF range.

WindowClass* find_class_locked(const char* name) {
    if (!name)
        return nullptr;
    if ((uptr)name <= 0xFFFFu) {
        u32 atom = (u32)(uptr)name;
        if (atom >= kClassAtomBase && atom < kClassAtomBase + ARRAY_SIZE(g_classes) &&
            g_classes[atom - kClassAtomBase].used)
            return &g_classes[atom - kClassAtomBase];
        return nullptr;
    }
    for (u32 i = 0; i < ARRAY_SIZE(g_classes); i++) {
        if (g_classes[i].used && !strcasecmp(g_classes[i].name, name))
            return &g_classes[i];
    }
    return nullptr;
}

u8 dik_from_sdl(SDL_Keycode key) {
    static const u8 letters[26] = {
        0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24,
        0x25, 0x26, 0x32, 0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14,
        0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,
    };
    if (key >= SDLK_A && key <= SDLK_Z)
        return letters[key - SDLK_A];
    if (key >= SDLK_1 && key <= SDLK_9)
        return (u8)(0x02 + (key - SDLK_1));
    if (key == SDLK_0) return 0x0B;
    switch (key) {
    case SDLK_ESCAPE: return 0x01;
    case SDLK_MINUS: return 0x0C;
    case SDLK_EQUALS: return 0x0D;
    case SDLK_BACKSPACE: return 0x0E;
    case SDLK_TAB: return 0x0F;
    case SDLK_LEFTBRACKET: return 0x1A;
    case SDLK_RIGHTBRACKET: return 0x1B;
    case SDLK_RETURN: return 0x1C;
    case SDLK_LCTRL: return 0x1D;
    case SDLK_SEMICOLON: return 0x27;
    case SDLK_APOSTROPHE: return 0x28;
    case SDLK_GRAVE: return 0x29;
    case SDLK_LSHIFT: return 0x2A;
    case SDLK_BACKSLASH: return 0x2B;
    case SDLK_COMMA: return 0x33;
    case SDLK_PERIOD: return 0x34;
    case SDLK_SLASH: return 0x35;
    case SDLK_RSHIFT: return 0x36;
    case SDLK_KP_MULTIPLY: return 0x37;
    case SDLK_LALT: return 0x38;
    case SDLK_SPACE: return 0x39;
    case SDLK_CAPSLOCK: return 0x3A;
    case SDLK_F1: case SDLK_F2: case SDLK_F3: case SDLK_F4:
    case SDLK_F5: case SDLK_F6: case SDLK_F7: case SDLK_F8:
    case SDLK_F9: case SDLK_F10: return (u8)(0x3B + (key - SDLK_F1));
    case SDLK_NUMLOCKCLEAR: return 0x45;
    case SDLK_SCROLLLOCK: return 0x46;
    case SDLK_F11: return 0x57;
    case SDLK_F12: return 0x58;
    case SDLK_F13: return 0x64;
    case SDLK_F14: return 0x65;
    case SDLK_F15: return 0x66;
    case SDLK_PAUSE: return 0xC5;
    case SDLK_KP_EQUALS: return 0x8D;
    case SDLK_MUTE: return 0xA0;
    case SDLK_VOLUMEUP: return 0xB0;
    case SDLK_VOLUMEDOWN: return 0xAE;
    case SDLK_POWER: return 0xDE;
    case SDLK_KP_ENTER: return 0x9C;
    case SDLK_RCTRL: return 0x9D;
    case SDLK_KP_DIVIDE: return 0xB5;
    case SDLK_PRINTSCREEN: return 0xB7;
    case SDLK_RALT: return 0xB8;
    case SDLK_HOME: return 0xC7;
    case SDLK_UP: return 0xC8;
    case SDLK_PAGEUP: return 0xC9;
    case SDLK_LEFT: return 0xCB;
    case SDLK_RIGHT: return 0xCD;
    case SDLK_END: return 0xCF;
    case SDLK_DOWN: return 0xD0;
    case SDLK_PAGEDOWN: return 0xD1;
    case SDLK_INSERT: return 0xD2;
    case SDLK_DELETE: return 0xD3;
    case SDLK_LGUI: return 0xDB;
    case SDLK_RGUI: return 0xDC;
    case SDLK_APPLICATION: return 0xDD;
    default: return 0;
    }
}


// SDL scancodes are USB HID usages, which identify the physical key
// independently of the keyboard layout - exactly what DirectInput's DIK
// scan codes want. Keycodes, in contrast, follow the active layout (SDLK_Q
// is the key labelled Q, which is physically DIK_A on AZERTY).
u8 dik_from_scancode(SDL_Scancode sc) {
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z)
        return kScanLetters[sc - SDL_SCANCODE_A];
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9)
        return (u8)(0x02 + (sc - SDL_SCANCODE_1));
    switch (sc) {
    case SDL_SCANCODE_0: return 0x0B;
    case SDL_SCANCODE_RETURN: return 0x1C;
    case SDL_SCANCODE_ESCAPE: return 0x01;
    case SDL_SCANCODE_BACKSPACE: return 0x0E;
    case SDL_SCANCODE_TAB: return 0x0F;
    case SDL_SCANCODE_SPACE: return 0x39;
    case SDL_SCANCODE_MINUS: return 0x0C;
    case SDL_SCANCODE_EQUALS: return 0x0D;
    case SDL_SCANCODE_LEFTBRACKET: return 0x1A;
    case SDL_SCANCODE_RIGHTBRACKET: return 0x1B;
    case SDL_SCANCODE_BACKSLASH: return 0x2B;
    case SDL_SCANCODE_NONUSHASH: return 0x2B;
    case SDL_SCANCODE_NONUSBACKSLASH: return 0x56; // ISO 102nd key
    case SDL_SCANCODE_SEMICOLON: return 0x27;
    case SDL_SCANCODE_APOSTROPHE: return 0x28;
    case SDL_SCANCODE_GRAVE: return 0x29;
    case SDL_SCANCODE_COMMA: return 0x33;
    case SDL_SCANCODE_PERIOD: return 0x34;
    case SDL_SCANCODE_SLASH: return 0x35;
    case SDL_SCANCODE_CAPSLOCK: return 0x3A;
    case SDL_SCANCODE_F1: case SDL_SCANCODE_F2: case SDL_SCANCODE_F3:
    case SDL_SCANCODE_F4: case SDL_SCANCODE_F5: case SDL_SCANCODE_F6:
    case SDL_SCANCODE_F7: case SDL_SCANCODE_F8: case SDL_SCANCODE_F9:
    case SDL_SCANCODE_F10:
        return (u8)(0x3B + (sc - SDL_SCANCODE_F1));
    case SDL_SCANCODE_F11: return 0x57;
    case SDL_SCANCODE_F12: return 0x58;
    case SDL_SCANCODE_F13: return 0x64;
    case SDL_SCANCODE_F14: return 0x65;
    case SDL_SCANCODE_F15: return 0x66;
    case SDL_SCANCODE_INTERNATIONAL1: return 0x73; // DIK_ABNT_C1
    case SDL_SCANCODE_INTERNATIONAL2: return 0x70; // DIK_KANA
    case SDL_SCANCODE_INTERNATIONAL3: return 0x7D; // DIK_YEN
    case SDL_SCANCODE_INTERNATIONAL4: return 0x79; // DIK_CONVERT
    case SDL_SCANCODE_INTERNATIONAL5: return 0x7B; // DIK_NOCONVERT
    case SDL_SCANCODE_KP_COMMA: return 0xB3; // DIK_NUMPADCOMMA
    case SDL_SCANCODE_MEDIA_NEXT_TRACK: return 0x99;
    case SDL_SCANCODE_MEDIA_PREVIOUS_TRACK: return 0x90;
    case SDL_SCANCODE_MEDIA_STOP: return 0xA4;
    case SDL_SCANCODE_MEDIA_PLAY_PAUSE: return 0xA2;
    case SDL_SCANCODE_MEDIA_SELECT: return 0xED;
    case SDL_SCANCODE_AC_SEARCH: return 0xE5;
    case SDL_SCANCODE_AC_HOME: return 0xB2;
    case SDL_SCANCODE_AC_BACK: return 0xEA;
    case SDL_SCANCODE_AC_FORWARD: return 0xE9;
    case SDL_SCANCODE_AC_STOP: return 0xE8;
    case SDL_SCANCODE_AC_REFRESH: return 0xE7;
    case SDL_SCANCODE_AC_BOOKMARKS: return 0xE6;
    case SDL_SCANCODE_SLEEP: return 0xDF;
    case SDL_SCANCODE_WAKE: return 0xE3;
    case SDL_SCANCODE_PRINTSCREEN: return 0xB7;
    case SDL_SCANCODE_SCROLLLOCK: return 0x46;
    case SDL_SCANCODE_PAUSE: return 0xC5;
    case SDL_SCANCODE_INSERT: return 0xD2;
    case SDL_SCANCODE_HOME: return 0xC7;
    case SDL_SCANCODE_PAGEUP: return 0xC9;
    case SDL_SCANCODE_DELETE: return 0xD3;
    case SDL_SCANCODE_END: return 0xCF;
    case SDL_SCANCODE_PAGEDOWN: return 0xD1;
    case SDL_SCANCODE_RIGHT: return 0xCD;
    case SDL_SCANCODE_LEFT: return 0xCB;
    case SDL_SCANCODE_DOWN: return 0xD0;
    case SDL_SCANCODE_UP: return 0xC8;
    case SDL_SCANCODE_NUMLOCKCLEAR: return 0x45;
    case SDL_SCANCODE_KP_DIVIDE: return 0xB5;
    case SDL_SCANCODE_KP_MULTIPLY: return 0x37;
    case SDL_SCANCODE_KP_MINUS: return 0x4A;
    case SDL_SCANCODE_KP_PLUS: return 0x4E;
    case SDL_SCANCODE_KP_ENTER: return 0x9C;
    case SDL_SCANCODE_KP_1: return 0x4F;
    case SDL_SCANCODE_KP_2: return 0x50;
    case SDL_SCANCODE_KP_3: return 0x51;
    case SDL_SCANCODE_KP_4: return 0x4B;
    case SDL_SCANCODE_KP_5: return 0x4C;
    case SDL_SCANCODE_KP_6: return 0x4D;
    case SDL_SCANCODE_KP_7: return 0x47;
    case SDL_SCANCODE_KP_8: return 0x48;
    case SDL_SCANCODE_KP_9: return 0x49;
    case SDL_SCANCODE_KP_0: return 0x52;
    case SDL_SCANCODE_KP_PERIOD: return 0x53;
    case SDL_SCANCODE_KP_EQUALS:
    case SDL_SCANCODE_KP_EQUALSAS400: return 0x8D;
    case SDL_SCANCODE_LCTRL: return 0x1D;
    case SDL_SCANCODE_LSHIFT: return 0x2A;
    case SDL_SCANCODE_LALT: return 0x38;
    case SDL_SCANCODE_LGUI: return 0xDB;
    case SDL_SCANCODE_RCTRL: return 0x9D;
    case SDL_SCANCODE_RSHIFT: return 0x36;
    case SDL_SCANCODE_RALT: return 0xB8;
    case SDL_SCANCODE_RGUI: return 0xDC;
    case SDL_SCANCODE_APPLICATION: return 0xDD;
    case SDL_SCANCODE_MUTE: return 0xA0;
    case SDL_SCANCODE_VOLUMEUP: return 0xB0;
    case SDL_SCANCODE_VOLUMEDOWN: return 0xAE;
    case SDL_SCANCODE_POWER: return 0xDE;
    default: return 0;
    }
}

u32 vk_from_sdl(SDL_Keycode key) {
    if (key >= SDLK_A && key <= SDLK_Z)
        return (u32)(key - SDLK_A + 'A');
    if (key >= SDLK_0 && key <= SDLK_9)
        return (u32)(key - SDLK_0 + '0');
    switch (key) {
    case SDLK_RETURN: return 0x0D;
    case SDLK_ESCAPE: return 0x1B;
    case SDLK_SPACE: return 0x20;
    case SDLK_BACKSPACE: return 0x08;
    case SDLK_TAB: return 0x09;
    case SDLK_LEFT: return 0x25;
    case SDLK_UP: return 0x26;
    case SDLK_RIGHT: return 0x27;
    case SDLK_DOWN: return 0x28;
    case SDLK_DELETE: return 0x2E;
    case SDLK_HOME: return 0x24;
    case SDLK_END: return 0x23;
    case SDLK_PAGEUP: return 0x21;
    case SDLK_PAGEDOWN: return 0x22;
    case SDLK_LSHIFT:
    case SDLK_RSHIFT: return 0x10;
    case SDLK_LCTRL:
    case SDLK_RCTRL: return 0x11;
    case SDLK_LALT:
    case SDLK_RALT: return 0x12;
    case SDLK_CAPSLOCK: return 0x14;
    case SDLK_PAUSE: return 0x13;
    case SDLK_PRINTSCREEN: return 0x2C;
    case SDLK_INSERT: return 0x2D;
    case SDLK_NUMLOCKCLEAR: return 0x90;
    case SDLK_SCROLLLOCK: return 0x91;
    case SDLK_LGUI: return 0x5B;
    case SDLK_RGUI: return 0x5C;
    case SDLK_APPLICATION: return 0x5D;
    case SDLK_KP_0: return 0x60;
    case SDLK_KP_1: return 0x61;
    case SDLK_KP_2: return 0x62;
    case SDLK_KP_3: return 0x63;
    case SDLK_KP_4: return 0x64;
    case SDLK_KP_5: return 0x65;
    case SDLK_KP_6: return 0x66;
    case SDLK_KP_7: return 0x67;
    case SDLK_KP_8: return 0x68;
    case SDLK_KP_9: return 0x69;
    case SDLK_KP_MULTIPLY: return 0x6A;
    case SDLK_KP_PLUS: return 0x6B;
    case SDLK_KP_ENTER: return 0x0D;
    case SDLK_KP_MINUS: return 0x6D;
    case SDLK_KP_DECIMAL: return 0x6E;
    case SDLK_KP_DIVIDE: return 0x6F;
    case SDLK_MINUS: return 0xBD;
    case SDLK_EQUALS: return 0xBB;
    case SDLK_LEFTBRACKET: return 0xDB;
    case SDLK_RIGHTBRACKET: return 0xDD;
    case SDLK_SEMICOLON: return 0xBA;
    case SDLK_APOSTROPHE: return 0xDE;
    case SDLK_GRAVE: return 0xC0;
    case SDLK_BACKSLASH: return 0xDC;
    case SDLK_COMMA: return 0xBC;
    case SDLK_PERIOD: return 0xBE;
    case SDLK_SLASH: return 0xBF;
    case SDLK_F1: case SDLK_F2: case SDLK_F3: case SDLK_F4:
    case SDLK_F5: case SDLK_F6: case SDLK_F7: case SDLK_F8:
    case SDLK_F9: case SDLK_F10: case SDLK_F11: case SDLK_F12:
        return (u32)(0x70 + (key - SDLK_F1));
    case SDLK_F13: case SDLK_F14: case SDLK_F15: case SDLK_F16:
    case SDLK_F17: case SDLK_F18: case SDLK_F19: case SDLK_F20:
    case SDLK_F21: case SDLK_F22: case SDLK_F23: case SDLK_F24:
        return (u32)(0x7C + (key - SDLK_F13));
    case SDLK_HELP: return 0x2F;
    case SDLK_MENU: return 0x5D;
    case SDLK_CLEAR: return 0x0C;
    case SDLK_SELECT: return 0x29;
    case SDLK_EXECUTE: return 0x2B;
    case SDLK_STOP: return 0x13;
    case SDLK_AGAIN: return 0x2F;
    case SDLK_UNDO: return 0x5A;
    case SDLK_KP_EQUALS: return 0x92;
    case SDLK_EXCLAIM: return '1';
    case SDLK_AT: return '2';
    case SDLK_HASH: return '3';
    case SDLK_DOLLAR: return '4';
    case SDLK_PERCENT: return '5';
    case SDLK_CARET: return '6';
    case SDLK_AMPERSAND: return '7';
    case SDLK_ASTERISK: return '8';
    case SDLK_LEFTPAREN: return '9';
    case SDLK_RIGHTPAREN: return '0';
    case SDLK_COLON: return 0xBA;
    case SDLK_LESS: return 0xBC;
    case SDLK_GREATER: return 0xBE;
    case SDLK_QUESTION: return 0xBF;
    case SDLK_LEFTBRACE: return 0xDB;
    case SDLK_PIPE: return 0xDC;
    case SDLK_RIGHTBRACE: return 0xDD;
    case SDLK_TILDE: return 0xC0;
    case SDLK_UNDERSCORE: return 0xBD;
    case SDLK_DBLAPOSTROPHE: return 0xDE;
    case SDLK_PLUS: return 0xBB;
    case SDLK_KP_COMMA: return 0x6E;
    case SDLK_KP_TAB: return 0x09;
    case SDLK_KP_BACKSPACE: return 0x08;
    case SDLK_KP_LEFTPAREN: return '9';
    case SDLK_KP_RIGHTPAREN: return '0';
    case SDLK_MUTE: return 0xAD;
    case SDLK_VOLUMEUP: return 0xAF;
    case SDLK_VOLUMEDOWN: return 0xAE;
    case SDLK_MEDIA_NEXT_TRACK: return 0xB0;
    case SDLK_MEDIA_PREVIOUS_TRACK: return 0xB1;
    case SDLK_MEDIA_STOP: return 0xB2;
    case SDLK_MEDIA_PLAY_PAUSE: return 0xB3;
    case SDLK_MEDIA_SELECT: return 0xB5;
    case SDLK_AC_BACK: return 0xA6;
    case SDLK_AC_FORWARD: return 0xA7;
    case SDLK_AC_REFRESH: return 0xA8;
    case SDLK_AC_STOP: return 0xA9;
    case SDLK_AC_SEARCH: return 0xAA;
    case SDLK_AC_BOOKMARKS: return 0xAB;
    case SDLK_AC_HOME: return 0xAC;
    case SDLK_SLEEP: return 0x5F;
    case SDLK_POWER: return 0x5E;
    default:
        // SDL reports keys it has no Windows equivalent for with an extended or
        // scancode-masked keycode (>= 0x20000000). Passing that through as a
        // virtual key would make the guest index its key tables out of bounds.
        return 0;
    }
}

// Left/right-specific virtual keys (VK_LSHIFT..VK_RMENU). Windows reports
// both the generic (VK_SHIFT) and the side-specific state; polling games use
// either form.
u32 vk_state_from_sdl(SDL_Keycode key) {
    switch (key) {
    case SDLK_LSHIFT: return 0xA0;
    case SDLK_RSHIFT: return 0xA1;
    case SDLK_LCTRL: return 0xA2;
    case SDLK_RCTRL: return 0xA3;
    case SDLK_LALT: return 0xA4;
    case SDLK_RALT: return 0xA5;
    default: return 0;
    }
}

// --- Active keyboard layout ----------------------------------------------
//
// Scancodes/DIK codes name a physical key; SDL keycodes describe what that key
// produces on the active layout. Windows' ToUnicode, MapVirtualKey and
// GetKeyNameText all answer in layout terms, so the input layer resolves keys
// through the same scancode -> keycode map SDL builds from the host layout.
//
// SDL's layout queries are not thread safe, so the table is built on the SDL
// (main) thread on layout/focus changes and guest threads read it under a
// lock.



KeyboardLayout g_layout;
mew4g_mutex_t g_layout_lock = MEW4G_MUTEX_INITIALIZER;

static bool layout_keycode_printable(SDL_Keycode k) {
    if (k < 0x20 || (k & SDLK_SCANCODE_MASK))
        return false;
    if (k > 0x10FFFF || (k >= 0xD800 && k <= 0xDFFF))
        return false;
    return true;
}

usize utf8_encode_codepoint(u32 cp, char* out, usize cap) {
    if (cp < 0x80) {
        if (cap < 1)
            return 0;
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        if (cap < 2)
            return 0;
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        if (cap < 3)
            return 0;
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    if (cap < 4)
        return 0;
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

void layout_refresh(void) {
    if (!ui_bridge_is_main_thread())
        return;
    KeyboardLayout next = {};
    next.ready = true;
    for (u32 i = 0; i < 256; i++)
        next.dik_to_scancode[i] = 0xFFFF;
    for (u32 sc = 0; sc < SDL_SCANCODE_COUNT; sc++) {
        SDL_Scancode s = (SDL_Scancode)sc;
        next.key[kLayoutPlain][sc] = SDL_GetKeyFromScancode(s, SDL_KMOD_NONE, false);
        next.key[kLayoutShift][sc] = SDL_GetKeyFromScancode(s, SDL_KMOD_SHIFT, false);
        next.key[kLayoutAltGr][sc] = SDL_GetKeyFromScancode(s, SDL_KMOD_MODE, false);
        next.key[kLayoutShiftAltGr][sc] =
            SDL_GetKeyFromScancode(s, SDL_KMOD_SHIFT | SDL_KMOD_MODE, false);
        u8 dik = dik_from_scancode(s);
        if (dik && next.dik_to_scancode[dik] == 0xFFFF)
            next.dik_to_scancode[dik] = (u16)sc;
    }
    // Reverse virtual-key map: which physical key produces each VK on this
    // layout. Unextended make codes take precedence (numeric keypad vs the
    // navigation block that shares the same scan codes).
    for (u32 pass = 0; pass < 2; pass++) {
        for (u32 sc = 0; sc < SDL_SCANCODE_COUNT; sc++) {
            u8 dik = dik_from_scancode((SDL_Scancode)sc);
            if (!dik || ((dik & 0x80) != 0) != (pass == 1))
                continue;
            u32 vk = vk_from_sdl(next.key[kLayoutPlain][sc]);
            if (vk >= 256)
                continue;
            u32* table = pass == 1 ? next.vk_to_dik_ex : next.vk_to_dik;
            if (!table[vk])
                table[vk] = dik;
        }
    }
    mew4g_mutex_lock(&g_layout_lock);
    g_layout = next;
    mew4g_mutex_unlock(&g_layout_lock);
}

// Resolve a DIK to the keycode it produces under the given modifier state.
static bool layout_keycode_for_dik(u32 dik, const u8* state, SDL_Keycode* out) {
    SDL_Keycode kc = 0;
    mew4g_mutex_lock(&g_layout_lock);
    u16 sc = g_layout.dik_to_scancode[dik & 0xFF];
    if (g_layout.ready && sc != 0xFFFF) {
        bool shift = state && (state[0x10] & 0x80); // VK_SHIFT
        bool caps = state && (state[0x14] & 0x01);  // VK_CAPITAL toggle
        // Windows folds AltGr into Ctrl+Alt, so either form selects it.
        bool altgr = state && ((state[0xA5] & 0x80) ||
                               ((state[0x12] & 0x80) && (state[0x11] & 0x80)));
        u32 variant = (shift ? kLayoutShift : kLayoutPlain) |
                      (altgr ? kLayoutAltGr : 0);
        kc = g_layout.key[variant][sc];
        SDL_Keycode base = g_layout.key[kLayoutPlain][sc];
        if (base >= 'a' && base <= 'z' && caps && !altgr)
            kc = g_layout.key[variant ^ kLayoutShift][sc];
    }
    mew4g_mutex_unlock(&g_layout_lock);
    if (kc)
        *out = kc;
    return kc != 0;
}

bool layout_char_for_dik(u32 dik, const u8* state, u32* ch) {
    SDL_Keycode kc = 0;
    if (!layout_keycode_for_dik(dik, state, &kc) || !layout_keycode_printable(kc))
        return false;
    *ch = (u32)kc;
    return true;
}

u32 layout_vk_to_dik(u32 vk, bool extended) {
    u32 dik = 0;
    if (vk < 256) {
        mew4g_mutex_lock(&g_layout_lock);
        if (g_layout.ready)
            dik = extended ? g_layout.vk_to_dik_ex[vk] : g_layout.vk_to_dik[vk];
        mew4g_mutex_unlock(&g_layout_lock);
    }
    return dik;
}

u32 layout_dik_to_vk(u32 dik) {
    SDL_Keycode kc = 0;
    if (!layout_keycode_for_dik(dik, nullptr, &kc))
        return 0;
    return vk_from_sdl(kc);
}

u32 layout_vk_to_char(u32 vk) {
    // The unshifted character for the key that produces this VK.
    u32 dik = layout_vk_to_dik(vk, false);
    SDL_Keycode kc = 0;
    if (dik && layout_keycode_for_dik(dik, nullptr, &kc) &&
        layout_keycode_printable(kc))
        return (u32)kc;
    return 0;
}




