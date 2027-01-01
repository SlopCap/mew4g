#include "internal.h"
#include "bridge/gfx_backend.h"

u32 MEW4GAPI MonitorFromWindow(u32 hwnd, u32 flags) { (void)hwnd; (void)flags; return 1; }
u32 MEW4GAPI MonitorFromRect(const RECT* rect, u32 flags) { (void)rect; (void)flags; return 1; }
u32 MEW4GAPI MonitorFromPoint(i32 x, i32 y, u32 flags) { (void)x; (void)y; (void)flags; return 1; }

// MONITORINFOEX is a variable-size structure: callers may pass either a
// MONITORINFO (cbSize == sizeof(MONITORINFO)) or a MONITORINFOEX. The szDevice
// tail must only be written for the latter, otherwise the 32 bytes overflow a
// plain MONITORINFO on the caller's stack (Call of Juarez: Gunslinger passes
// MONITORINFO and had its saved EBP/return address overwritten by the device
// name, returning to a null address).
BOOL MEW4GAPI GetMonitorInfoA(u32 monitor, MONITORINFOEXA_* info) {
    (void)monitor;
    if (!info || info->mi.cbSize < sizeof(MONITORINFO_))
        return FALSE_;
    u32 cb = info->mi.cbSize;
    usize limit = cb < sizeof(MONITORINFOEXA_) ? cb : sizeof(MONITORINFOEXA_);
    i32 w = ui_bridge_display_width();
    i32 h = ui_bridge_display_height();
    memset(info, 0, limit);
    info->mi.cbSize = cb;
    info->mi.rcMonitor.right = w;
    info->mi.rcMonitor.bottom = h;
    info->mi.rcWork.right = w;
    info->mi.rcWork.bottom = h;
    info->mi.dwFlags = 1;
    if (cb >= sizeof(MONITORINFOEXA_))
        strcpy(info->szDevice, "\\\\.\\DISPLAY1");
    return TRUE_;
}

BOOL MEW4GAPI GetMonitorInfoW(u32 monitor, MONITORINFOEXW_* info) {
    (void)monitor;
    if (!info || info->mi.cbSize < sizeof(MONITORINFO_))
        return FALSE_;
    u32 cb = info->mi.cbSize;
    usize limit = cb < sizeof(MONITORINFOEXW_) ? cb : sizeof(MONITORINFOEXW_);
    i32 w = ui_bridge_display_width();
    i32 h = ui_bridge_display_height();
    memset(info, 0, limit);
    info->mi.cbSize = cb;
    info->mi.rcMonitor.right = w;
    info->mi.rcMonitor.bottom = h;
    info->mi.rcWork.right = w;
    info->mi.rcWork.bottom = h;
    info->mi.dwFlags = 1;
    if (cb >= sizeof(MONITORINFOEXW_))
        utf8_to_utf16("\\\\.\\DISPLAY1", -1, info->szDevice, 32);
    return TRUE_;
}

u32 MEW4GAPI SetWindowsHookExW(i32 id, void* proc, u32 inst, u32 thread) {
    (void)inst;
    if (!proc) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    mew4g_mutex_lock(&g_key_hook_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_keyboard_hooks); i++) {
        KeyboardHook* h = &g_keyboard_hooks[i];
        if (h->used)
            continue;
        h->used = true;
        h->handle = kKeyboardHookBase | (i + 1);
        h->id = id;
        h->proc = (u32)(uptr)proc;
        h->thread = thread;
        u32 handle = h->handle;
        mew4g_mutex_unlock(&g_key_hook_lock);
        LOG_DEBUG("user32: SetWindowsHookEx id=%d proc=%08x thread=%u -> %08x", id,
                  (u32)(uptr)proc, thread, handle);
        return handle;
    }
    mew4g_mutex_unlock(&g_key_hook_lock);
    teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return 0;
}

u32 MEW4GAPI SetWindowsHookExA(i32 id, void* proc, u32 inst, u32 thread) {
    return SetWindowsHookExW(id, proc, inst, thread);
}

BOOL MEW4GAPI UnhookWindowsHookEx(u32 hook) {
    mew4g_mutex_lock(&g_key_hook_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_keyboard_hooks); i++) {
        KeyboardHook* h = &g_keyboard_hooks[i];
        if (h->used && h->handle == hook) {
            h->used = false;
            h->proc = 0;
            mew4g_mutex_unlock(&g_key_hook_lock);
            return TRUE_;
        }
    }
    mew4g_mutex_unlock(&g_key_hook_lock);
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return FALSE_;
}

u32 MEW4GAPI CallNextHookEx(u32 hook, i32 code, u32 wp, u32 lp) {
    (void)hook; (void)code; (void)wp; (void)lp;
    return 0;
}



static constexpr const char* kDisplayAdapterName = "\\\\.\\DISPLAY1";
static constexpr const char* kDisplayAdapterString = "Generic Display Adapter";
static constexpr const char* kDisplayAdapterId = "PCI\\VEN_0000&DEV_0000";
static constexpr const char* kDisplayAdapterKey =
    "\\Registry\\Machine\\System\\CurrentControlSet\\Control\\Video";
static constexpr const char* kDisplayMonitorName = "\\\\.\\DISPLAY1\\Monitor0";
static constexpr const char* kDisplayMonitorString = "Generic PnP Monitor";
static constexpr const char* kDisplayMonitorId = "MONITOR\\Default_Monitor";

BOOL MEW4GAPI EnumDisplayDevicesA(const char* device, u32 devnum, DISPLAY_DEVICEA_* info, u32 flags) {
    (void)flags;
    if (!info || info->cb != sizeof(*info)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (devnum != 0)
        return FALSE_;
    bool monitor = device && *device;
    if (monitor && strcasecmp(device, kDisplayAdapterName) != 0)
        return FALSE_;
    memset(info, 0, sizeof(*info));
    info->cb = sizeof(*info);
    strcpy(info->DeviceName, monitor ? kDisplayMonitorName : kDisplayAdapterName);
    strcpy(info->DeviceString, monitor ? kDisplayMonitorString : kDisplayAdapterString);
    info->StateFlags = monitor ? 1u : (1u | 4u); // ACTIVE / ATTACHED_TO_DESKTOP | PRIMARY_DEVICE
    strcpy(info->DeviceID, monitor ? kDisplayMonitorId : kDisplayAdapterId);
    strcpy(info->DeviceKey, kDisplayAdapterKey);
    return TRUE_;
}

BOOL MEW4GAPI EnumDisplayDevicesW(const u16* device, u32 devnum, DISPLAY_DEVICEW_* info, u32 flags) {
    (void)flags;
    if (!info || info->cb != sizeof(*info)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (devnum != 0)
        return FALSE_;
    bool monitor = device && *device;
    if (monitor) {
        char dev_utf8[64];
        utf16_to_utf8(device, -1, dev_utf8, sizeof(dev_utf8));
        if (strcasecmp(dev_utf8, kDisplayAdapterName) != 0)
            return FALSE_;
    }
    memset(info, 0, sizeof(*info));
    info->cb = sizeof(*info);
    utf8_to_utf16(monitor ? kDisplayMonitorName : kDisplayAdapterName, -1, info->DeviceName, 32);
    utf8_to_utf16(monitor ? kDisplayMonitorString : kDisplayAdapterString, -1,
                  info->DeviceString, 128);
    info->StateFlags = monitor ? 1u : (1u | 4u); // ACTIVE / ATTACHED_TO_DESKTOP | PRIMARY_DEVICE
    utf8_to_utf16(monitor ? kDisplayMonitorId : kDisplayAdapterId, -1, info->DeviceID, 128);
    utf8_to_utf16(kDisplayAdapterKey, -1, info->DeviceKey, 128);
    return TRUE_;
}



static_assert(sizeof(DEVMODEW_) == 220, "DEVMODEW layout");
static_assert(sizeof(DEVMODEA_) == 156, "DEVMODEA layout");


// WineD3D enumerates display modes through these. The runtime only ever shows
// windows on the primary display, so one list is enough.
static bool display_mode_info(i32 mode, i32* w, i32* h, i32* refresh, i32* bpp) {
    if (mode == ENUM_CURRENT_SETTINGS && g_display_mode.active &&
        g_display_mode.w > 0 && g_display_mode.h > 0) {
        *w = g_display_mode.w;
        *h = g_display_mode.h;
#if MEW4G_FORCE_60HZ_MODES
        *refresh = 60;
#else
        *refresh = g_display_mode.refresh > 0 ? g_display_mode.refresh : 60;
#endif
        *bpp = 32;
        return true;
    }
    if (mode == ENUM_CURRENT_SETTINGS || mode == ENUM_REGISTRY_SETTINGS) {
        *w = ui_bridge_display_width();
        *h = ui_bridge_display_height();
        *refresh = 60;
        *bpp = 32;
        return *w > 0 && *h > 0;
    }
    if (mode < 0)
        return false;
    if (ui_bridge_display_mode(mode, w, h, refresh, bpp))
        return true;
    // No fullscreen mode list (SDL not up yet): expose the desktop mode as a
    // single entry so callers still see a usable display.
    if (mode == 0) {
        *w = ui_bridge_display_width();
        *h = ui_bridge_display_height();
        *refresh = 60;
        *bpp = 32;
        return *w > 0 && *h > 0;
    }
    return false;
}

static void fill_devmode_w(i32 w, i32 h, i32 refresh, i32 bpp, DEVMODEW_* dm) {
    memset(dm, 0, sizeof(*dm));
    dm->dmSize = sizeof(*dm);
    dm->dmFields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT |
                   DM_DISPLAYFLAGS | DM_DISPLAYFREQUENCY;
    dm->dmBitsPerPel = (u32)bpp;
    dm->dmPelsWidth = (u32)w;
    dm->dmPelsHeight = (u32)h;
    dm->dmDisplayFrequency = (u32)refresh;
    utf8_to_utf16("mew4g", -1, dm->dmDeviceName, 32);
    utf8_to_utf16("mew4g", -1, dm->dmFormName, 32);
}

BOOL MEW4GAPI EnumDisplaySettingsExW(const u16* device, i32 mode, DEVMODEW_* dm, u32 flags) {
    (void)device;
    (void)flags;
    if (!dm || (dm->dmSize != 0 && dm->dmSize < sizeof(DEVMODEW_)))
        return FALSE_;
    i32 w = 0, h = 0, refresh = 60, bpp = 32;
    if (!display_mode_info(mode, &w, &h, &refresh, &bpp))
        return FALSE_;
    fill_devmode_w(w, h, refresh, bpp, dm);
    return TRUE_;
}

BOOL MEW4GAPI EnumDisplaySettingsW(const u16* device, i32 mode, DEVMODEW_* dm) {
    return EnumDisplaySettingsExW(device, mode, dm, 0);
}

BOOL MEW4GAPI EnumDisplaySettingsExA(const char* device, i32 mode, DEVMODEA_* dm, u32 flags) {
    (void)device;
    (void)flags;
    if (!dm)
        return FALSE_;
    // dmSize is the caller's buffer size. A smaller non-zero value would make
    // the fixed-layout write below overflow it; zero is tolerated for the many
    // callers that skip initializing the size.
    if (dm->dmSize && dm->dmSize < sizeof(*dm)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    i32 w = 0, h = 0, refresh = 60, bpp = 32;
    if (!display_mode_info(mode, &w, &h, &refresh, &bpp))
        return FALSE_;
    memset(dm, 0, sizeof(*dm));
    dm->dmSize = sizeof(*dm);
    dm->dmFields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT |
                   DM_DISPLAYFLAGS | DM_DISPLAYFREQUENCY;
    dm->dmBitsPerPel = (u32)bpp;
    dm->dmPelsWidth = (u32)w;
    dm->dmPelsHeight = (u32)h;
    dm->dmDisplayFrequency = (u32)refresh;
    strcpy(dm->dmDeviceName, "mew4g");
    strcpy(dm->dmFormName, "mew4g");
    return TRUE_;
}

BOOL MEW4GAPI EnumDisplaySettingsA(const char* device, i32 mode, DEVMODEA_* dm) {
    return EnumDisplaySettingsExA(device, mode, dm, 0);
}

static void set_display_mode_common(bool clear, i32 mode_w, i32 mode_h, bool has_h, i32 refresh) {
    if (clear) {
        mew4g_mutex_lock(&g_window_lock);
        bool was_active = g_display_mode.active;
        __atomic_store_n(&g_display_mode.active, false, __ATOMIC_RELEASE);
        g_display_mode.w = g_display_mode.h = g_display_mode.refresh = 0;
        mew4g_mutex_unlock(&g_window_lock);
        apply_display_mode_client_size(false, 0, 0);
        if (was_active)
            disable_fullscreen_all();
        sync_all_windows();
        return;
    }
    mew4g_mutex_lock(&g_window_lock);
    if (!has_h)
        mode_h = g_display_mode.h;
    if (!g_display_mode.active || g_display_mode.w != mode_w || g_display_mode.h != mode_h)
        g_display_mode_changed_ns = time_monotonic_ns();
    g_display_mode.w = mode_w;
    g_display_mode.h = mode_h;
    g_display_mode.refresh = refresh;
    __atomic_store_n(&g_display_mode.active, true, __ATOMIC_RELEASE);
    mew4g_mutex_unlock(&g_window_lock);
    LOG_DEBUG("user32: ChangeDisplaySettings %dx%d @%d", mode_w, mode_h, refresh);
    apply_display_mode_client_size(true, mode_w, mode_h);
    sync_all_windows();
}

static void set_display_mode(const DEVMODEW_* dm, u32 flags) {
    // CDS_FULLSCREEN only marks a temporary mode; Windows still applies the
    // requested width/height without it. Games use ChangeDisplaySettings(dm, 0)
    // to restore a resolution saved in their config, so gating on the flag made
    // those settings silently fail to take effect at startup.
    (void)flags;
    bool clear = !dm || !(dm->dmFields & DM_PELSWIDTH) || !dm->dmPelsWidth;
    bool has_h = dm && (dm->dmFields & DM_PELSHEIGHT) && dm->dmPelsHeight;
    set_display_mode_common(clear, dm ? (i32)dm->dmPelsWidth : 0,
                            dm ? (i32)dm->dmPelsHeight : 0, has_h,
                            dm ? (i32)dm->dmDisplayFrequency : 0);
}

static void set_display_mode(const DEVMODEA_* dm, u32 flags) {
    (void)flags;
    bool clear = !dm || !(dm->dmFields & DM_PELSWIDTH) || !dm->dmPelsWidth;
    bool has_h = dm && (dm->dmFields & DM_PELSHEIGHT) && dm->dmPelsHeight;
    set_display_mode_common(clear, dm ? (i32)dm->dmPelsWidth : 0,
                            dm ? (i32)dm->dmPelsHeight : 0, has_h,
                            dm ? (i32)dm->dmDisplayFrequency : 0);
}

// The runtime has a single display: remember the requested mode and switch
// the game window to desktop fullscreen (or back to the desktop when dm is
// NULL, which is how the guest restores the original mode). The monitor mode
// itself is never changed.
i32 MEW4GAPI ChangeDisplaySettingsExW(const u16* device, DEVMODEW_* dm, u32 hwnd,
                                      u32 flags, void* param) {
    (void)device; (void)hwnd; (void)param;
    if (flags & 0x00000002u) // CDS_TEST
        return 0;
    set_display_mode(dm, flags);
    return 0; // DISP_CHANGE_SUCCESSFUL
}

i32 MEW4GAPI ChangeDisplaySettingsExA(const char* device, DEVMODEA_* dm, u32 hwnd,
                                      u32 flags, void* param) {
    (void)device; (void)hwnd; (void)param;
    if (flags & 0x00000002u) // CDS_TEST
        return 0;
    set_display_mode(dm, flags);
    return 0;
}

i32 MEW4GAPI ChangeDisplaySettingsW(DEVMODEW_* dm, u32 flags) {
    return ChangeDisplaySettingsExW(nullptr, dm, 0, flags, nullptr);
}

i32 MEW4GAPI ChangeDisplaySettingsA(DEVMODEA_* dm, u32 flags) {
    return ChangeDisplaySettingsExA(nullptr, dm, 0, flags, nullptr);
}

u32 g_double_click_time = 500;

void set_double_click_time(u32 ms) {
    __atomic_store_n(&g_double_click_time, !ms ? 500 : ms > 5000 ? 5000 : ms,
                     __ATOMIC_RELAXED);
}

BOOL MEW4GAPI SystemParametersInfoA(u32 action, u32 param, void* value, u32 winini) {
    (void)winini;
    if (action == 0x0020) { // SPI_SETDOUBLECLICKTIME
        set_double_click_time(param);
        return TRUE_;
    }
    if (!value)
        return TRUE_;
    if (action == 0x0030) { // SPI_GETWORKAREA
        // The hardcoded 1536x864 work area disagreed with SM_CXSCREEN /
        // SM_CYSCREEN, so games that centred a window on the work area put it
        // somewhere else than the display they then enumerated.
        RECT* r = (RECT*)value;
        r->left = 0; r->top = 0;
        r->right = ui_bridge_display_width();
        r->bottom = ui_bridge_display_height();
        return TRUE_;
    }
    if (action == 0x0010 || action == 0x0072) { // SPI_GETSCREENSAVEACTIVE / SPI_GETSCREENSAVERRUNNING
        *(u32*)value = 0;
        return TRUE_;
    }
    if (action == 0x0068) { // SPI_GETWHEELSCROLLLINES
        *(u32*)value = 3;
        return TRUE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI SystemParametersInfoW(u32 action, u32 param, void* value, u32 winini) {
    return SystemParametersInfoA(action, param, value, winini);
}

void* user32_get_sdl_window(u32 hwnd) {
    Window* w = window_from_handle(hwnd);
    return w ? (void*)w->sdl : nullptr;
}

// Called by the D3D/DXGI swap chain after a frame was presented. Windows are
// created hidden so an unpainted white/black window never appears; this is the
// point where the guest's ShowWindow intent becomes real.
// Show a window that was created hidden once its first real frame exists.
// Called both just before the first D3D present (so the surface/swap chain is
// created for a mapped, settled window) and right after it (idempotent).
static void show_window_on_first_frame(u32 hwnd) {
    Window* w = window_from_handle(hwnd);
    if (!w || !w->sdl || w->software || !w->visible)
        return;
    if (w->sdl_shown)
        return;
    w->sdl_shown = ui_bridge_present_window(w->sdl);
}

extern "C" void mew4g_window_before_present(u32 hwnd) {
    show_window_on_first_frame(hwnd);
}

extern "C" void mew4g_frame_presented(u32 hwnd) {
    show_window_on_first_frame(hwnd);
#ifdef MEW4G_DXGL
    // dxgl presents through the WGL swap path, which applies the shared
    // frame limiter in wgl_present().
    if (!gfx_backend_is_opengl())
#endif
        frame_limit_wait();
}

bool user32_get_backbuffer(u32 hwnd, void** pixels, i32* w, i32* h) {
    Window* win = window_from_handle(hwnd);
    if (!win)
        return false;
    if (win->w <= 0 || win->h <= 0)
        return false;
    if (!win->backbuffer || win->back_w != win->w || win->back_h != win->h) {
        free(win->backbuffer);
        win->backbuffer = (u32*)calloc((usize)win->w * (usize)win->h, 4);
        if (!win->backbuffer)
            return false;
        win->back_w = win->w;
        win->back_h = win->h;
        LOG_DEBUG("user32: backbuffer %p %dx%d", win->backbuffer, win->w, win->h);
    }
    if (pixels)
        *pixels = win->backbuffer;
    if (w)
        *w = win->w;
    if (h)
        *h = win->h;
    return true;
}

void user32_present_gdi_window(u32 hwnd) {
    Window* win = window_from_handle(hwnd);
    if (!win || !win->sdl || !win->backbuffer || !win->software)
        return;
    ui_bridge_present_pixels(win->sdl, win->backbuffer, win->back_w, win->back_h);
}

static bool mouse_vk_down(i32 vk) {
    switch (vk) {
    case 1: return g_mouse_buttons[0] != 0; // VK_LBUTTON
    case 2: return g_mouse_buttons[1] != 0; // VK_RBUTTON
    case 4: return g_mouse_buttons[2] != 0; // VK_MBUTTON
    case 5: return g_mouse_buttons[3] != 0; // VK_XBUTTON1
    case 6: return g_mouse_buttons[4] != 0; // VK_XBUTTON2
    default: return false;
    }
}

i16 MEW4GAPI GetAsyncKeyState(i32 vk) {
    if (vk < 0 || vk >= 256)
        return 0;
    // Asynchronous: this reflects the physical device, not this thread's
    // message queue, so it is updated as soon as SDL reports the transition.
    mew4g_mutex_lock(&g_input_lock);
    bool down = g_key_down[vk] != 0;
    // VK_SHIFT/CONTROL/MENU report the combined state of either side.
    if (vk == 0x10)
        down = down || g_key_down[0xA0] || g_key_down[0xA1];
    else if (vk == 0x11)
        down = down || g_key_down[0xA2] || g_key_down[0xA3];
    else if (vk == 0x12)
        down = down || g_key_down[0xA4] || g_key_down[0xA5];
    u8 pressed = g_key_pressed[vk];
    g_key_pressed[vk] = 0;
    bool mouse_down = mouse_vk_down(vk);
    mew4g_mutex_unlock(&g_input_lock);
    i16 result = 0;
    if (down || mouse_down)
        result |= (i16)0x8000;
    if (pressed)
        result |= 1;
    return result;
}

i16 MEW4GAPI GetKeyState(i32 vk) {
    if (vk < 0 || vk >= 256)
        return 0;
    // Windows returns the queue state byte sign-extended: down = 0xFF80,
    // toggled = 0x0001, both = 0xFF81. The high byte therefore has bit 7
    // set, which is what a lot of games actually test (Rayman Origins does
    // GetKeyState(vk) & 0x80), while bit 15 remains the documented "down".
    mew4g_mutex_lock(&g_input_lock);
    bool down = g_key_queue[vk] || mouse_vk_down(vk);
    // VK_SHIFT/CONTROL/MENU report the combined state of either side.
    if (vk == 0x10)
        down = down || g_key_queue[0xA0] || g_key_queue[0xA1];
    else if (vk == 0x11)
        down = down || g_key_queue[0xA2] || g_key_queue[0xA3];
    else if (vk == 0x12)
        down = down || g_key_queue[0xA4] || g_key_queue[0xA5];
    u8 state = (u8)((down ? 0x80 : 0) | (g_key_toggle[vk] ? 0x01 : 0));
    mew4g_mutex_unlock(&g_input_lock);
    return (i16)(signed char)state;
}

i32 MEW4GAPI ToUnicode(u32 vk, u32 scan, const u8* state, u16* buf, i32 cch, u32 flags) {
    (void)flags;
    if (!buf || cch <= 0)
        return 0;
    // DirectInput games can reconstruct a VK state array from scan codes.
    // MAPVK_VSC_TO_VK collapses right Alt to VK_MENU, losing the distinction
    // that identifies AltGr on layouts such as Italian. Recover it only when
    // the caller actually reports Alt down and the physical right Alt is held.
    u8 adjusted_state[256];
    if (state && (state[0x12] & 0x80) && !(state[0xA5] & 0x80)) {
        mew4g_mutex_lock(&g_input_lock);
        bool right_alt = g_dik_state[0xB8] != 0;
        mew4g_mutex_unlock(&g_input_lock);
        if (right_alt) {
            memcpy(adjusted_state, state, sizeof(adjusted_state));
            adjusted_state[0xA5] |= 0x80;
            state = adjusted_state;
        }
    }
    bool shift = state && (state[0x10] & 0x80); // VK_SHIFT
    bool caps = state && (state[0x14] & 0x01);  // VK_CAPITAL toggle
    bool ctrl = state && (state[0x11] & 0x80);  // VK_CONTROL
    bool alt = state && (state[0x12] & 0x80);   // VK_MENU
    bool altgr = state && ((state[0xA5] & 0x80) || (alt && ctrl));
    u16 ch = 0;
    u32 layout_ch = 0;
    // Prefer the scan code: it names the physical key, while the VK is already
    // the layout's interpretation. The fixed tables below stay as a fallback
    // for callers that pass no scan code or before SDL has reported a layout.
    if (scan && layout_char_for_dik(scan, state, &layout_ch) && layout_ch <= 0xFFFF) {
        ch = (u16)layout_ch;
    } else if (vk >= 'A' && vk <= 'Z') {
        ch = (u16)((shift ^ caps) ? vk : vk + 32);
    } else if (vk >= '0' && vk <= '9') {
        static const char shifted[] = ")!@#$%^&*(";
        ch = (u16)(shift ? shifted[vk - '0'] : vk);
    } else if (vk >= 0x60 && vk <= 0x69) {
        ch = (u16)('0' + (vk - 0x60)); // VK_NUMPAD0..9
    } else {
        switch (vk) {
        case 0x20: ch = ' '; break;
        case 0x0D: ch = '\r'; break;
        case 0x09: ch = '\t'; break;
        case 0x08: ch = 0x08; break;
        case 0x1B: ch = 0x1B; break;
        case 0x6A: ch = '*'; break;
        case 0x6B: ch = '+'; break;
        case 0x6D: ch = '-'; break;
        case 0x6E: ch = '.'; break;
        case 0x6F: ch = '/'; break;
        case 0xBA: ch = shift ? ':' : ';'; break;
        case 0xBB: ch = shift ? '+' : '='; break;
        case 0xBC: ch = shift ? '<' : ','; break;
        case 0xBD: ch = shift ? '_' : '-'; break;
        case 0xBE: ch = shift ? '>' : '.'; break;
        case 0xBF: ch = shift ? '?' : '/'; break;
        case 0xC0: ch = shift ? '~' : '`'; break;
        case 0xDB: ch = shift ? '{' : '['; break;
        case 0xDC: ch = shift ? '|' : '\\'; break;
        case 0xDD: ch = shift ? '}' : ']'; break;
        case 0xDE: ch = shift ? '"' : '\''; break;
        default: break;
        }
    }
    if (!ch)
        return 0;
    if (ctrl && !altgr) {
        // Windows reports ASCII control characters for Ctrl+letter.
        if (ch >= 'a' && ch <= 'z')
            ch = (u16)(ch - 'a' + 1);
        else if (ch >= 'A' && ch <= 'Z')
            ch = (u16)(ch - 'A' + 1);
        else if (ch == ' ')
            ch = 0x20;
        else
            return 0;
    }
    if (alt && !altgr) {
        // Alt+key belongs to the menu system; Windows returns no character.
        return 0;
    }
    buf[0] = ch;
    return 1;
}

i32 MEW4GAPI ToUnicodeEx(u32 vk, u32 scan, const u8* state, u16* buf, i32 cch,
                        u32 flags, u32 layout) {
    (void)layout;
    return ToUnicode(vk, scan, state, buf, cch, flags);
}

BOOL MEW4GAPI GetKeyboardState(u8* state) {
    if (!state)
        return FALSE_;
    mew4g_mutex_lock(&g_input_lock);
    for (u32 i = 0; i < 256; i++)
        state[i] = (u8)((g_key_queue[i] ? 0x80 : 0) | (g_key_toggle[i] ? 0x01 : 0));
    // The generic modifier keys mirror either side, like GetKeyState above.
    static const u8 pairs[3][2] = {{0xA0, 0xA1}, {0xA2, 0xA3}, {0xA4, 0xA5}};
    static const u8 generic[3] = {0x10, 0x11, 0x12};
    for (u32 i = 0; i < 3; i++) {
        if (state[pairs[i][0]] & 0x80 || state[pairs[i][1]] & 0x80)
            state[generic[i]] |= 0x80;
    }
    // The mouse buttons live in the same virtual-key state table on Windows.
    static const u8 mouse_vks[5] = {1, 2, 4, 5, 6}; // L, R, M, X1, X2
    for (u32 i = 0; i < 5; i++) {
        if (g_mouse_buttons[i])
            state[mouse_vks[i]] |= 0x80;
    }
    mew4g_mutex_unlock(&g_input_lock);
    return TRUE_;
}

BOOL MEW4GAPI SetKeyboardState(const u8* state) {
    if (!state)
        return FALSE_;
    // This sets the calling thread's queue state, not the physical key state:
    // GetKeyState then reports it, while GetAsyncKeyState keeps following SDL.
    mew4g_mutex_lock(&g_input_lock);
    for (u32 i = 0; i < 256; i++) {
        g_key_queue[i] = (state[i] & 0x80) ? 1 : 0;
        g_key_toggle[i] = (state[i] & 0x01) ? 1 : 0;
    }
    mew4g_mutex_unlock(&g_input_lock);
    return TRUE_;
}

BOOL MEW4GAPI GetCursorPos(POINT* pt) {
    if (!pt)
        return FALSE_;
    flush_cursor_visibility();
    cursor_get_pos(&pt->x, &pt->y);
    return TRUE_;
}

// tagCURSORINFO as the 32-bit Windows headers declare it.

BOOL MEW4GAPI GetCursorInfo(CursorInfo_* ci) {
    if (!ci || ci->cbSize < sizeof(CursorInfo_))
        return FALSE_;
    // UE3's viewport uses this to decide whether the cursor still has to be
    // hidden when it captures the mouse.
    ci->flags = cursor_is_visible() ? 0x00000001 : 0;
    ci->hCursor = __atomic_load_n(&g_cursor_handle, __ATOMIC_RELAXED);
    cursor_get_pos(&ci->x, &ci->y);
    return TRUE_;
}

ClipEntry_ g_clip_data[64];
mew4g_mutex_t g_clipboard_lock = MEW4G_MUTEX_INITIALIZER;
// Window passed to OpenClipboard, reported by GetOpenClipboardWindow.
u32 g_open_clipboard_window;
u32 g_clipboard_thread;

BOOL MEW4GAPI OpenClipboard(u32 hwnd) {
    mew4g_mutex_lock(&g_clipboard_lock);
    bool available = !g_clipboard_thread;
    if (available) {
        g_clipboard_thread = guest_thread_current_id();
        g_open_clipboard_window = hwnd;
    }
    mew4g_mutex_unlock(&g_clipboard_lock);
    if (!available) teb_set_last_error(ERROR_ACCESS_DENIED);
    return available ? TRUE_ : FALSE_;
}
BOOL MEW4GAPI CloseClipboard(void) {
    mew4g_mutex_lock(&g_clipboard_lock);
    bool owned = g_clipboard_thread && g_clipboard_thread == guest_thread_current_id();
    if (owned) {
        g_clipboard_thread = 0;
        g_open_clipboard_window = 0;
    }
    mew4g_mutex_unlock(&g_clipboard_lock);
    if (!owned) teb_set_last_error(ERROR_CLIPBOARD_NOT_OPEN_);
    return owned ? TRUE_ : FALSE_;
}
BOOL MEW4GAPI EmptyClipboard(void) {
    mew4g_mutex_lock(&g_clipboard_lock);
    bool owned = g_clipboard_thread && g_clipboard_thread == guest_thread_current_id();
    if (owned) memset(g_clip_data, 0, sizeof(g_clip_data));
    mew4g_mutex_unlock(&g_clipboard_lock);
    if (!owned) teb_set_last_error(ERROR_CLIPBOARD_NOT_OPEN_);
    return owned ? TRUE_ : FALSE_;
}

// Registered clipboard formats get stable ids in the 0xC000..0xFFFF range.
ClipboardFormatName g_clipboard_formats[64];
u32 g_clipboard_format_count = 0;
u32 g_next_clipboard_format = 0xC000;

u32 MEW4GAPI RegisterClipboardFormatA(const char* name) {
    if (!name || !name[0]) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    for (u32 i = 0; i < g_clipboard_format_count; i++) {
        if (strcasecmp(g_clipboard_formats[i].name, name) == 0)
            return g_clipboard_formats[i].id;
    }
    if (g_clipboard_format_count >= ARRAY_SIZE(g_clipboard_formats)) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    ClipboardFormatName* f = &g_clipboard_formats[g_clipboard_format_count++];
    strncpy(f->name, name, sizeof(f->name) - 1);
    f->name[sizeof(f->name) - 1] = 0;
    f->id = g_next_clipboard_format++;
    return f->id;
}

u32 MEW4GAPI RegisterClipboardFormatW(const u16* name) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    char utf8[256];
    utf16_to_utf8(name, -1, utf8, sizeof(utf8));
    return RegisterClipboardFormatA(utf8);
}

u32 MEW4GAPI SetActiveWindow(u32 hwnd) {
    // All focus getters (GetFocus/GetActiveWindow/GetForegroundWindow) share
    // g_focus_hwnd; keeping a second static here made SetActiveWindow invisible
    // to them and left stale focus state behind.
    u32 old = __atomic_exchange_n(&g_focus_hwnd.value, hwnd, __ATOMIC_RELAXED);
    Window* w = window_from_handle(hwnd);
    if (w && w->sdl && w->visible)
        ui_bridge_focus_window(w->sdl);
    return old;
}
RECT g_clip_rect = {};
bool g_clip_active = false;
// The clip rect is the guest's client area, i.e. its whole screen. It is
// re-derived from the window instead of being frozen in guest coordinates,
// which shrink (or stay stale) when the presentation resolution changes.
bool g_clip_covers_client = false;

// Snapshot of window geometry/SDL handle copied under g_window_lock so guest
// input paths never dereference a raw Window* after releasing g_window_lock
// (where DestroyWindow + user32_release_pending_windows could free it).

static void fill_window_snapshot_locked(const Window* w, WindowInputSnapshot* out) {
    out->sdl = w->sdl;
    out->cx = client_x(w);
    out->cy = client_y(w);
    out->w = w->w;
    out->h = w->h;
    out->fullscreen = window_fullscreen_active(w);
    out->guest_fullscreen = w->guest_fullscreen;
}

static bool snapshot_window(const Window* w, WindowInputSnapshot* out) {
    if (!w || !out)
        return false;
    mew4g_mutex_lock(&g_window_lock);
    bool found = false;
    for (u32 i = 0; i < g_window_count; i++) {
        if (g_windows[i] == w) {
            fill_window_snapshot_locked(w, out);
            found = true;
            break;
        }
    }
    mew4g_mutex_unlock(&g_window_lock);
    return found;
}

static bool snapshot_game_window(WindowInputSnapshot* out) {
    if (!out)
        return false;
    mew4g_mutex_lock(&g_window_lock);
    Window* found = nullptr;
    for (u32 i = 0; i < g_window_count; i++) {
        Window* w = g_windows[i];
        if (w && w->sdl) {
            found = w;
            if (w->visible)
                break;
        }
    }
    if (found)
        fill_window_snapshot_locked(found, out);
    mew4g_mutex_unlock(&g_window_lock);
    return found != nullptr;
}

static bool snapshot_window_for_warp(i32 x, i32 y, WindowInputSnapshot* out) {
    if (!out)
        return false;
    u32 focus = (u32)g_focus_hwnd;
    mew4g_mutex_lock(&g_window_lock);
    Window* found = nullptr;
    for (u32 i = g_window_count; i-- > 0;) {
        Window* w = g_windows[i];
        if (!w || !w->sdl || !w->visible || w->parent)
            continue;
        if (x >= client_x(w) && x < client_x(w) + w->w &&
            y >= client_y(w) && y < client_y(w) + w->h) {
            found = w;
            break;
        }
    }
    if (!found && focus) {
        for (u32 i = 0; i < g_window_count; i++) {
            if (g_windows[i] && g_windows[i]->handle == focus && g_windows[i]->sdl) {
                found = g_windows[i];
                break;
            }
        }
    }
    if (!found) {
        for (u32 i = 0; i < g_window_count; i++) {
            Window* w = g_windows[i];
            if (w && w->sdl) {
                found = w;
                if (w->visible)
                    break;
            }
        }
    }
    if (found)
        fill_window_snapshot_locked(found, out);
    mew4g_mutex_unlock(&g_window_lock);
    return found != nullptr;
}

// SDL input uses logical window coordinates, while the guest uses its client
// resolution. Compute the same pixel-space presentation rectangle as WGL/DXVK.

static void* mouse_transform_main(void* p) {
    MouseTransform* t = (MouseTransform*)p;
    if (!t->window || !ui_bridge_window_alive(t->window))
        return nullptr;
    int lw = 0, lh = 0, pw = 0, ph = 0;
    if (!SDL_GetWindowSize(t->window, &lw, &lh) ||
        !SDL_GetWindowSizeInPixels(t->window, &pw, &ph) ||
        lw <= 0 || lh <= 0 || pw <= 0 || ph <= 0)
        return nullptr;
    i32 x = 0, y = 0, width = pw, height = ph;
    if (t->fullscreen &&
        MEW4G_FULLSCREEN_SCALING == MEW4G_FULLSCREEN_SCALING_LETTERBOX &&
        t->guest_w > 0 && t->guest_h > 0) {
        if ((i64)t->guest_w * ph > (i64)pw * t->guest_h)
            height = (i32)((i64)pw * t->guest_h / t->guest_w);
        else if ((i64)t->guest_w * ph < (i64)pw * t->guest_h)
            width = (i32)((i64)ph * t->guest_w / t->guest_h);
        x = (pw - width) / 2;
        y = (ph - height) / 2;
    }
    t->x = (float)x * lw / pw;
    t->y = (float)y * lh / ph;
    t->w = (float)width * lw / pw;
    t->h = (float)height * lh / ph;
    t->window_w = lw;
    t->window_h = lh;
    return nullptr;
}

static MouseTransform mouse_transform_snap(const WindowInputSnapshot* s) {
    // The guest's own fullscreen intent decides the letterbox transform: SDL
    // only sets its fullscreen flag once the compositor completes the
    // transition, and the presentation path already scales from the first
    // frame. Use s->fullscreen so DXVK fullscreen (w->fullscreen_sized),
    // WineD3D fullscreen (w->guest_fullscreen), and ChangeDisplaySettings
    // (g_display_mode.active) all get the pillarbox/letterbox transform.
    MouseTransform t = {s ? s->sdl : nullptr, s ? s->w : 0, s ? s->h : 0,
                        0, 0, (float)(s ? s->w : 0), (float)(s ? s->h : 0),
                        s ? s->w : 0, s ? s->h : 0,
                        s ? s->fullscreen : g_display_mode.active};
    if (t.window)
        ui_bridge_call(mouse_transform_main, &t);
    return t;
}

static void mouse_host_to_guest_snap(const WindowInputSnapshot* s, float* x, float* y) {
    if (!s || s->w <= 0 || s->h <= 0)
        return;
    MouseTransform t = mouse_transform_snap(s);
    if (t.w > 0 && t.h > 0) {
        *x = (*x - t.x) * s->w / t.w;
        *y = (*y - t.y) * s->h / t.h;
        if (*x < 0) *x = 0;
        if (*y < 0) *y = 0;
        if (*x >= s->w) *x = (float)(s->w - 1);
        if (*y >= s->h) *y = (float)(s->h - 1);
    }
}

void mouse_host_to_guest(Window* w, float* x, float* y) {
    WindowInputSnapshot s;
    if (!snapshot_window(w, &s))
        return;
    mouse_host_to_guest_snap(&s, x, y);
}

// The guest cursor is stored in guest pixels, so a new client size leaves it
// pointing at the wrong place until the pointer moves. Re-derive it from the
// host pointer (which has not moved) so GetCursorPos is already correct.
// Relative mode keeps a virtual position instead, which the deltas own.
void sync_cursor_from_host(Window* w) {
    if (__atomic_load_n(&g_mouse_relative, __ATOMIC_ACQUIRE))
        return;
    WindowInputSnapshot s;
    if (!snapshot_window(w, &s) || !s.sdl)
        return;
    float x = 0, y = 0;
    if (!ui_bridge_mouse_position(s.sdl, &x, &y))
        return;
    mouse_host_to_guest_snap(&s, &x, &y);
    cursor_set_pos((i32)SDL_lroundf(x) + s.cx, (i32)SDL_lroundf(y) + s.cy);
}

static void mouse_guest_to_host_snap(const WindowInputSnapshot* s, float* x, float* y) {
    if (!s || s->w <= 0 || s->h <= 0)
        return;
    MouseTransform t = mouse_transform_snap(s);
    *x = t.x + *x * t.w / s->w;
    *y = t.y + *y * t.h / s->h;
}

// Does the guest's clip rect confine the pointer to its client area (or the
// screen it believes it owns) rather than to a sub-rectangle of it? UE3 clips
// to GetClientRect(), which is the whole guest screen by definition.
static bool clip_covers_client_snap(const WindowInputSnapshot* s, const RECT* r) {
    if (!s || !r)
        return false;
    return r->left <= s->cx + 1 && r->top <= s->cy + 1 &&
           r->right >= s->cx + s->w - 1 && r->bottom >= s->cy + s->h - 1;
}

// Guest clip rects are screen-relative; SDL's barrier is window-relative.
static void apply_cursor_clip_snap(const WindowInputSnapshot* s) {
    if (!s || !s->sdl || s->w <= 0 || s->h <= 0)
        return;
    bool relative = __atomic_load_n(&g_mouse_relative, __ATOMIC_ACQUIRE);
    mew4g_mutex_lock(&g_input_lock);
    bool clip_active = g_clip_active;
    bool clip_covers = g_clip_covers_client;
    RECT clip_rect = g_clip_rect;
    mew4g_mutex_unlock(&g_input_lock);
    // A fullscreen guest owns the whole display, and desktop fullscreen keeps
    // the monitor's mode, so the pointer can reach the desktop or another
    // monitor while the guest still reads it as its screen. During relative
    // mouselook, clip it back to the guest's resolution by hand.
    // The barrier belongs to relative mouselook only: it keeps the parked
    // pointer from wandering while the guest reads unbounded deltas. In
    // absolute mode the pointer is the user's own cursor (menus, cursor-driven
    // aiming) and maps across the whole scaled image, so it must be left alone
    // - SDL relative mode is what confines a pointer, and it is off here.
    if (!relative || (!s->fullscreen && !clip_active)) {
        ui_bridge_set_mouse_rect(s->sdl, 0, 0, 0, 0, false);
        return;
    }
    MouseTransform t = mouse_transform_snap(s);
    // A clip that covers the guest's client area means "the whole screen" to
    // the guest, and an inactive clip in fullscreen means the same. Map that
    // onto the presented image: the guest's client rect is the whole display
    // from its point of view, and the letterbox bars are outside the
    // resolution it renders. The rect follows the window and resolution
    // across changes instead of staying at the size it had when it was set.
    if (!clip_active || clip_covers) {
        if (!t.fullscreen) {
            // Windowed relative mouselook parks the pointer anywhere in the
            // window, bars included.
            t.x = 0;
            t.y = 0;
            t.w = (float)t.window_w;
            t.h = (float)t.window_h;
        }
        ui_bridge_set_mouse_rect(s->sdl, (i32)SDL_lroundf(t.x),
                                 (i32)SDL_lroundf(t.y),
                                 (i32)SDL_lroundf(t.x + t.w),
                                 (i32)SDL_lroundf(t.y + t.h), true);
        return;
    }
    float left = (float)clip_rect.left;
    float top = (float)clip_rect.top;
    float right = (float)clip_rect.right;
    float bottom = (float)clip_rect.bottom;
    left = t.x + (left - s->cx) * t.w / s->w;
    top = t.y + (top - s->cy) * t.h / s->h;
    right = t.x + (right - s->cx) * t.w / s->w;
    bottom = t.y + (bottom - s->cy) * t.h / s->h;
    ui_bridge_set_mouse_rect(s->sdl, (i32)left, (i32)top,
                             (i32)right, (i32)bottom, true);
}

void apply_cursor_clip(Window* w) {
    WindowInputSnapshot s;
    if (!snapshot_window(w, &s))
        return;
    apply_cursor_clip_snap(&s);
}

// Drop the manual barrier outright. Anything that takes the window out from
// under the user - focus loss, minimization, hiding, teardown - uses this, so a
// rect derived from a state the window no longer has can never keep the real
// cursor confined somewhere the user cannot see or click. The next
// apply_cursor_clip re-derives the barrier from the state that follows.
void release_cursor_clip(Window* w) {
    WindowInputSnapshot s;
    if (snapshot_window(w, &s) && s.sdl)
        ui_bridge_set_mouse_rect(s.sdl, 0, 0, 0, 0, false);
}

// Move the host pointer to a guest screen point so the next absolute motion
// event agrees with SetCursorPos instead of snapping back to the old position.
void warp_cursor(i32 x, i32 y) {
    WindowInputSnapshot s;
    if (!snapshot_window_for_warp(x, y, &s) || !s.sdl)
        return;
    float hx = (float)(x - s.cx), hy = (float)(y - s.cy);
    mouse_guest_to_host_snap(&s, &hx, &hy);
    ui_bridge_warp_mouse(s.sdl, (i32)SDL_lroundf(hx), (i32)SDL_lroundf(hy));
    apply_cursor_clip_snap(&s);
}

// UE3 clips the cursor to the client rect exactly while it has captured the
// mouse (gameplay) and passes NULL every frame otherwise (menus). That is the
// authoritative "use relative mouse" signal: SDL relative mode freezes the
// absolute position, which the UI cursor needs in menus.
// Mirror's Edge hides the OS cursor for the whole session and draws its own
// (menus included), so cursor visibility is not a menu/gameplay signal. All
// this does is track the clip rect for GetClipCursor: relative mode is driven
// by the DirectInput mouse device instead.
static void set_cursor_clip(const RECT* r) {
    bool active = r != nullptr;
    WindowInputSnapshot s;
    bool have_win = snapshot_game_window(&s);
    bool covers = (r && have_win) ? clip_covers_client_snap(&s, r) : false;
    mew4g_mutex_lock(&g_input_lock);
    if (r) {
        g_clip_rect = *r;
        g_clip_covers_client = covers;
    } else {
        g_clip_covers_client = false;
    }
    bool changed = (active != g_clip_active);
    g_clip_active = active;
    mew4g_mutex_unlock(&g_input_lock);
    if (changed)
        LOG_DEBUG("user32: cursor clip %s", active ? "on" : "off");
    if (have_win)
        apply_cursor_clip_snap(&s);
}

BOOL MEW4GAPI GetClipCursor(RECT* r) {
    if (!r) return FALSE_;
    mew4g_mutex_lock(&g_input_lock);
    bool active = g_clip_active;
    bool covers = g_clip_covers_client;
    RECT rect = g_clip_rect;
    mew4g_mutex_unlock(&g_input_lock);
    if (active && covers) {
        // The caller clipped to its own client area: report the current one so
        // it does not have to re-clip after a resolution or window change.
        WindowInputSnapshot s;
        if (snapshot_game_window(&s)) {
            r->left = s.cx;
            r->top = s.cy;
            r->right = s.cx + s.w;
            r->bottom = s.cy + s.h;
        } else {
            *r = rect;
        }
    } else if (active) {
        *r = rect;
    } else {
        r->left = 0;
        r->top = 0;
        r->right = (LONG)ui_bridge_display_width();
        r->bottom = (LONG)ui_bridge_display_height();
    }
    return TRUE_;
}
BOOL MEW4GAPI SetClipCursor(const RECT* r) {
    if (r && !is_guest_range(r, sizeof(RECT))) {
        teb_set_last_error(0x57); // ERROR_INVALID_PARAMETER
        return FALSE_;
    }
    set_cursor_clip(r);
    return TRUE_;
}

BOOL MEW4GAPI ClipCursor(const RECT* r) {
    if (r) {
        // Validate the guest pointer before reading the rectangle through it.
        if (!is_guest_range(r, sizeof(RECT))) {
            teb_set_last_error(0x57); // ERROR_INVALID_PARAMETER
            return FALSE_;
        }
        static u32 n = 0;
        if (n < 20) {
            LOG_DEBUG("user32: ClipCursor(%ld,%ld,%ld,%ld)", (long)r->left, (long)r->top,
                      (long)r->right, (long)r->bottom);
            n++;
        }
        if (r->right <= r->left || r->bottom <= r->top)
            return FALSE_;
    }
    set_cursor_clip(r);
    return TRUE_;
}

extern "C" BOOL MEW4GAPI ShowWindow(u32 hwnd, i32 cmd);

BOOL MEW4GAPI ShowWindowAsync(u32 hwnd, i32 cmd) {
    return ShowWindow(hwnd, cmd);
}

BOOL MEW4GAPI AllowSetForegroundWindow(u32 pid) {
    (void)pid;
    return TRUE_;
}

BOOL MEW4GAPI LockSetForegroundWindow(u32 lock) {
    (void)lock;
    return TRUE_;
}

void MEW4GAPI SwitchToThisWindow(u32 hwnd, BOOL alt_tab) {
    (void)alt_tab;
    if (hwnd) {
        ShowWindow(hwnd, SW_RESTORE);
        SetForegroundWindow(hwnd);
    }
}

BOOL MEW4GAPI SetCursorPos(i32 x, i32 y) {
    flush_cursor_visibility();
    cursor_set_pos(x, y);
    warp_cursor(x, y);
    return TRUE_;
}

u32 MEW4GAPI SetCapture(u32 hwnd) {
    u32 old = __atomic_exchange_n(&g_capture_hwnd.value, hwnd, __ATOMIC_RELAXED);
    LOG_DEBUG("user32: SetCapture(%08x)", hwnd);
    // The window losing capture is told about it, like Windows does.
    if (old && old != hwnd && window_from_handle(old))
        SendMessageA(old, WM_CAPTURECHANGED, 0, hwnd);
    return old;
}

BOOL MEW4GAPI ReleaseCapture(void) {
    LOG_DEBUG("user32: ReleaseCapture()");
    u32 old = g_capture_hwnd;
    g_capture_hwnd = 0;
    if (old && window_from_handle(old))
        SendMessageA(old, WM_CAPTURECHANGED, 0, 0);
    return TRUE_;
}

u32 MEW4GAPI GetCapture(void) {
    return g_capture_hwnd;
}

u32 MEW4GAPI SetFocus(u32 hwnd) {
    u32 old = __atomic_exchange_n(&g_focus_hwnd.value, hwnd, __ATOMIC_RELAXED);
    if (old == hwnd)
        return old;
    if (old && window_from_handle(old))
        SendMessageA(old, WM_KILLFOCUS, hwnd, 0);
    if (hwnd && window_from_handle(hwnd))
        SendMessageA(hwnd, WM_SETFOCUS, old, 0);
    return old;
}

u32 MEW4GAPI GetFocus(void) {
    return g_focus_hwnd;
}

i32 MEW4GAPI ShowCursor(BOOL show) {
    i32 count = __atomic_add_fetch(&g_cursor_show, show ? 1 : -1, __ATOMIC_ACQ_REL);
    {
        static u32 n = 0;
        if (__atomic_fetch_add(&n, 1, __ATOMIC_RELAXED) < 40)
            LOG_DEBUG("user32: ShowCursor(%d) -> %d", show ? 1 : 0, count);
    }
    // Defer the SDL visibility/relative-mode sync until the next message pump
    // or cursor position query. Win32 has no getter for the display count, so
    // games commonly probe/clamp it with ShowCursor(FALSE) immediately followed
    // by ShowCursor(TRUE); applying each call synchronously would flicker the
    // cursor and transiently enter relative mode (recentering the pointer).
    mark_cursor_visibility_dirty();
    return count;
}

u32 MEW4GAPI GetDoubleClickTime(void) {
    return __atomic_load_n(&g_double_click_time, __ATOMIC_RELAXED);
}


u32 MEW4GAPI GetKeyboardLayout(u32 thread_id) {
    (void)thread_id;
    return kKeyboardLayout;
}

u32 MEW4GAPI LoadKeyboardLayoutA(const char* id, u32 flags) {
    (void)id;
    (void)flags;
    return kKeyboardLayout;
}

u32 MEW4GAPI LoadKeyboardLayoutW(const u16* id, u32 flags) {
    (void)id;
    (void)flags;
    return kKeyboardLayout;
}

BOOL MEW4GAPI UnloadKeyboardLayout(u32 hkl) {
    (void)hkl;
    return TRUE_; // the sole layout stays available
}

u32 MEW4GAPI ActivateKeyboardLayout(u32 hkl, u32 flags) {
    (void)flags;
    return hkl ? hkl : kKeyboardLayout;
}

i32 MEW4GAPI GetKeyboardLayoutList(i32 count, u32* list) {
    if (list && count > 0)
        list[0] = kKeyboardLayout;
    return 1;
}

BOOL MEW4GAPI GetKeyboardLayoutNameA(char* name) {
    if (!name)
        return FALSE_;
    strcpy(name, "00000409");
    return TRUE_;
}

BOOL MEW4GAPI GetKeyboardLayoutNameW(u16* name) {
    if (!name)
        return FALSE_;
    utf8_to_utf16("00000409", -1, name, 16);
    return TRUE_;
}

// ANSI character walkers. Mew4g exposes a single-byte code page, so the next
// character is the next byte (or a two-byte pair for high-bit leads).
LPSTR MEW4GAPI CharNextExA(u16 codepage, const char* str, u32 flags) {
    (void)codepage;
    (void)flags;
    if (!str || !*str)
        return (LPSTR)str;
    if ((u8)str[0] >= 0x80 && str[1])
        return (LPSTR)(str + 2);
    return (LPSTR)(str + 1);
}

LPSTR MEW4GAPI CharPrevExA(u16 codepage, const char* start, const char* current, u32 flags) {
    (void)codepage;
    (void)flags;
    if (!start || !current || current <= start)
        return (LPSTR)start;
    return (LPSTR)(current - 1);
}

u32 MEW4GAPI GetMessageTime(void) {
    return g_last_msg_time;
}

i32 MEW4GAPI GetMessageExtraInfo(void) {
    return 0;
}

u32 MEW4GAPI GetMessagePos(void) {
    return g_last_msg_pos;
}

BOOL MEW4GAPI ScreenToClient(u32 hwnd, POINT* pt) {
    if (!pt)
        return FALSE_;
    Window* w = window_from_handle(hwnd);
    if (!w) {
        teb_set_last_error(1400); // ERROR_INVALID_WINDOW_HANDLE
        return FALSE_;
    }
    pt->x -= client_x(w);
    pt->y -= client_y(w);
    return TRUE_;
}

BOOL MEW4GAPI ClientToScreen(u32 hwnd, POINT* pt) {
    if (!pt)
        return FALSE_;
    Window* w = window_from_handle(hwnd);
    if (!w) {
        teb_set_last_error(1400); // ERROR_INVALID_WINDOW_HANDLE
        return FALSE_;
    }
    pt->x += client_x(w);
    pt->y += client_y(w);
    return TRUE_;
}

extern "C" i32 MEW4GAPI GetWindowLongA(u32 hwnd, i32 index);
extern "C" i32 MEW4GAPI SetWindowLongA(u32 hwnd, i32 index, i32 value);

BOOL MEW4GAPI IsWindow(u32 hwnd) {
    return window_from_handle(hwnd) ? TRUE_ : FALSE_;
}

extern "C" i32 MEW4GAPI GetSystemMetrics(i32 index);

BOOL MEW4GAPI IsIconic(u32 hwnd) {
    Window* w = window_from_handle(hwnd);
    return (w && w->iconic) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI EnumDisplayMonitors(u32 hdc, const RECT* clip, u32 proc, u32 data) {
    (void)hdc;
    (void)clip;
    if (!proc)
        return FALSE_;
    RECT r = {0, 0, GetSystemMetrics(0), GetSystemMetrics(1)};
    typedef i32(MEW4GAPI *MonitorEnumProc)(u32, u32, const RECT*, u32);
    MonitorEnumProc cb = (MonitorEnumProc)(uptr)proc;
    GuestCallFp fp;
    return cb(1, 0, &r, data) ? TRUE_ : FALSE_;
}

u32 MEW4GAPI GetSystemMenu(u32 hwnd, BOOL revert) {
    (void)hwnd; (void)revert;
    return 1;
}

extern "C" BOOL MEW4GAPI EnableMenuItemA(u32 hmenu, u32 id, u32 enable);

u32 MEW4GAPI EnableMenuItem(u32 menu, u32 item, u32 flags) {
    return (u32)EnableMenuItemA(menu, item, flags);
}

BOOL MEW4GAPI DrawMenuBar(u32 hwnd) {
    (void)hwnd;
    return TRUE_;
}

BOOL MEW4GAPI SetProcessDPIAware(void) {
    return TRUE_;
}

BOOL MEW4GAPI SetProcessDpiAwarenessContext(i32 context) {
    (void)context;
    return TRUE_;
}

u32 MEW4GAPI OpenDesktopA(const char* name, u32 flags, BOOL inherit, u32 access) {
    (void)name; (void)flags; (void)inherit; (void)access;
    return 0;
}

u32 MEW4GAPI OpenDesktopW(const u16* name, u32 flags, BOOL inherit, u32 access) {
    (void)name;
    return OpenDesktopA(nullptr, flags, inherit, access);
}

BOOL MEW4GAPI CloseDesktop(u32 desktop) {
    (void)desktop;
    return TRUE_;
}

BOOL MEW4GAPI EnumDesktopWindows(u32 desktop, u32 proc, u32 param) {
    (void)desktop; (void)proc; (void)param;
    return FALSE_;
}

// Window station object. mew4g runs in a single interactive station ("WinSta0"),
// and titles query its name through GetUserObjectInformation() to tell an
// interactive session from a service one.
u32 g_winsta;
u32 g_desktop;
static int g_winsta_sentinel;
static int g_desktop_sentinel;



u32 MEW4GAPI GetProcessWindowStation(void) {
    mew4g_mutex_lock(&g_window_lock);
    if (!g_winsta)
        g_winsta = handle_alloc(HANDLE_OTHER, &g_winsta_sentinel);
    u32 station = g_winsta;
    mew4g_mutex_unlock(&g_window_lock);
    return station;
}

u32 MEW4GAPI GetThreadDesktop(u32 thread_id) {
    (void)thread_id;
    mew4g_mutex_lock(&g_window_lock);
    if (!g_desktop)
        g_desktop = handle_alloc(HANDLE_OTHER, &g_desktop_sentinel);
    u32 desktop = g_desktop;
    mew4g_mutex_unlock(&g_window_lock);
    return desktop;
}

static const char* user_object_string(u32 obj, i32 index) {
    bool station = obj == g_winsta;
    switch (index) {
    case UOI_NAME:
        return station ? "WinSta0" : "Default";
    case UOI_TYPE:
        return station ? "WindowStation" : "Desktop";
    default:
        return nullptr;
    }
}

static BOOL get_user_object_information(u32 obj, i32 index, void* info, u32 len,
                                        u32* needed, bool wide) {
    if (!obj || (obj != g_winsta && obj != g_desktop)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (index == UOI_FLAGS) {
        const u32 size = (u32)sizeof(UserObjectFlags);
        if (needed)
            *needed = size;
        if (!info || len < size) {
            teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
            return FALSE_;
        }
        UserObjectFlags* flags = (UserObjectFlags*)info;
        flags->inherit = FALSE_;
        flags->reserved = FALSE_;
        flags->flags = obj == g_winsta ? WSF_VISIBLE : 0;
        return TRUE_;
    }
    const char* name = user_object_string(obj, index);
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    // The wide form includes the terminating NUL; missing it made callers
    // allocate a buffer that the copy then reported as too small.
    u32 size = wide ? ((u32)utf8_to_utf16(name, -1, nullptr, 0) + 1u) * (u32)sizeof(u16)
                    : (u32)string_len_a(name) + 1;
    if (needed)
        *needed = size;
    if (!info || len < size) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    if (wide)
        utf8_to_utf16(name, -1, (u16*)info, (i32)(len / sizeof(u16)));
    else
        memcpy(info, name, size);
    return TRUE_;
}

BOOL MEW4GAPI GetUserObjectInformationA(u32 obj, i32 index, void* info, u32 len,
                                        u32* needed) {
    return get_user_object_information(obj, index, info, len, needed, false);
}

BOOL MEW4GAPI GetUserObjectInformationW(u32 obj, i32 index, void* info, u32 len,
                                        u32* needed) {
    return get_user_object_information(obj, index, info, len, needed, true);
}

BOOL MEW4GAPI IsWindowVisible(u32 hwnd) {
    Window* w = window_from_handle(hwnd);
    return w && w->visible ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI EnableWindow(u32 hwnd, BOOL enable) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return FALSE_;
    BOOL was_disabled = !w->enabled ? TRUE_ : FALSE_;
    w->enabled = enable != 0;
    if (w->enabled)
        w->style &= ~0x08000000u; // WS_DISABLED
    else
        w->style |= 0x08000000u;
    return was_disabled;
}

u32 MEW4GAPI GetParent(u32 hwnd) {
    Window* w = window_from_handle(hwnd);
    return w ? w->parent : 0;
}

u32 MEW4GAPI SetParent(u32 hwnd, u32 parent) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return 0;
    u32 old = w->parent;
    w->parent = parent;
    return old;
}

u32 MEW4GAPI GetDesktopWindow(void) {
    return 0;
}

u32 MEW4GAPI GetActiveWindow(void) {
    return foreground_window();
}

BOOL MEW4GAPI SetForegroundWindow(u32 hwnd) {
    Window* w = window_from_handle(hwnd);
    if (w && w->sdl && w->visible) {
        // The window manager may refuse the X focus request, in which case no
        // SDL FOCUS_GAINED event follows. Record the guest's intent here so
        // GetForegroundWindow/GetActiveWindow don't keep reporting the old
        // window (and keep routing input to it).
        g_focus_hwnd = hwnd;
        __atomic_store_n(&g_focus_lost, false, __ATOMIC_RELEASE);
        ui_bridge_focus_window(w->sdl);
    }
    return TRUE_;
}

extern "C" BOOL MEW4GAPI DestroyWindow(u32 hwnd);

u32 MEW4GAPI GetMenu(u32 hwnd) {
    Window* w = window_from_handle(hwnd);
    return w ? w->menu : 0;
}

__thread ModalDialogState* g_modal_dialog;

// Rayman Origins has no dialog class; Windows fails EndDialog for ordinary
// windows, and the game relies on that when its input-device enumeration
// comes up empty. Only destroy a real dialog (#32770).
BOOL MEW4GAPI EndDialog(u32 hwnd, i32 result) {
    Window* w = window_from_handle(hwnd);
    if (!w || strcasecmp(w->class_name, "#32770") != 0)
        return FALSE_;
    for (ModalDialogState* s = g_modal_dialog; s; s = s->previous) {
        if (s->hwnd == hwnd || (!s->hwnd && !s->ended)) {
            s->hwnd = hwnd;
            s->result = result;
            s->ended = true;
            break;
        }
    }
    DestroyWindow(hwnd);
    return TRUE_;
}

BOOL MEW4GAPI EnumWindows(void* proc, u32 lparam) {
    if (!proc) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    typedef BOOL(MEW4GAPI * EnumProc)(u32, u32);
    u32 handles[ARRAY_SIZE(g_windows)];
    u32 count = 0;
    mew4g_mutex_lock(&g_window_lock);
    // EnumWindows only sees top-level windows; child windows are not
    // enumerated (their parent enumerates or queries them directly).
    count = 0;
    for (u32 i = 0; i < g_window_count; i++) {
        if (g_windows[i]->parent == 0)
            handles[count++] = g_windows[i]->handle;
    }
    mew4g_mutex_unlock(&g_window_lock);
    BOOL result = TRUE_;
    for (u32 i = 0; i < count; i++) {
        GuestCallFp fp;
        result = ((EnumProc)(uptr)proc)(handles[i], lparam);
        if (!result)
            break;
    }
    return result;
}

u32 MEW4GAPI FindWindowA(const char* cls, const char* title) {
    const char* cls_name = cls;
    char atom_cls[128];
    if (cls && (uptr)cls <= 0xFFFFu) {
        mew4g_mutex_lock(&g_classes_lock);
        WindowClass* c = find_class_locked(cls);
        if (!c) {
            mew4g_mutex_unlock(&g_classes_lock);
            return 0;
        }
        strncpy(atom_cls, c->name, sizeof(atom_cls) - 1);
        atom_cls[sizeof(atom_cls) - 1] = 0;
        mew4g_mutex_unlock(&g_classes_lock);
        cls_name = atom_cls;
    }
    mew4g_mutex_lock(&g_window_lock);
    u32 found = 0;
    for (u32 i = 0; i < g_window_count; i++) {
        Window* w = g_windows[i];
        if (cls_name && *cls_name && strcasecmp(w->class_name, cls_name) != 0)
            continue;
        if (title && *title && strcasecmp(w->title, title) != 0)
            continue;
        found = w->handle;
        break;
    }
    mew4g_mutex_unlock(&g_window_lock);
    return found;
}

u32 MEW4GAPI FindWindowW(const u16* cls, const u16* title) {
    char c[128], t[256];
    const char* cls_arg = nullptr;
    if (cls) {
        if ((uptr)cls <= 0xFFFFu) {
            cls_arg = (const char*)(uptr)cls;
        } else {
            utf16_to_utf8(cls, -1, c, sizeof(c));
            cls_arg = c;
        }
    }
    const char* title_arg = nullptr;
    if (title) {
        utf16_to_utf8(title, -1, t, sizeof(t));
        title_arg = t;
    }
    return FindWindowA(cls_arg, title_arg);
}

i32 MEW4GAPI GetClassNameA(u32 hwnd, char* buf, i32 cap) {
    Window* w = window_from_handle(hwnd);
    if (!w || !buf || cap <= 0)
        return 0;
    usize n = strlen(w->class_name);
    if (n >= (usize)cap)
        n = (usize)cap - 1;
    memcpy(buf, w->class_name, n);
    buf[n] = 0;
    return (i32)n;
}

i32 MEW4GAPI GetWindowTextW(u32 hwnd, u16* buf, i32 cap) {
    Window* w = window_from_handle(hwnd);
    if (!w || !buf || cap <= 0)
        return 0;
    if (w->wndproc && w->owner_thread == guest_thread_current_id()) {
        if (w->is_unicode)
            return (i32)SendMessageA(hwnd, WM_GETTEXT, (u32)cap, (u32)(uptr)buf);
        char narrow[1024] = {};
        u32 chars = SendMessageA(hwnd, WM_GETTEXT, sizeof(narrow), (u32)(uptr)narrow);
        if (chars >= sizeof(narrow))
            narrow[sizeof(narrow) - 1] = 0;
        utf8_to_utf16(narrow, -1, buf, cap);
        return string_len_w(buf);
    }
    utf8_to_utf16(w->title, -1, buf, cap);
    return string_len_w(buf);
}

u32 MEW4GAPI GetWindowLongW(u32 hwnd, i32 index) {
    return (u32)GetWindowLongA(hwnd, index);
}

u32 MEW4GAPI SetWindowLongW(u32 hwnd, i32 index, u32 value) {
    return (u32)SetWindowLongA(hwnd, index, (i32)value);
}

u32 MEW4GAPI CallWindowProcA(u32 proc, u32 hwnd, u32 msg, u32 wp, u32 lp) {
    if (!proc)
        return 0;
    typedef u32(MEW4GAPI *WndProc)(u32, u32, u32, u32);
    GuestCallFp fp;
    return ((WndProc)(uptr)proc)(hwnd, msg, wp, lp);
}

u32 MEW4GAPI CallWindowProcW(u32 proc, u32 hwnd, u32 msg, u32 wp, u32 lp) {
    return CallWindowProcA(proc, hwnd, msg, wp, lp);
}

// Mirrors the Win32 WINDOWPOS the guest sees in WM_WINDOWPOSCHANGING/CHANGED.

BOOL MEW4GAPI SetWindowPos(u32 hwnd, u32 after, i32 x, i32 y, i32 cx, i32 cy, u32 flags) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return FALSE_;
    // This signature is WineD3D's fullscreen setup / restore, not a generic
    // screen-sized window. Check the PE caller so an application's ordinary
    // SetWindowPos cannot accidentally request fullscreen.
    Module* caller = gfx_backend_is_opengl()
                         ? module_find_containing((u32)(uptr)__builtin_return_address(0))
                         : nullptr;
    bool wined3d = caller && !strcasecmp(caller->name, "wined3d.dll");
    bool setup = wined3d && after == 0xffffffffu && x == 0 && y == 0 &&
                 cx > 0 && cy > 0 && (flags & 0x0020) && (flags & 0x0040) &&
                 !(flags & (0x0001 | 0x0002 | 0x0004));
    bool restore = wined3d && (flags & (0x0020 | 0x0001 | 0x0002 | 0x0004)) ==
                              (0x0020 | 0x0001 | 0x0002 | 0x0004);
    if (setup)
        window_set_wined3d_fullscreen(w, true);
    if (restore) {
        window_set_wined3d_fullscreen(w, false);
        // WineD3D restores the original mode by passing its dimensions rather
        // than NULL. Our emulated mode would otherwise keep SDL fullscreen
        // after the swap chain has returned to windowed mode.
        if (g_display_mode.active)
            set_display_mode((const DEVMODEW_*)nullptr, 0);
    }
    bool fullscreen = window_fullscreen_active(w);
    i32 prev_x = w->x, prev_y = w->y, prev_w = w->w, prev_h = w->h;
    // Let the window procedure see and adjust the requested placement before it
    // is applied, as Windows does through WM_WINDOWPOSCHANGING. Members covered
    // by SWP_NOMOVE/SWP_NOSIZE keep their current values, matching the message.
    RECT cur_frame = window_frame(w);
    WindowPos_ wp{};
    wp.hwnd = hwnd;
    wp.insert_after = after;
    wp.x = (flags & 0x0002) ? w->x : x;
    wp.y = (flags & 0x0002) ? w->y : y;
    wp.cx = (flags & 0x0001) ? w->w + cur_frame.left + cur_frame.right : cx;
    wp.cy = (flags & 0x0001) ? w->h + cur_frame.top + cur_frame.bottom : cy;
    wp.flags = flags;
    // A synchronous cross-thread SendMessage here could deadlock a worker that
    // resizes the window while the owner thread is not pumping, so the
    // notifications are limited to calls on the owning thread.
    bool notify = w->owner_thread == guest_thread_current_id();
    if (notify && !(flags & 0x0400)) { // SWP_NOSENDCHANGING
        SendMessageA(hwnd, WM_WINDOWPOSCHANGING, 0, (u32)(uptr)&wp);
        w = window_from_handle(hwnd);
        if (!w)
            return FALSE_;
        flags = wp.flags;
        x = wp.x;
        y = wp.y;
        cx = wp.cx;
        cy = wp.cy;
    }
    bool move = false;
    bool resize = false;
    if (!(flags & 0x0002)) { // SWP_NOMOVE
        // In fullscreen SDL owns the window position and decorations.
        w->x = x;
        w->y = y;
        if (!fullscreen)
            move = true;
    }
    if (!(flags & 0x0001)) { // SWP_NOSIZE
        if (cx > 0 && cy > 0) {
            // The guest client still follows the requested size in fullscreen:
            // it is the area WineD3D renders and presents at, and the size the
            // GL present path scales the aspect ratio from, while SDL keeps the
            // window itself at the monitor size. Ignoring it left the client at
            // the size the mode was first set with after a resolution change.
            RECT frame = window_frame(w);
            w->w = client_extent(cx, frame.left, frame.right);
            w->h = client_extent(cy, frame.top, frame.bottom);
            if (!fullscreen)
                resize = true;
        }
    }
    if (move)
        ui_bridge_set_window_position(w->sdl, w->x, w->y);
    if (resize)
        ui_bridge_set_window_size(w->sdl, w->w, w->h);
    if (move || resize)
        apply_cursor_clip(w); // SDL's mouse rect is window-relative
    if (flags & (0x0040 | 0x0080)) { // SWP_SHOWWINDOW / SWP_HIDEWINDOW
        mew4g_mutex_lock(&g_window_lock);
        bool was_visible = w->visible;
        bool visible = (flags & 0x0080) == 0;
        w->visible = visible;
        bool defer_hide = !visible && !w->software && w->sdl;
        bool is_software = w->software;
        void* sdl = w->sdl;
        if (visible) {
            w->hide_pending = false;
            w->hide_deadline_ms = 0;
            w->style |= WS_VISIBLE;
            if (!was_visible) {
                w->has_update = true;
                w->update = {0, 0, w->w, w->h};
            }
        } else {
            w->style &= ~WS_VISIBLE;
            if (defer_hide) {
                w->hide_pending = true;
                w->hide_deadline_ms = time_get_tick_count64() + 500;
            } else {
                w->hide_pending = false;
                w->sdl_shown = false;
            }
        }
        mew4g_mutex_unlock(&g_window_lock);
        if (visible || !defer_hide)
            ui_bridge_show_window(sdl, visible);
        if (visible && !was_visible && is_software)
            post_message(hwnd, WM_PAINT, 0, 0);
        if (visible && g_mouse_relative && sdl)
            ui_bridge_set_relative_mouse(sdl, true);
    }
    // Windows applies the position/size and then lets the window procedure see
    // WM_SIZE/WM_MOVE (through WM_WINDOWPOSCHANGED). The SDL resize event is
    // filtered out because w->w/h already match it, so this is the only
    // notification a programmatic resize generates.
    RECT applied_frame = window_frame(w);
    wp.x = w->x;
    wp.y = w->y;
    wp.cx = w->w + applied_frame.left + applied_frame.right;
    wp.cy = w->h + applied_frame.top + applied_frame.bottom;
    wp.flags = flags;
    if (notify) {
        SendMessageA(hwnd, WM_WINDOWPOSCHANGED, 0, (u32)(uptr)&wp);
        w = window_from_handle(hwnd);
        if (!w)
            return TRUE_;
        if (w->w != prev_w || w->h != prev_h) {
            purge_queued_messages(hwnd, WM_SIZE);
            SendMessageA(hwnd, WM_SIZE, 0,
                         (u32)(((u32)w->h << 16) | ((u32)w->w & 0xffff)));
        }
        w = window_from_handle(hwnd);
        if (w && (w->x != prev_x || w->y != prev_y))
            // WM_MOVE carries the client area's top-left corner in screen space.
            SendMessageA(hwnd, WM_MOVE, 0,
                         (u32)(((u32)client_y(w) << 16) | ((u32)client_x(w) & 0xffff)));
    }
    return TRUE_;
}

BOOL MEW4GAPI MoveWindow(u32 hwnd, i32 x, i32 y, i32 w, i32 h, BOOL repaint) {
    (void)repaint;
    return SetWindowPos(hwnd, 0, x, y, w, h, 0);
}

u32 MEW4GAPI GetWindowThreadProcessId(u32 hwnd, u32* pid) {
    Window* w = window_from_handle(hwnd);
    if (!w) {
        teb_set_last_error(ERROR_INVALID_WINDOW_HANDLE);
        return 0;
    }
    if (pid)
        *pid = 1;
    return w->owner_thread ? w->owner_thread : 1;
}

void user32_snapshot_dik(u8 out[256]) {
    if (!out)
        return;
    mew4g_mutex_lock(&g_input_lock);
    memcpy(out, g_dik_state, 256);
    mew4g_mutex_unlock(&g_input_lock);
}

void user32_get_mouse(i32* x, i32* y, u8 buttons[5]) {
    mew4g_mutex_lock(&g_input_lock);
    if (x) *x = g_cursor_x;
    if (y) *y = g_cursor_y;
    if (buttons)
        memcpy(buttons, g_mouse_buttons, 5);
    mew4g_mutex_unlock(&g_input_lock);
}

// Consume the relative motion accumulated since the last call (SDL motion
// deltas, which work past the screen edge in relative-mouse mode).
void user32_take_mouse_delta(i32* dx, i32* dy, i32* dz, u8 buttons[5]) {
    mew4g_mutex_lock(&g_input_lock);
    if (dx) *dx = g_mouse_dx;
    if (dy) *dy = g_mouse_dy;
    if (dz) *dz = g_mouse_wheel_pending;
    // Consume the deltas under the same lock the SDL thread uses to add to
    // them. Clearing the wheel accumulator after unlocking raced with a wheel
    // event landing between this read and the clear, silently dropping a notch.
    g_mouse_dx = 0;
    g_mouse_dy = 0;
    g_mouse_wheel_pending = 0;
    if (buttons)
        memcpy(buttons, g_mouse_buttons, 5);
    mew4g_mutex_unlock(&g_input_lock);
    // Note: g_mouse_dx_acc/g_mouse_dy_acc are deliberately NOT cleared here:
    // their fractional remainder belongs to the next poll, and dropping it
    // silently swallowed slow mouselook.
}

static bool g_dinput_mouse_exclusive = false;

void user32_set_dinput_mouse(bool active) {
    __atomic_store_n(&g_dinput_mouse, active, __ATOMIC_RELAXED);
}

void user32_set_dinput_mouse_exclusive(bool exclusive) {
    if (__atomic_exchange_n(&g_dinput_mouse_exclusive, exclusive, __ATOMIC_ACQ_REL) == exclusive)
        return;
    apply_cursor_visibility();
}

// Windows keeps a per-process cursor display count (ShowCursor) and a current
// cursor (SetCursor); NULL means "no cursor". Games that draw their own pointer
// use those to hide the OS cursor, while others (Just Cause 2 uses SetCursor
// but never ShowCursor) leave it on and rely on the real, moving OS cursor in
// menus. DirectInput DISCL_EXCLUSIVE mouse acquisition also hides the Windows
// system cursor while acquired.
bool cursor_is_visible(void) {
    if (__atomic_load_n(&g_dinput_mouse_exclusive, __ATOMIC_ACQUIRE))
        return false;
    return __atomic_load_n(&g_cursor_show, __ATOMIC_ACQUIRE) >= 0 &&
           __atomic_load_n(&g_cursor_handle, __ATOMIC_ACQUIRE) != 0;
}

// SDL relative mode gives unbounded device deltas but stops moving the
// hardware cursor, so it is only appropriate while the guest has hidden the
// Windows cursor (mouselook). As soon as the guest shows a cursor, switch back
// to absolute mode so menus get a real pointer they can click with.
//
// Cursor visibility alone is the signal, not the presence of a DirectInput or
// Raw Input mouse device: Saints Row 2 reads its camera from GetCursorPos and
// recentres the pointer with SetCursorPos, but never creates a DirectInput
// mouse. Without relative mode that scheme depends on warping the host pointer
// every frame, which Wayland cannot do - the absolute position keeps coming
// back off-centre and the camera spins. Relative mode turns the same recentre
// into a virtual cursor position, so the deltas stay meaningful.
void update_mouse_mode(void) {
    user32_set_mouse_relative(!cursor_is_visible());
}

// A DirectInput mouse makes the guest read unbounded device deltas. Track that
// with SDL relative mode for as long as the Windows cursor stays hidden; the
// cursor state is re-evaluated on every ShowCursor/SetCursor, so games that
// hide the cursor only for gameplay (Just Cause 2) get relative mouselook
// there and a working OS cursor in their menus.
void user32_begin_relative_mouse(void) {
    mew4g_mutex_lock(&g_input_lock);
    g_mouse_wheel_pending = 0;
    // Motion captured before the device was acquired must not be delivered as
    // the first frame of mouselook.
    g_mouse_dx = 0;
    g_mouse_dy = 0;
    g_mouse_dx_acc = 0.0f;
    g_mouse_dy_acc = 0.0f;
    mew4g_mutex_unlock(&g_input_lock);
    user32_set_dinput_mouse(true);
    update_mouse_mode();
}

static bool g_cursor_vis_dirty = false;
static i32 g_applied_cursor_visible = -1; // -1 = uninitialized, 0 = hidden, 1 = visible

void mark_cursor_visibility_dirty(void) {
    __atomic_store_n(&g_cursor_vis_dirty, true, __ATOMIC_RELEASE);
}

void flush_cursor_visibility(void) {
    if (!__atomic_exchange_n(&g_cursor_vis_dirty, false, __ATOMIC_ACQ_REL))
        return;
    apply_cursor_visibility();
}

void apply_cursor_visibility(void) {
    __atomic_store_n(&g_cursor_vis_dirty, false, __ATOMIC_RELEASE);
    bool visible = cursor_is_visible();
    i32 want = visible ? 1 : 0;
    if (__atomic_exchange_n(&g_applied_cursor_visible, want, __ATOMIC_ACQ_REL) != want)
        ui_bridge_set_cursor_visible(visible);
    update_mouse_mode();
}

Window* game_window(void) {
    mew4g_mutex_lock(&g_window_lock);
    Window* found = nullptr;
    for (u32 i = 0; i < g_window_count; i++) {
        Window* w = g_windows[i];
        if (w && w->sdl) {
            found = w;
            if (w->visible)
                break;
        }
    }
    mew4g_mutex_unlock(&g_window_lock);
    return found;
}

bool user32_mouse_is_relative(void) {
    return __atomic_load_n(&g_mouse_relative, __ATOMIC_ACQUIRE);
}

void user32_set_mouse_relative(bool relative) {
    if (__atomic_exchange_n(&g_mouse_relative, relative, __ATOMIC_ACQ_REL) == relative)
        return;
    mew4g_mutex_lock(&g_input_lock);
    g_mouse_dx = 0;
    g_mouse_dy = 0;
    g_mouse_dx_acc = 0.0f;
    g_mouse_dy_acc = 0.0f;
    mew4g_mutex_unlock(&g_input_lock);
    WindowInputSnapshot s;
    bool have_win = snapshot_game_window(&s);
    bool applied = false;
    if (have_win && s.sdl)
        applied = ui_bridge_set_relative_mouse(s.sdl, relative);
    if (relative && have_win) {
        // SDL parks the pointer in the middle of the window in relative mode;
        // start the synthesized screen-space cursor there so the first delta
        // is measured from the middle like the hardware cursor position.
        cursor_set_pos(s.cx + s.w / 2, s.cy + s.h / 2);
    } else if (have_win) {
        // SDL keeps its own cursor state across relative mode entry/exit and
        // hides the pointer while relative. Re-assert what the guest asked for
        // so leaving mouselook cannot leave a menu without its cursor.
        bool visible = cursor_is_visible();
        __atomic_store_n(&g_applied_cursor_visible, visible ? 1 : 0, __ATOMIC_RELEASE);
        ui_bridge_set_cursor_visible(visible);
    }
    LOG_DEBUG("user32: relative mouse %s (window=%p applied=%d)",
              relative ? "on" : "off", have_win ? (void*)s.sdl : nullptr, applied);
    // The clip barrier follows the mode: only relative mouselook keeps the
    // pointer pinned inside the guest's rect.
    if (have_win)
        apply_cursor_clip_snap(&s);
}

// SDL event timestamps are nanoseconds on SDL's monotonic clock; guest tick
// counts are milliseconds on ours. Anchor the two clocks once so a buffered
// event carries the tick it happened at rather than the tick the guest got
// around to reading it. A zero timestamp (input synthesised by mouse_event, or
// an event SDL did not stamp) uses the current tick.
u32 sdl_event_tick(u64 timestamp_ns) {
    static i64 offset_ms = 0;
    static bool have_offset = false;
    if (!timestamp_ns)
        return (u32)time_get_tick_count64();
    if (!have_offset) {
        offset_ms = (i64)time_get_tick_count64() - (i64)SDL_GetTicks();
        have_offset = true;
    }
    return (u32)(offset_ms + (i64)(timestamp_ns / 1000000ull));
}

void user32_push_input_event(u32 kind, u32 ofs, u32 data, u32 time) {
    // Buffering belongs to the DirectInput device that receives the event, so
    // forward it there; dinput8 signals each device's notification event once
    // the event is stored.
    dinput8_queue_event(kind, ofs, data, time);
}

bool user32_register_internal_class(const char* name, u32 wndproc) {
    if (!name || !*name || !wndproc)
        return false;
    mew4g_mutex_lock(&g_classes_lock);
    WindowClass* c = find_class_locked(name);
    if (!c) {
        for (u32 i = 0; i < ARRAY_SIZE(g_classes); i++) {
            if (!g_classes[i].used) {
                c = &g_classes[i];
                break;
            }
        }
    }
    if (!c) {
        mew4g_mutex_unlock(&g_classes_lock);
        return false;
    }
    free(c->cls_extra_bytes);
    memset(c, 0, sizeof(*c));
    c->used = true;
    c->wndproc = wndproc;
    strncpy(c->name, name, sizeof(c->name) - 1);
    utf8_to_utf16(c->name, -1, c->name_w, ARRAY_SIZE(c->name_w));
    mew4g_mutex_unlock(&g_classes_lock);
    return true;
}

extern "C" u32 MEW4GAPI DefWindowProcA(u32 hwnd, u32 msg, u32 wp, u32 lp);

u32 g_control_classes_registered = 0;

void register_standard_classes(void) {
    if (g_control_classes_registered)
        return;
    g_control_classes_registered = 1;
    u32 proc = (u32)(uptr)&DefWindowProcA;
    const char* classes[] = {
        "Button", "Edit", "Static", "ComboBox", "ListBox", "ScrollBar",
        "MDIClient", "SysListView32", "SysTreeView32", "SysTabControl32",
        "ToolbarWindow32", "ReBarWindow32", "SysHeader32", "SysAnimate32",
        "SysMonthCal32", "SysDateTimePick32", "ComboBoxEx32",
        "msctls_statusbar32", "msctls_progress32", "msctls_trackbar32",
        "msctls_updown32", "msctls_hotkey32", "msctls_coolbar32",
        "#32770",
    };
    for (u32 i = 0; i < ARRAY_SIZE(classes); i++)
        user32_register_internal_class(classes[i], proc);
}

u32 MEW4GAPI GetSysColor(i32 index) {
    switch (index) {
    case 0: return 0x00c8c8c8;  // SCROLLBAR
    case 1: return 0x00ffffff;  // BACKGROUND
    case 2: return 0x00c8c8c8;  // ACTIVECAPTION
    case 3: return 0x00c8c8c8;  // INACTIVECAPTION
    case 4: return 0x00c8c8c8;  // MENU
    case 5: return 0x00ffffff;  // WINDOW
    case 6: return 0x00000000;  // WINDOWFRAME
    case 7: return 0x00000000;  // MENUTEXT
    case 8: return 0x00000000;  // WINDOWTEXT
    case 9: return 0x00c8c8c8;  // CAPTIONTEXT
    case 10: return 0x00c8c8c8; // ACTIVEBORDER
    case 11: return 0x00c8c8c8; // INACTIVEBORDER
    case 12: return 0x00c8c8c8; // APPWORKSPACE
    case 13: return 0x00000080; // HIGHLIGHT
    case 14: return 0x00ffffff; // HIGHLIGHTTEXT
    case 15: return 0x00f0f0f0; // BTNFACE
    case 16: return 0x00a0a0a0; // 3DSHADOW
    case 17: return 0x00808080; // GRAYTEXT
    case 18: return 0x00000000; // BTNTEXT
    case 19: return 0x00ffffff; // INACTIVECAPTIONTEXT
    case 20: return 0x00a0a0a0; // 3DHIGHLIGHT
    case 21: return 0x00000000; // 3DDKSHADOW
    case 22: return 0x00c8c8c8; // 3DLIGHT
    case 23: return 0x00000000; // INFOTEXT
    case 24: return 0x00e1ffff; // INFOBK
    default: return 0x00000000;
    }
}

u32 MEW4GAPI GetSysColorBrush(i32 index) {
    (void)index;
    return 0;
}

BOOL MEW4GAPI SetSysColors(i32 count, const i32* indices, const u32* colors) {
    (void)count; (void)indices; (void)colors;
    return TRUE_;
}

u32 MEW4GAPI SetWindowLongPtrA(u32 hwnd, i32 index, u32 value) {
    return SetWindowLongA(hwnd, index, (i32)value);
}

u32 MEW4GAPI GetWindowLongPtrA(u32 hwnd, i32 index) {
    return (u32)GetWindowLongA(hwnd, index);
}

u32 MEW4GAPI SetWindowLongPtrW(u32 hwnd, i32 index, u32 value) {
    return SetWindowLongA(hwnd, index, (i32)value);
}

u32 MEW4GAPI GetWindowLongPtrW(u32 hwnd, i32 index) {
    return (u32)GetWindowLongA(hwnd, index);
}

extern "C" u32 MEW4GAPI WaitForMultipleObjects(u32 count, const u32* handles, BOOL wait_all,
                                            u32 ms);

u32 MEW4GAPI SetTimer(u32 hwnd, u32 id, u32 elapsed, u32 proc) {
    mew4g_mutex_lock(&g_timer_lock);
    if (id == 0)
        id = g_next_timer_id++;
    WinTimer* slot = nullptr;
    for (u32 i = 0; i < ARRAY_SIZE(g_timers); i++) {
        if (g_timers[i].used && g_timers[i].hwnd == hwnd && g_timers[i].id == id) {
            slot = &g_timers[i];
            break;
        }
    }
    if (!slot) {
        for (u32 i = 0; i < ARRAY_SIZE(g_timers); i++) {
            if (!g_timers[i].used) {
                slot = &g_timers[i];
                break;
            }
        }
    }
    if (!slot) {
        mew4g_mutex_unlock(&g_timer_lock);
        return 0;
    }
    u32 interval = elapsed < 10 ? 10 : elapsed;
    slot->used = true;
    slot->hwnd = hwnd;
    slot->id = id;
    slot->interval = interval;
    slot->next = time_get_tick_count64() + interval;
    slot->proc = proc;
    // Window timers belong to the window's thread; hwnd==NULL timers to the
    // thread that called SetTimer. TIMERPROCs run on that thread.
    u32 owner = hwnd ? window_owner_thread(hwnd) : 0;
    slot->owner_thread = owner ? owner : guest_thread_current_id();
    LOG_DEBUG("user32: SetTimer hwnd=%08x id=%u interval=%u", hwnd, id, interval);
    mew4g_mutex_unlock(&g_timer_lock);
    return id;
}

BOOL MEW4GAPI KillTimer(u32 hwnd, u32 id) {
    mew4g_mutex_lock(&g_timer_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_timers); i++) {
        if (g_timers[i].used && g_timers[i].hwnd == hwnd && g_timers[i].id == id) {
            g_timers[i].used = false;
            mew4g_mutex_unlock(&g_timer_lock);
            return TRUE_;
        }
    }
    mew4g_mutex_unlock(&g_timer_lock);
    return FALSE_;
}

void user32_pump_timers(void) {
    u64 now = time_get_tick_count64();
    // Flush deferred 3D-window hides (see ShowWindow / struct Window).
    {
        u32 handles[128];
        void* sdls[128];
        u32 count = 0;
        mew4g_mutex_lock(&g_window_lock);
        for (u32 i = 0; i < g_window_count && count < ARRAY_SIZE(handles); i++) {
            Window* w = g_windows[i];
            if (!w || !w->hide_pending || w->visible || w->destroying ||
                now < w->hide_deadline_ms)
                continue;
            w->hide_pending = false;
            handles[count] = w->handle;
            sdls[count] = w->sdl;
            count++;
        }
        mew4g_mutex_unlock(&g_window_lock);
        for (u32 i = 0; i < count; i++) {
            bool do_hide = false;
            mew4g_mutex_lock(&g_window_lock);
            for (u32 j = 0; j < g_window_count; j++) {
                Window* w = g_windows[j];
                if (w && w->handle == handles[i]) {
                    if (w->sdl == sdls[i] && !w->visible && !w->hide_pending) {
                        w->sdl_shown = false;
                        do_hide = true;
                    }
                    break;
                }
            }
            mew4g_mutex_unlock(&g_window_lock);
            if (do_hide)
                ui_bridge_show_window(sdls[i], false);
        }
    }
    mew4g_mutex_lock(&g_timer_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_timers); i++) {
        WinTimer* t = &g_timers[i];
        if (!t->used || now < t->next)
            continue;
        t->next = now + t->interval;
        // Keep at most one queued timer message per timer.
        mew4g_mutex_lock(&g_msgs.lock);
        bool queued = false;
        for (u32 j = 0; j < g_msgs.count; ++j) {
            QueuedMsg* q = &g_msgs.msgs[(g_msgs.head + j) % ARRAY_SIZE(g_msgs.msgs)];
            if (q->target_thread == t->owner_thread && q->msg.hwnd == t->hwnd &&
                q->msg.message == WM_TIMER && q->msg.wParam == t->id) {
                queued = true; break;
            }
        }
        mew4g_mutex_unlock(&g_msgs.lock);
        if (!queued) queue_message(t->owner_thread, t->hwnd, WM_TIMER, t->id, t->proc);
    }
    mew4g_mutex_unlock(&g_timer_lock);
}

int user32_next_timer_ms(int fallback_ms) {
    u64 now = time_get_tick_count64();
    int best = fallback_ms;
    mew4g_mutex_lock(&g_timer_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_timers); i++) {
        WinTimer* t = &g_timers[i];
        if (!t->used)
            continue;
        int remaining = t->next <= now ? 1 : (int)(t->next - now);
        if (remaining < best)
            best = remaining;
    }
    mew4g_mutex_unlock(&g_timer_lock);
    return best > 0 ? best : 1;
}

extern "C" u32 apc_deliver(void);

static u32 message_queue_type(u32 msg) {
    if (msg >= 0x0100 && msg <= 0x0109) return 0x0001; // QS_KEY
    if (msg == WM_MOUSEMOVE) return 0x0002;
    if ((msg >= 0x0201 && msg <= 0x020e) || msg == WM_MOUSEWHEEL) return 0x0004;
    if (msg == WM_TIMER) return 0x0010;
    if (msg == WM_PAINT) return 0x0020;
    if (msg == WM_INPUT) return 0x0400;
    return 0x0008 | 0x0100; // QS_POSTMESSAGE / QS_ALLPOSTMESSAGE
}

static u32 msg_wait(u32 count, const u32* handles, u32 ms, u32 wake_mask, u32 flags) {
    if (count > 63 || (count && !handles) || (flags & ~7u)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER); return WAIT_FAILED;
    }
    bool all = (flags & 1) != 0;
    u64 start = time_get_tick_count64();
    for (;;) {
        u64 generation = wait_wake_generation();
        if ((flags & 2) && apc_deliver()) return 192;
        dispatch_sent_messages();
        mew4g_mutex_lock(&g_msgs.lock);
        bool message = false;
        u32 self = guest_thread_current_id();
        for (u32 i = 0; i < g_msgs.count; ++i) {
            QueuedMsg* q = &g_msgs.msgs[(g_msgs.head + i) % ARRAY_SIZE(g_msgs.msgs)];
            if (q->target_thread == self && (message_queue_type(q->msg.message) & wake_mask) &&
                ((flags & 4) || !q->seen)) { message = true; break; }
        }
        u32 result = WAIT_TIMEOUT;
        if (count && (!all || message))
            result = WaitForMultipleObjects(count, handles, all, 0);
        if (message && ((!all && result == WAIT_TIMEOUT) || (all && (!count || result != WAIT_TIMEOUT)))) {
            for (u32 i = 0; i < g_msgs.count; ++i) {
                QueuedMsg* q = &g_msgs.msgs[(g_msgs.head + i) % ARRAY_SIZE(g_msgs.msgs)];
                if (q->target_thread == self && (message_queue_type(q->msg.message) & wake_mask))
                    q->seen = true;
            }
        }
        mew4g_mutex_unlock(&g_msgs.lock);
        if (result != WAIT_TIMEOUT) return result;
        if (message && (!all || !count)) return WAIT_OBJECT_0 + count;
        u32 remaining = INFINITE;
        if (ms != INFINITE) {
            u64 elapsed = time_get_tick_count64() - start;
            if (elapsed >= ms) return WAIT_TIMEOUT;
            remaining = (u32)(ms - elapsed);
        }
        // Poll for APCs and snapshot-based change notifications.
        if ((flags & 2) && (remaining == INFINITE || remaining > 10)) remaining = 10;
        for (u32 i = 0; i < count; ++i) {
            HandleType t = HANDLE_NONE;
            if (handle_get_any(handles[i], &t) && t == HANDLE_CHANGE &&
                (remaining == INFINITE || remaining > 20)) remaining = 20;
        }
        wait_wake_wait(generation, remaining);
    }
}

u32 MEW4GAPI MsgWaitForMultipleObjects(u32 count, const u32* handles, BOOL wait_all,
                                     u32 ms, u32 wake_mask) {
    return msg_wait(count, handles, ms, wake_mask, wait_all ? 1u : 0u);
}

u32 MEW4GAPI MsgWaitForMultipleObjectsEx(u32 count, const u32* handles, u32 ms,
                                       u32 wake_mask, u32 flags) {
    return msg_wait(count, handles, ms, wake_mask, flags);
}

u32 MEW4GAPI GetQueueStatus(u32 flags) {
    if (!flags)
        return 0;
    return has_message(0, 0, 0) ? (flags << 16) : 0;
}

