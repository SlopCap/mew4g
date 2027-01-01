#include "internal.h"

extern "C" {

static u32 register_class_impl(const WNDCLASSA* wc, bool is_unicode, const u16* name_w) {
    if (!wc || !wc->lpszClassName || !wc->lpfnWndProc)
        return 0;
    if ((uptr)wc->lpszClassName <= 0xFFFFu)
        return 0;
    mew4g_mutex_lock(&g_classes_lock);
    WindowClass* c = find_class_locked(wc->lpszClassName);
    if (c) {
        // Windows refuses to re-register an existing class name.
        mew4g_mutex_unlock(&g_classes_lock);
        teb_set_last_error(1410); // ERROR_CLASS_ALREADY_EXISTS
        return 0;
    }
    for (u32 i = 0; i < ARRAY_SIZE(g_classes); i++) {
        if (!g_classes[i].used) {
            c = &g_classes[i];
            break;
        }
    }
    if (!c) {
        mew4g_mutex_unlock(&g_classes_lock);
        return 0;
    }
    free(c->cls_extra_bytes);
    memset(c, 0, sizeof(*c));
    c->used = true;
    c->is_unicode = is_unicode;
    c->wndproc = (u32)(uptr)wc->lpfnWndProc;
    c->style = wc->style;
    c->icon = wc->hIcon;
    c->cursor = wc->hCursor;
    c->background = wc->hbrBackground;
    c->instance = wc->hInstance;
    c->cls_extra = wc->cbClsExtra > 0 ? wc->cbClsExtra : 0;
    c->wnd_extra = wc->cbWndExtra > 0 ? wc->cbWndExtra : 0;
    if (c->cls_extra > 0) {
        i32 cap = c->cls_extra > 4096 ? 4096 : c->cls_extra;
        c->cls_extra = cap;
        c->cls_extra_bytes = (u8*)calloc(1, (usize)cap);
    }
    if (wc->lpszMenuName && (uptr)wc->lpszMenuName > 0xFFFFu) {
        usize mn = strlen(wc->lpszMenuName);
        if (mn >= sizeof(c->menu_name)) mn = sizeof(c->menu_name) - 1;
        memcpy(c->menu_name, wc->lpszMenuName, mn);
        c->menu_name[mn] = 0;
    }
    usize n = strlen(wc->lpszClassName);
    if (n >= sizeof(c->name))
        n = sizeof(c->name) - 1;
    memcpy(c->name, wc->lpszClassName, n);
    c->name[n] = 0;
    if (name_w && (uptr)name_w > 0xFFFFu) {
        usize nw = 0;
        while (name_w[nw] && nw + 1 < ARRAY_SIZE(c->name_w)) {
            c->name_w[nw] = name_w[nw];
            nw++;
        }
        c->name_w[nw] = 0;
    } else {
        utf8_to_utf16(c->name, -1, c->name_w, ARRAY_SIZE(c->name_w));
    }
    u32 atom = kClassAtomBase + (u32)(c - g_classes);
    LOG_DEBUG("user32: RegisterClass%s '%s' wndproc=%08x atom=%u",
              is_unicode ? "W" : "A", c->name, c->wndproc, atom);
    mew4g_mutex_unlock(&g_classes_lock);
    return atom;
}

u32 MEW4GAPI RegisterClassA(const WNDCLASSA* wc) {
    return register_class_impl(wc, false, nullptr);
}

u32 MEW4GAPI RegisterClassW(const WNDCLASSW* wc) {
    if (!wc || !wc->lpszClassName || (uptr)wc->lpszClassName <= 0xFFFFu)
        return 0;
    char name[128];
    utf16_to_utf8(wc->lpszClassName, -1, name, sizeof(name));
    char menu_name[128] = {};
    const char* menu_ptr = nullptr;
    if (wc->lpszMenuName) {
        if ((uptr)wc->lpszMenuName <= 0xFFFFu) {
            menu_ptr = (const char*)(uptr)wc->lpszMenuName;
        } else {
            utf16_to_utf8(wc->lpszMenuName, -1, menu_name, sizeof(menu_name));
            menu_ptr = menu_name;
        }
    }
    WNDCLASSA a;
    memset(&a, 0, sizeof(a));
    a.style = wc->style;
    a.lpfnWndProc = wc->lpfnWndProc;
    a.cbClsExtra = wc->cbClsExtra;
    a.cbWndExtra = wc->cbWndExtra;
    a.hInstance = wc->hInstance;
    a.hIcon = wc->hIcon;
    a.hCursor = wc->hCursor;
    a.hbrBackground = wc->hbrBackground;
    a.lpszMenuName = menu_ptr;
    a.lpszClassName = name;
    return register_class_impl(&a, true, wc->lpszClassName);
}

BOOL MEW4GAPI UnregisterClassA(const char* name, u32 inst);

u32 MEW4GAPI RegisterClassExA(const WNDCLASSEXA* wc) {
    if (!wc)
        return 0;
    WNDCLASSA a;
    memset(&a, 0, sizeof(a));
    a.style = wc->style;
    a.lpfnWndProc = wc->lpfnWndProc;
    a.cbClsExtra = wc->cbClsExtra;
    a.cbWndExtra = wc->cbWndExtra;
    a.hInstance = wc->hInstance;
    a.hIcon = wc->hIcon;
    a.hCursor = wc->hCursor;
    a.hbrBackground = wc->hbrBackground;
    a.lpszMenuName = wc->lpszMenuName;
    a.lpszClassName = wc->lpszClassName;
    return RegisterClassA(&a);
}

u32 MEW4GAPI RegisterClassExW(const WNDCLASSEXW* wc) {
    if (!wc)
        return 0;
    WNDCLASSW a = {};
    a.style = wc->style;
    a.lpfnWndProc = wc->lpfnWndProc;
    a.cbClsExtra = wc->cbClsExtra;
    a.cbWndExtra = wc->cbWndExtra;
    a.hInstance = wc->hInstance;
    a.hIcon = wc->hIcon;
    a.hCursor = wc->hCursor;
    a.hbrBackground = wc->hbrBackground;
    a.lpszMenuName = wc->lpszMenuName;
    a.lpszClassName = wc->lpszClassName;
    return RegisterClassW(&a);
}

BOOL MEW4GAPI UnregisterClassW(const u16* name, u32 inst) {
    if (!name)
        return FALSE_;
    if ((uptr)name <= 0xFFFFu)
        return UnregisterClassA((const char*)(uptr)name, inst);
    char buf[128];
    utf16_to_utf8(name, -1, buf, sizeof(buf));
    return UnregisterClassA(buf, inst);
}

// The Cider window layer (like most Windows apps) treats a NULL LoadImage
// result as a fatal failure for window/splash creation. mew4g has no icon
// loader, so return a valid bitmap for every request: it is usable with
// GetObject and harmless to WM_SETICON/DrawIcon.
u32 MEW4GAPI LoadImageW(u32 inst, const u16* name, u32 type, i32 cx, i32 cy, u32 flags) {
    (void)inst;
    (void)cx;
    (void)cy;
    constexpr u32 IMAGE_BITMAP = 0;
    constexpr u32 IMAGE_ICON = 1;
    constexpr u32 IMAGE_CURSOR = 2;
    constexpr u32 LR_LOADFROMFILE = 0x0010;
    if (type != IMAGE_BITMAP && type != IMAGE_ICON && type != IMAGE_CURSOR)
        return 0;
    // The splash screen loads Splash.bmp from disk and sizes its window from
    // the bitmap dimensions reported by GetObject.
    uptr raw = (uptr)name;
    if ((flags & LR_LOADFROMFILE) && raw > 0x10000) {
        char path[512];
        utf16_to_utf8(name, -1, path, sizeof(path));
        u32 bmp = gdi_bitmap_load_file(path);
        if (bmp)
            return bmp;
        LOG_WARN("user32: LoadImageW failed for '%s'", path);
    }
    // Fall back to a blank bitmap: window and icon creation treat a NULL
    // result as fatal.
    return gdi_bitmap_new(32, 32);
}

u32 MEW4GAPI LoadImageA(u32 inst, const char* name, u32 type, i32 cx, i32 cy, u32 flags) {
    (void)inst;
    constexpr u32 IMAGE_BITMAP = 0;
    constexpr u32 IMAGE_ICON = 1;
    constexpr u32 IMAGE_CURSOR = 2;
    constexpr u32 LR_LOADFROMFILE = 0x0010;
    (void)cx;
    (void)cy;
    if (type != IMAGE_BITMAP && type != IMAGE_ICON && type != IMAGE_CURSOR)
        return 0;
    uptr raw = (uptr)name;
    if ((flags & LR_LOADFROMFILE) && raw > 0x10000) {
        u32 bmp = gdi_bitmap_load_file(name);
        if (bmp)
            return bmp;
        LOG_WARN("user32: LoadImageA failed for '%s'", name);
    }
    return gdi_bitmap_new(32, 32);
}

u32 MEW4GAPI DrawStateW(u32 hdc, u32 hbrush, u32 proc, u32 lparam, u32 wparam,
                        i32 x, i32 y, i32 cx, i32 cy, u32 flags) {
    return gdi_draw_state(hdc, hbrush, proc, lparam, wparam, x, y, cx, cy, flags);
}

u32 MEW4GAPI DrawStateA(u32 hdc, u32 hbrush, u32 proc, u32 lparam, u32 wparam,
                        i32 x, i32 y, i32 cx, i32 cy, u32 flags) {
    return gdi_draw_state(hdc, hbrush, proc, lparam, wparam, x, y, cx, cy, flags);
}

u32 MEW4GAPI GetTopWindow(u32 hwnd) {
    (void)hwnd;
    return 0;
}

BOOL MEW4GAPI UnregisterClassA(const char* name, u32 inst) {
    (void)inst;
    mew4g_mutex_lock(&g_classes_lock);
    WindowClass* c = find_class_locked(name);
    if (c) {
        free(c->cls_extra_bytes);
        c->cls_extra_bytes = nullptr;
        c->used = false;
    }
    mew4g_mutex_unlock(&g_classes_lock);
    return TRUE_;
}

// Windows sends WM_CREATE with a CREATESTRUCT whose first field is the
// lpCreateParams pointer passed to CreateWindowEx. Passing that pointer
// directly made the guest read the first dword *of the object* as its
// lpCreateParams (Alan Wake stores it and crashed on the first WM_SIZE).

// A Unicode window procedure expects CREATESTRUCTW for WM_NCCREATE/WM_CREATE,
// including wide lpszName/lpszClass pointers.

static u32 create_window_impl(bool is_unicode, u32 exstyle, const void* cls_raw,
                              const void* title_raw, u32 style, i32 x, i32 y, i32 w, i32 h,
                              u32 parent, u32 menu, u32 inst, void* param) {
    char cname_buf[128] = {};
    char ctitle_buf[256] = {};
    const char* cls_lookup = nullptr;
    const char* title_utf8 = nullptr;

    if (cls_raw) {
        if ((uptr)cls_raw <= 0xFFFFu) {
            cls_lookup = (const char*)(uptr)cls_raw;
        } else if (is_unicode) {
            utf16_to_utf8((const u16*)cls_raw, -1, cname_buf, sizeof(cname_buf));
            cls_lookup = cname_buf;
        } else {
            cls_lookup = (const char*)cls_raw;
        }
    }
    if (title_raw) {
        if (is_unicode) {
            utf16_to_utf8((const u16*)title_raw, -1, ctitle_buf, sizeof(ctitle_buf));
            title_utf8 = ctitle_buf;
        } else {
            title_utf8 = (const char*)title_raw;
        }
    }

    const char* cls_log =
        (cls_lookup && (uptr)cls_lookup > 0xFFFFu) ? cls_lookup : "";
    LOG_DEBUG("user32: CreateWindowEx%s class='%s' atom=%u style=%08x x=%d y=%d w=%d h=%d",
              is_unicode ? "W" : "A", cls_log,
              (cls_lookup && (uptr)cls_lookup <= 0xFFFFu) ? (u32)(uptr)cls_lookup : 0u,
              style, x, y, w, h);

    if (cls_lookup && (uptr)cls_lookup > 0xFFFFu &&
        strcmp(cls_lookup, "SplashScreenClass") == 0) {
        Window* sw = (Window*)calloc(1, sizeof(Window));
        if (!sw)
            return 0;
        mew4g_mutex_lock(&g_classes_lock);
        WindowClass* sc = find_class_locked(cls_lookup);
        u32 sw_wndproc = sc ? sc->wndproc : 0;
        u32 sw_cls_w_ptr = sc ? (u32)(uptr)sc->name_w : (u32)(uptr)cls_raw;
        i32 sw_extra = sc ? sc->wnd_extra : 0;
        mew4g_mutex_unlock(&g_classes_lock);
        sw->wndproc = sw_wndproc;
        sw->instance = inst;
        sw->is_unicode = is_unicode;
        if (sw_extra > 0) {
            i32 cap = sw_extra > 4096 ? 4096 : sw_extra;
            sw->wnd_extra_bytes = (u8*)calloc(1, (usize)cap);
            sw->wnd_extra_size = sw->wnd_extra_bytes ? cap : 0;
        }
        sw->owner_thread = guest_thread_current_id();
        sw->enabled = (style & 0x08000000u /* WS_DISABLED */) == 0;
        sw->w = w > 0 ? w : 640;
        sw->h = h > 0 ? h : 480;
        sw->style = style;
        sw->exstyle = exstyle;
        sw->visible = (style & WS_VISIBLE) != 0;
        if (sw->visible) {
            sw->has_update = true;
            sw->update = {0, 0, sw->w, sw->h};
        }
        strncpy(sw->class_name, "SplashScreenClass", sizeof(sw->class_name) - 1);
        if (title_utf8) {
            usize tn = strlen(title_utf8);
            if (tn >= sizeof(sw->title))
                tn = sizeof(sw->title) - 1;
            memcpy(sw->title, title_utf8, tn);
            sw->title[tn] = 0;
        }
        // The splash is a plain GDI window painted with DrawStateW, so it is
        // created without a Vulkan surface and its back buffer is blitted on
        // EndPaint. During the (long) startup map load this is the only thing
        // on screen.
        sw->software = true;
        // WS_POPUP splashes are borderless, like the real Windows splash.
        sw->sdl = (SDL_Window*)ui_bridge_create_software_window(
            sw->title, x, y, sw->w, sw->h, sw->visible, (style & 0x80000000u) != 0);
        if (sw->sdl)
            sw->sdl_id = ui_bridge_window_id(sw->sdl);
        sw->handle = handle_alloc(HANDLE_WINDOW, sw);
        register_window(sw);
        if (sw->wndproc) {
            typedef u32(MEW4GAPI *WndProc)(u32, u32, u32, u32);
            GuestCallFp fp;
            WndProc proc = (WndProc)(uptr)sw->wndproc;
            u32 created = 0;
            if (is_unicode) {
                CreateStructW32 cs = {};
                cs.lpCreateParams = (u32)(uptr)param; cs.hInstance = inst; cs.hMenu = menu;
                cs.hwndParent = parent; cs.cx = w; cs.cy = h; cs.x = x; cs.y = y;
                cs.style = style; cs.lpszName = (u32)(uptr)title_raw;
                cs.lpszClass = sw_cls_w_ptr;
                cs.dwExStyle = exstyle;
                created = proc(sw->handle, 0x81 /* WM_NCCREATE */, 0, (u32)(uptr)&cs) &&
                          proc(sw->handle, WM_CREATE, 0, (u32)(uptr)&cs) != 0xffffffffu;
            } else {
                CreateStructA32 cs = {};
                cs.lpCreateParams = (u32)(uptr)param; cs.hInstance = inst; cs.hMenu = menu;
                cs.hwndParent = parent; cs.cx = w; cs.cy = h; cs.x = x; cs.y = y;
                cs.style = style; cs.lpszName = (u32)(uptr)title_raw;
                cs.lpszClass = (u32)(uptr)cls_raw;
                cs.dwExStyle = exstyle;
                created = proc(sw->handle, 0x81 /* WM_NCCREATE */, 0, (u32)(uptr)&cs) &&
                          proc(sw->handle, WM_CREATE, 0, (u32)(uptr)&cs) != 0xffffffffu;
            }
            if (!created) {
                u32 handle = sw->handle;
                DestroyWindow(handle);
                return 0;
            }
        }
        if (sw->visible)
            post_message(sw->handle, WM_PAINT, 0, 0);
        LOG_DEBUG("user32: splash window '%s' %dx%d -> %08x", sw->title, sw->w, sw->h,
                  sw->handle);
        return sw->handle;
    }

    mew4g_mutex_lock(&g_classes_lock);
    WindowClass* c = find_class_locked(cls_lookup);
    if (!c) {
        mew4g_mutex_unlock(&g_classes_lock);
        teb_set_last_error(1407); // ERROR_CANNOT_FIND_WND_CLASS
        return 0;
    }
    u32 cls_wndproc = c->wndproc;
    bool cls_unicode = c->is_unicode;
    i32 cls_wnd_extra = c->wnd_extra;
    char cls_name[128];
    strncpy(cls_name, c->name, sizeof(cls_name) - 1);
    cls_name[sizeof(cls_name) - 1] = 0;
    u32 cls_name_ptr = is_unicode ? (u32)(uptr)c->name_w : (u32)(uptr)c->name;
    mew4g_mutex_unlock(&g_classes_lock);

    Window* win = (Window*)calloc(1, sizeof(Window));
    if (!win) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    win->wndproc = cls_wndproc;
    win->instance = inst;
    win->is_unicode = is_unicode || cls_unicode;
    if (cls_wnd_extra > 0) {
        i32 cap = cls_wnd_extra > 4096 ? 4096 : cls_wnd_extra;
        win->wnd_extra_bytes = (u8*)calloc(1, (usize)cap);
        win->wnd_extra_size = win->wnd_extra_bytes ? cap : 0;
    }
    win->owner_thread = guest_thread_current_id();
    win->enabled = (style & 0x08000000u /* WS_DISABLED */) == 0;
    win->parent = parent;
    // Windows initialises GWL_USERDATA to zero; lpCreateParams is only
    // available through CREATESTRUCT during WM_CREATE.
    win->userdata = 0;
    strncpy(win->class_name, cls_name, sizeof(win->class_name) - 1);
    // CW_USEDEFAULT is left to SDL; keep a sane guest origin until SDL's MOVED
    // event reports the real position (cursor coordinates are relative to it).
    win->x = (u32)x == 0x80000000u ? 0 : x;
    win->y = (u32)y == 0x80000000u ? 0 : y;
    win->style = style;
    win->exstyle = exstyle;
    RECT frame = window_frame(win);
    win->w = w > 0 ? client_extent(w, frame.left, frame.right) : 640;
    win->h = h > 0 ? client_extent(h, frame.top, frame.bottom) : 480;
    win->visible = (style & WS_VISIBLE) != 0;
    if (win->visible) {
        win->has_update = true;
        win->update = {0, 0, win->w, win->h};
    }
    if (title_utf8) {
        usize n = strlen(title_utf8);
        if (n >= sizeof(win->title))
            n = sizeof(win->title) - 1;
        memcpy(win->title, title_utf8, n);
        win->title[n] = 0;
    }
    bool is_child = parent != 0 && (style & 0x40000000u /* WS_CHILD */) != 0;
    win->control_id = is_child ? menu : 0;
    win->menu = is_child ? 0 : menu;
    if (is_child) {
        // Child controls are logical children; only top-level windows own an
        // SDL window or a swap chain.
        win->sdl = nullptr;
        win->sdl_id = 0;
        win->software = true;
    } else {
        win->sdl = (SDL_Window*)ui_bridge_create_window(
            win->title, x, y, win->w, win->h, win->visible);
        if (!win->sdl) {
            free(win->wnd_extra_bytes);
            free(win);
            teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
            return 0;
        }
        win->sdl_id = ui_bridge_window_id(win->sdl);
        // Apply the requested style now: a WS_POPUP borderless window (or a
        // fixed-size one) was only decorated correctly if the guest later
        // called SetWindowLong(GWL_STYLE), which many games never do. The
        // window is still hidden, so this never flashes. A window created
        // while a display mode is already active has to follow it too.
        window_sync_window(win);
    }
    win->handle = handle_alloc(HANDLE_WINDOW, win);
    if (!win->handle) {
        ui_bridge_destroy_window(win->sdl);
        free(win->wnd_extra_bytes);
        free(win);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    register_window(win);
    LOG_DEBUG("user32: CreateWindowEx%s '%s' -> %08x wndproc=%08x",
              is_unicode ? "W" : "A", win->class_name, win->handle, win->wndproc);
    if (win->wndproc) {
        typedef u32(MEW4GAPI *WndProc)(u32, u32, u32, u32);
        GuestCallFp fp;
        WndProc proc = (WndProc)(uptr)win->wndproc;
        u32 created = 0;
        if (win->is_unicode) {
            u16 wide_name[256] = {};
            u16 wide_class[128] = {};
            u32 name_ptr = (u32)(uptr)title_raw;
            u32 class_ptr = cls_name_ptr;
            if (!is_unicode) {
                if (title_utf8)
                    utf8_to_utf16(title_utf8, -1, wide_name, ARRAY_SIZE(wide_name));
                utf8_to_utf16(cls_name, -1, wide_class, ARRAY_SIZE(wide_class));
                name_ptr = title_utf8 ? (u32)(uptr)wide_name : 0;
                class_ptr = (u32)(uptr)wide_class;
            }
            CreateStructW32 cs = {};
            cs.lpCreateParams = (u32)(uptr)param;
            cs.hInstance = inst;
            cs.hMenu = menu;
            cs.hwndParent = parent;
            cs.cy = h;
            cs.cx = w;
            cs.y = y;
            cs.x = x;
            cs.style = style;
            cs.lpszName = name_ptr;
            cs.lpszClass = class_ptr;
            cs.dwExStyle = exstyle;
            created = proc(win->handle, 0x81 /* WM_NCCREATE */, 0, (u32)(uptr)&cs) &&
                      proc(win->handle, WM_CREATE, 0, (u32)(uptr)&cs) != 0xffffffffu;
        } else {
            CreateStructA32 cs = {};
            cs.lpCreateParams = (u32)(uptr)param;
            cs.hInstance = inst;
            cs.hMenu = menu;
            cs.hwndParent = parent;
            cs.cy = h;
            cs.cx = w;
            cs.y = y;
            cs.x = x;
            cs.style = style;
            cs.lpszName = (u32)(uptr)title_raw;
            cs.lpszClass = cls_name_ptr;
            cs.dwExStyle = exstyle;
            created = proc(win->handle, 0x81 /* WM_NCCREATE */, 0, (u32)(uptr)&cs) &&
                      proc(win->handle, WM_CREATE, 0, (u32)(uptr)&cs) != 0xffffffffu;
        }
        if (!created) {
            u32 handle = win->handle;
            DestroyWindow(handle);
            return 0;
        }
    }
    return win->handle;
}

u32 MEW4GAPI CreateWindowExA(u32 exstyle, const char* cls, const char* title, u32 style,
                           i32 x, i32 y, i32 w, i32 h, u32 parent, u32 menu, u32 inst,
                           void* param) {
    return create_window_impl(false, exstyle, cls, title, style, x, y, w, h, parent, menu,
                              inst, param);
}

static u32 g_d3d12_failed_tid = 0;

extern "C" void user32_note_d3d12_init_failed(void) {
    __atomic_store_n(&g_d3d12_failed_tid, guest_thread_current_id(), __ATOMIC_RELEASE);
}

u32 MEW4GAPI CreateWindowExW(u32 exstyle, const u16* cls, const u16* title, u32 style,
                           i32 x, i32 y, i32 w, i32 h, u32 parent, u32 menu, u32 inst,
                           void* param) {
    u32 tid = guest_thread_current_id();
    __atomic_compare_exchange_n(&g_d3d12_failed_tid, &tid, 0, false,
                                __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
    return create_window_impl(true, exstyle, cls, title, style, x, y, w, h, parent, menu,
                              inst, param);
}

static void queue_orphaned_sdl_window(void* sdl) {
    if (!sdl)
        return;
    mew4g_mutex_lock(&g_window_lock);
    if (g_orphaned_sdl_count < ARRAY_SIZE(g_orphaned_sdl_windows)) {
        g_orphaned_sdl_windows[g_orphaned_sdl_count++] = sdl;
        mew4g_mutex_unlock(&g_window_lock);
        return;
    }
    mew4g_mutex_unlock(&g_window_lock);
    ui_bridge_destroy_window(sdl);
}

static void queue_pending_sdl_window(void* sdl) {
    if (!sdl)
        return;
    mew4g_mutex_lock(&g_window_lock);
    if (g_pending_sdl_window_count < ARRAY_SIZE(g_pending_sdl_windows)) {
        g_pending_sdl_windows[g_pending_sdl_window_count++] = sdl;
        mew4g_mutex_unlock(&g_window_lock);
        return;
    }
    mew4g_mutex_unlock(&g_window_lock);
    ui_bridge_destroy_window(sdl);
}

void purge_window_props(u32 hwnd);

static void destroy_window_object(Window* w, u32 hwnd, bool notify) {
    // The SDL window (and with it any barrier it holds) outlives this guest
    // handle: a 3D window is only released at shutdown. Drop the barrier now so
    // teardown cannot leave the cursor confined to a window that is going away.
    release_cursor_clip(w);
    // Windows sends WM_DESTROY while the window is still valid: games release
    // their D3D device (and with it the swap chain's SDL window) from that
    // handler. Tearing the SDL window down first left DXVK pointing at a dead
    // SDL_Window during device release.
    if (notify && w->wndproc) {
        LOG_DEBUG("user32: DestroyWindow %08x sending WM_DESTROY", hwnd);
        typedef u32(MEW4GAPI *WndProc)(u32, u32, u32, u32);
        GuestCallFp fp;
        ((WndProc)(uptr)w->wndproc)(hwnd, WM_DESTROY, 0, 0);
        // Windows ends a window's life with WM_NCDESTROY, after WM_DESTROY and
        // while the window handle is still usable.
        ((WndProc)(uptr)w->wndproc)(hwnd, WM_NCDESTROY, 0, 0);
    }
    purge_window_props(hwnd);
    mew4g_mutex_lock(&g_timer_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_timers); i++) {
        if (g_timers[i].used && g_timers[i].hwnd == hwnd)
            g_timers[i].used = false;
    }
    mew4g_mutex_unlock(&g_timer_lock);
    unregister_window(w);
    handle_close(hwnd, nullptr, nullptr);
    if (w->sdl) {
        if (w->software && ui_bridge_is_main_thread()) {
            // GDI windows (the startup splash) have no swap chain that could
            // outlive them, so drop the SDL window immediately.
            ui_bridge_destroy_window(w->sdl);
        } else if (w->software) {
            // Destroyed from a guest thread: release on the next main pump.
            queue_pending_sdl_window(w->sdl);
        } else {
            // 3D windows stay queued until shutdown: DXVK may still call into
            // SDL with the window while releasing the device.
            queue_orphaned_sdl_window(w->sdl);
        }
    }
    g_focus_hwnd.clear_if(hwnd);
    g_capture_hwnd.clear_if(hwnd);
    if (g_caret.hwnd == hwnd) {
        g_caret.created = false;
        g_caret.visible = false;
        g_caret.hwnd = 0;
        g_caret.owner_thread = 0;
    }
    mew4g_mutex_lock(&g_input_lock);
    bool old_raw_mouse = g_raw_mouse;
    for (u32 i = 0; i < g_raw_device_count;) {
        if (g_raw_devices[i].target != hwnd) {
            i++;
            continue;
        }
        for (u32 j = i; j + 1 < g_raw_device_count; j++)
            g_raw_devices[j] = g_raw_devices[j + 1];
        g_raw_device_count--;
    }
    g_raw_mouse = raw_registered(kRawMouse);
    bool raw_mouse_changed = old_raw_mouse != g_raw_mouse;
    mew4g_mutex_unlock(&g_input_lock);
    discard_messages(hwnd, 0);
    if (raw_mouse_changed)
        update_mouse_mode();
    // Do not wait for the SDL thread here: it may be joining this guest
    // thread. The next main-thread pump reclaims storage after event handling.
    mew4g_mutex_lock(&g_window_lock);
    w->retired_next = g_retired_windows;
    g_retired_windows = w;
    mew4g_mutex_unlock(&g_window_lock);
    ui_bridge_wake();
}

BOOL MEW4GAPI DestroyWindow(u32 hwnd) {
    LOG_DEBUG("user32: DestroyWindow %08x", hwnd);
    if (!hwnd) {
        u32 tid = guest_thread_current_id();
        if (tid && __atomic_compare_exchange_n(&g_d3d12_failed_tid, &tid, 0, false,
                                               __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            // A D3D12-only init path failed before creating a window and is
            // tearing down with DestroyWindow(NULL) + PeekMessage(WM_QUIT).
            PostQuitMessage(0);
        }
    }
    Window* w = window_from_handle(hwnd);
    if (!w) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    // Only the owning thread may destroy a window; Windows rejects this with
    // ERROR_ACCESS_DENIED instead of racing the owner's message loop.
    if (w->owner_thread != guest_thread_current_id()) {
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    if (w->destroying)
        return TRUE_;
    w->destroying = true;
    // Windows destroys a window's children first (each getting its own
    // WM_DESTROY). Dialog controls and the like are real child windows here.
    u32 children[ARRAY_SIZE(g_windows)];
    u32 child_count = 0;
    mew4g_mutex_lock(&g_window_lock);
    for (u32 i = 0; i < g_window_count; i++) {
        if (g_windows[i]->parent == hwnd)
            children[child_count++] = g_windows[i]->handle;
    }
    mew4g_mutex_unlock(&g_window_lock);
    for (u32 i = 0; i < child_count; i++)
        DestroyWindow(children[i]);
    destroy_window_object(w, hwnd, true);
    return TRUE_;
}

// Windows destroys a thread's windows when the thread terminates, without the
// guest ever calling DestroyWindow. The game relies on this for its splash
// screen: it runs a dedicated thread that shows the splash, and the main
// thread asks that thread to quit with a posted WM_DESTROY. The splash
// disappears only because the window's owning thread exits — without this,
// the splash stays on screen over the game window forever.
void user32_detach_thread(void) {
    u32 tid = guest_thread_current_id();
    mew4g_mutex_lock(&g_msgs.lock);
    SentMessage** sent = &g_sent_messages;
    while (*sent) {
        if ((*sent)->target_thread == tid) {
            SentMessage* current = *sent;
            *sent = current->next;
            current->done = true;
        } else {
            sent = &(*sent)->next;
        }
    }
    mew4g_cond_broadcast(&g_msgs.cond);
    mew4g_mutex_unlock(&g_msgs.lock);
    u32 handles[ARRAY_SIZE(g_windows)];
    u32 n = 0;
    mew4g_mutex_lock(&g_window_lock);
    for (u32 i = 0; i < g_window_count; i++) {
        if (g_windows[i]->owner_thread == tid)
            handles[n++] = g_windows[i]->handle;
    }
    mew4g_mutex_unlock(&g_window_lock);

    for (u32 i = 0; i < n; i++) {
        Window* w = window_from_handle(handles[i]);
        if (!w)
            continue; // destroyed by the guest in the meantime
        LOG_DEBUG("user32: thread %u exiting, destroying window %08x '%s'", tid, handles[i],
                 w->title);
        // No WM_DESTROY: the thread is already terminating, and Windows does
        // not run the window procedure during thread teardown.
        destroy_window_object(w, handles[i], false);
    }
    discard_messages(0, tid);
    mew4g_mutex_lock(&g_clipboard_lock);
    if (g_clipboard_thread == tid)
        g_clipboard_thread = 0;
    mew4g_mutex_unlock(&g_clipboard_lock);
}

// Rectangle helpers. WineD3D imports these from user32; returning success
// without writing the rectangle (as a stub does) leaves callers with garbage
// and makes e.g. glScissor fail with GL_INVALID_VALUE.
BOOL MEW4GAPI SetRect(RECT* r, i32 left, i32 top, i32 right, i32 bottom) {
    if (!r)
        return FALSE_;
    r->left = left;
    r->top = top;
    r->right = right;
    r->bottom = bottom;
    return TRUE_;
}

BOOL MEW4GAPI SetRectEmpty(RECT* r) {
    if (!r)
        return FALSE_;
    r->left = r->top = r->right = r->bottom = 0;
    return TRUE_;
}

BOOL MEW4GAPI CopyRect(RECT* dst, const RECT* src) {
    if (!dst || !src)
        return FALSE_;
    *dst = *src;
    return TRUE_;
}

BOOL MEW4GAPI EqualRect(const RECT* a, const RECT* b) {
    if (!a || !b)
        return FALSE_;
    return a->left == b->left && a->top == b->top &&
           a->right == b->right && a->bottom == b->bottom ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI IsRectEmpty(const RECT* r) {
    if (!r)
        return TRUE_;
    return r->left >= r->right || r->top >= r->bottom ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI IntersectRect(RECT* dst, const RECT* a, const RECT* b) {
    if (!dst || !a || !b)
        return FALSE_;
    dst->left = a->left > b->left ? a->left : b->left;
    dst->top = a->top > b->top ? a->top : b->top;
    dst->right = a->right < b->right ? a->right : b->right;
    dst->bottom = a->bottom < b->bottom ? a->bottom : b->bottom;
    return IsRectEmpty(dst) ? FALSE_ : TRUE_;
}

BOOL MEW4GAPI UnionRect(RECT* dst, const RECT* a, const RECT* b) {
    if (!dst || !a || !b)
        return FALSE_;
    if (IsRectEmpty(a)) {
        *dst = *b;
        return IsRectEmpty(b) ? FALSE_ : TRUE_;
    }
    if (IsRectEmpty(b)) {
        *dst = *a;
        return TRUE_;
    }
    dst->left = a->left < b->left ? a->left : b->left;
    dst->top = a->top < b->top ? a->top : b->top;
    dst->right = a->right > b->right ? a->right : b->right;
    dst->bottom = a->bottom > b->bottom ? a->bottom : b->bottom;
    return TRUE_;
}

BOOL MEW4GAPI OffsetRect(RECT* r, i32 dx, i32 dy) {
    if (!r)
        return FALSE_;
    r->left += dx;
    r->right += dx;
    r->top += dy;
    r->bottom += dy;
    return TRUE_;
}

BOOL MEW4GAPI InflateRect(RECT* r, i32 dx, i32 dy) {
    if (!r)
        return FALSE_;
    r->left -= dx;
    r->right += dx;
    r->top -= dy;
    r->bottom += dy;
    return TRUE_;
}

BOOL MEW4GAPI PtInRect(const RECT* r, POINT p) {
    if (!r)
        return FALSE_;
    return (p.x >= r->left && p.x < r->right &&
            p.y >= r->top && p.y < r->bottom) ? TRUE_ : FALSE_;
}

i32 MEW4GAPI MapWindowPoints(u32 from, u32 to, POINT* points, u32 count) {
    if (!points || !count)
        return 0;
    // The guest keeps every window in the shared desktop space, so a coordinate
    // moves from screen space to a client origin (and back out for the target).
    Window* fw = from ? window_from_handle(from) : nullptr;
    Window* tw = to ? window_from_handle(to) : nullptr;
    if ((from && !fw) || (to && !tw)) {
        teb_set_last_error(ERROR_INVALID_WINDOW_HANDLE);
        return 0;
    }
    i32 dx = 0, dy = 0;
    if (fw) { dx += client_x(fw); dy += client_y(fw); }
    if (tw) { dx -= client_x(tw); dy -= client_y(tw); }
    for (u32 i = 0; i < count; i++) {
        points[i].x += dx;
        points[i].y += dy;
    }
    // Windows returns the offsets as a MAKELONG of two shorts.
    return (i32)(((u32)(u16)(i16)dx) | (((u32)(u16)(i16)dy) << 16));
}

u32 MEW4GAPI WindowFromDC(u32 hdc) {
    return gdi_dc_hwnd(hdc);
}

BOOL MEW4GAPI IsWindowUnicode(u32 hwnd) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return FALSE_;
    return w->is_unicode ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI ShowWindow(u32 hwnd, i32 cmd) {
    Window* w = window_from_handle(hwnd);
    if (!w) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    bool visible = !(cmd == SW_HIDE);
    bool was_visible = w->visible;
    bool defer_hide = !visible && !w->software && w->sdl;
    if (visible) {
        w->hide_pending = false;
        w->hide_deadline_ms = 0;
    }
    LOG_DEBUG("user32: ShowWindow(%08x, %d) -> visible=%d", hwnd, cmd, visible ? 1 : 0);
    // Track the minimized state separately: WM_SIZE(SIZE_MINIMIZED) and
    // IsIconic are observable even though the surface stays mapped here.
    bool send_minimized = false;
    bool send_size = false;
    u32 size_type = 0;
    i32 size_w = 0, size_h = 0;
    bool enter_zoom_fs = false;
    bool leave_zoom_fs = false;
    bool resize_sdl = false;
    bool is_iconic = false;
    i32 screen_w = 0, screen_h = 0;
    if (cmd == SW_SHOWMAXIMIZED) {
        screen_w = ui_bridge_display_width();
        screen_h = ui_bridge_display_height();
    }
    mew4g_mutex_lock(&g_window_lock);
    if (cmd == SW_MINIMIZE || cmd == SW_SHOWMINIMIZED || cmd == SW_SHOWMINNOACTIVE ||
        cmd == SW_FORCEMINIMIZE) {
        if (!w->iconic) {
            w->iconic = true;
            w->zoomed = false;
            w->style |= 0x20000000u;  // WS_MINIMIZE
            w->style &= ~0x01000000u; // WS_MAXIMIZE
            send_minimized = true;
        }
    } else if (cmd == SW_SHOWMAXIMIZED) {
        bool was_zoomed = w->zoomed;
        w->iconic = false;
        w->zoomed = true;
        w->style &= ~0x20000000u; // WS_MINIMIZE
        w->style |= 0x01000000u;  // WS_MAXIMIZE
        if (w->sdl && !w->parent && !w->software && screen_w > 0 && screen_h > 0) {
            if (!was_zoomed) {
                w->restore_x = w->x;
                w->restore_y = w->y;
                w->restore_w = w->w;
                w->restore_h = w->h;
            }
            bool borderless = (w->style & WS_POPUP_) &&
                              !(w->style & (WS_CAPTION_ | WS_THICKFRAME_));
            i32 prev_w = w->w, prev_h = w->h;
            if (borderless) {
                // Maximizing a borderless WS_POPUP window covers the full
                // monitor (borderless fullscreen) via SDL desktop fullscreen.
                w->x = 0;
                w->y = 0;
                w->w = screen_w;
                w->h = screen_h;
                w->guest_fullscreen = true;
                w->zoomed_fullscreen = true;
                enter_zoom_fs = true;
            } else if (!g_display_mode.active && !w->fullscreen_sized && !w->guest_fullscreen) {
                RECT frame = window_frame(w);
                w->x = 0;
                w->y = 0;
                w->w = client_extent(screen_w, frame.left, frame.right);
                w->h = client_extent(screen_h, frame.top, frame.bottom);
                resize_sdl = true;
            }
            if (!was_zoomed || w->w != prev_w || w->h != prev_h) {
                send_size = true;
                size_type = 2; // SIZE_MAXIMIZED
                size_w = w->w;
                size_h = w->h;
            }
        }
    } else if (cmd != SW_HIDE) {
        w->iconic = false;
        w->style &= ~0x20000000u; // WS_MINIMIZE
        if (cmd == SW_SHOWNORMAL || cmd == SW_RESTORE || cmd == 10 /* SW_SHOWDEFAULT */) {
            if (w->zoomed) {
                w->zoomed = false;
                w->style &= ~0x01000000u; // WS_MAXIMIZE
                if (w->restore_w > 0 && w->restore_h > 0) {
                    w->x = w->restore_x;
                    w->y = w->restore_y;
                    w->w = w->restore_w;
                    w->h = w->restore_h;
                }
                if (w->zoomed_fullscreen) {
                    w->zoomed_fullscreen = false;
                    w->guest_fullscreen = false;
                    if (!g_display_mode.active && !w->fullscreen_sized)
                        leave_zoom_fs = true;
                } else if (w->sdl && !w->parent && !w->software &&
                           !g_display_mode.active && !w->fullscreen_sized && !w->guest_fullscreen) {
                    resize_sdl = true;
                }
                send_size = true;
                size_type = 0; // SIZE_RESTORED
                size_w = w->w;
                size_h = w->h;
            }
        }
    }
    w->visible = visible;
    if (visible) {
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
        }
    }
    bool is_software = w->software;
    u32 cur_style = w->style;
    i32 cur_w = w->w, cur_h = w->h;
    is_iconic = w->iconic;
    mew4g_mutex_unlock(&g_window_lock);
    if (enter_zoom_fs) {
        ui_bridge_set_window_fullscreen(w->sdl, true, cur_w, cur_h, 0);
    } else if (leave_zoom_fs) {
        ui_bridge_set_window_fullscreen(w->sdl, false, 0, 0, 0);
        window_sync_border(w->sdl, cur_style);
        ui_bridge_set_window_size(w->sdl, cur_w, cur_h);
    } else if (resize_sdl) {
        ui_bridge_set_window_size(w->sdl, cur_w, cur_h);
    }
    if (send_minimized)
        SendMessageA(hwnd, WM_SIZE, 1 /* SIZE_MINIMIZED */, 0);
    else if (send_size) {
        purge_queued_messages(hwnd, WM_SIZE);
        SendMessageA(hwnd, WM_SIZE, size_type,
                     (u32)(((u32)size_h << 16) | ((u32)size_w & 0xffff)));
    }
    if (visible || !defer_hide)
        ui_bridge_show_window(w->sdl, visible);
    if (visible && !was_visible && is_software)
        post_message(hwnd, WM_PAINT, 0, 0);
    if (!visible && !defer_hide)
        w->sdl_shown = false;
    if (visible && !is_iconic && g_mouse_relative && w->sdl)
        ui_bridge_set_relative_mouse(w->sdl, true);
    if (w->wndproc && visible != was_visible)
        SendMessageA(hwnd, WM_SHOWWINDOW, visible ? 1 : 0, 0);
    // ShowWindow reports the previous state; games use it to tell a first show
    // from a redundant one.
    return was_visible ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI UpdateWindow(u32 hwnd) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return FALSE_;
    if (w->has_update) {
        w->has_update = false;
        SendMessageA(hwnd, WM_PAINT, 0, 0);
    }
    return TRUE_;
}

BOOL MEW4GAPI InvalidateRect(u32 hwnd, const RECT* rect, BOOL erase) {
    (void)erase;
    Window* w = window_from_handle(hwnd);
    if (!w)
        return FALSE_;
    RECT r = rect ? *rect : RECT{0, 0, w->w, w->h};
    if (w->has_update) {
        if (r.left < w->update.left) w->update.left = r.left;
        if (r.top < w->update.top) w->update.top = r.top;
        if (r.right > w->update.right) w->update.right = r.right;
        if (r.bottom > w->update.bottom) w->update.bottom = r.bottom;
    } else {
        w->update = r;
        w->has_update = true;
    }
    post_message(hwnd, WM_PAINT, 0, 0);
    return TRUE_;
}

BOOL MEW4GAPI SetWindowTextA(u32 hwnd, const char* text) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return FALSE_;
    // Windows sends WM_SETTEXT so custom controls update their own state. Do
    // that on the owning thread; other threads keep the direct store to avoid
    // the blocking SendMessage path.
    if (w->wndproc && w->owner_thread == guest_thread_current_id()) {
        if (!w->is_unicode)
            return (BOOL)SendMessageA(hwnd, WM_SETTEXT, 0, (u32)(uptr)text);
        u16 wide[512];
        utf8_to_utf16(text ? text : "", -1, wide, ARRAY_SIZE(wide));
        return (BOOL)SendMessageA(hwnd, WM_SETTEXT, 0, (u32)(uptr)wide);
    }
    w->title[0] = 0;
    if (text) {
        usize n = strlen(text);
        if (n >= sizeof(w->title))
            n = sizeof(w->title) - 1;
        memcpy(w->title, text, n);
        w->title[n] = 0;
    }
    ui_bridge_set_window_title(w->sdl, w->title);
    return TRUE_;
}

BOOL MEW4GAPI SetWindowTextW(u32 hwnd, const u16* text) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return FALSE_;
    if (w->wndproc && w->owner_thread == guest_thread_current_id()) {
        if (w->is_unicode)
            return (BOOL)SendMessageA(hwnd, WM_SETTEXT, 0, (u32)(uptr)text);
        char narrow[512] = {};
        if (text)
            utf16_to_utf8(text, -1, narrow, sizeof(narrow));
        return (BOOL)SendMessageA(hwnd, WM_SETTEXT, 0, (u32)(uptr)narrow);
    }
    if (!text)
        return SetWindowTextA(hwnd, ""); // NULL clears the caption
    char tmp[256] = {};
    utf16_to_utf8(text, -1, tmp, sizeof(tmp));
    return SetWindowTextA(hwnd, tmp);
}

i32 MEW4GAPI GetWindowTextA(u32 hwnd, char* buf, i32 cap) {
    Window* w = window_from_handle(hwnd);
    if (!w || !buf || cap <= 0)
        return 0;
    if (w->wndproc && w->owner_thread == guest_thread_current_id()) {
        if (!w->is_unicode)
            return (i32)SendMessageA(hwnd, WM_GETTEXT, (u32)cap, (u32)(uptr)buf);
        u16 wide[512];
        u32 chars = SendMessageA(hwnd, WM_GETTEXT, ARRAY_SIZE(wide), (u32)(uptr)wide);
        if (chars >= ARRAY_SIZE(wide))
            chars = ARRAY_SIZE(wide) - 1;
        wide[chars] = 0;
        char tmp[1024] = {};
        utf16_to_utf8(wide, (i32)chars, tmp, sizeof(tmp));
        usize n = strlen(tmp);
        if (n >= (usize)cap)
            n = (usize)cap - 1;
        memcpy(buf, tmp, n);
        buf[n] = 0;
        return (i32)n;
    }
    usize n = strlen(w->title);
    if (n >= (usize)cap)
        n = (usize)cap - 1;
    memcpy(buf, w->title, n);
    buf[n] = 0;
    return (i32)n;
}

i32 MEW4GAPI GetWindowTextLengthA(u32 hwnd) {
    Window* w = window_from_handle(hwnd);
    return w ? (i32)strlen(w->title) : 0;
}

BOOL MEW4GAPI GetClientRect(u32 hwnd, RECT* r) {
    Window* w = window_from_handle(hwnd);
    if (!w || !r)
        return FALSE_;
    r->left = 0;
    r->top = 0;
    if (w->iconic) {
        r->right = 0;
        r->bottom = 0;
        return TRUE_;
    }
    r->right = w->w;
    r->bottom = w->h;
    return TRUE_;
}

BOOL MEW4GAPI GetWindowRect(u32 hwnd, RECT* r) {
    Window* w = window_from_handle(hwnd);
    if (!w || !r)
        return FALSE_;
    RECT frame = window_frame(w);
    r->left = w->x;
    r->top = w->y;
    r->right = w->x + frame.left + w->w + frame.right;
    r->bottom = w->y + frame.top + w->h + frame.bottom;
    return TRUE_;
}


BOOL MEW4GAPI AdjustWindowRect(RECT* r, u32 style, BOOL menu) {
    if (!r) return FALSE_;
    // A popup/borderless window has no non-client area, so Windows returns the
    // rectangle unchanged. Inflating it anyway made a game that creates a
    // WS_POPUP borderless window 16x31 pixels larger than the client it asked
    // for (and off-centre when it centred that rectangle).
    RECT frame = window_frame(style);
    r->left -= frame.left; r->top -= frame.top;
    r->right += frame.right; r->bottom += frame.bottom;
    // A standard menu bar occupies client-area space above the client rect.
    if (menu && !(style & WS_POPUP))
        r->top -= GetSystemMetrics(15); // SM_CYMENU
    return TRUE_;
}

BOOL MEW4GAPI AdjustWindowRectEx(RECT* r, u32 style, BOOL menu, u32 exstyle) {
    (void)exstyle;
    return AdjustWindowRect(r, style, menu);
}

BOOL MEW4GAPI GetWindowPlacement(u32 hwnd, WINDOWPLACEMENT* wp) {
    Window* w = window_from_handle(hwnd);
    if (!w || !wp) return FALSE_;
    wp->length = sizeof(WINDOWPLACEMENT);
    wp->flags = 0;
    // A hidden window reports SW_HIDE, not SW_SHOWMINNOACTIVE; the old value
    // made a GetWindowPlacement -> SetWindowPlacement round trip look
    // minimised instead of hidden.
    if (!w->visible)
        wp->showCmd = SW_HIDE;
    else if (w->iconic)
        wp->showCmd = SW_SHOWMINIMIZED;
    else if (w->zoomed)
        wp->showCmd = SW_SHOWMAXIMIZED;
    else
        wp->showCmd = SW_SHOWNORMAL;
    wp->ptMinPosition.x = -1; wp->ptMinPosition.y = -1;
    wp->ptMaxPosition.x = -1; wp->ptMaxPosition.y = -1;
    GetWindowRect(hwnd, &wp->rcNormalPosition);
    return TRUE_;
}

BOOL MEW4GAPI SetWindowPlacement(u32 hwnd, const WINDOWPLACEMENT* wp) {
    Window* w = window_from_handle(hwnd);
    if (!w || !wp) return FALSE_;
    // The normal position is what a game restores from its config file. Only
    // the guest-side copy was updated here, so the SDL window stayed where it
    // was created while GetClientRect reported the saved size: the swap chain
    // kept presenting the old area and the viewport was wrong.
    i32 nx = wp->rcNormalPosition.left;
    i32 ny = wp->rcNormalPosition.top;
    i32 nw = wp->rcNormalPosition.right - wp->rcNormalPosition.left;
    i32 nh = wp->rcNormalPosition.bottom - wp->rcNormalPosition.top;
    if (nw > 0 && nh > 0) {
        w->x = nx;
        w->y = ny;
        RECT frame = window_frame(w);
        w->w = client_extent(nw, frame.left, frame.right);
        w->h = client_extent(nh, frame.top, frame.bottom);
        purge_queued_messages(hwnd, WM_SIZE);
        // In fullscreen SDL owns the geometry; only the logical client changes.
        if (w->sdl && !window_fullscreen_active(w)) {
            ui_bridge_set_window_position(w->sdl, w->x, w->y);
            ui_bridge_set_window_size(w->sdl, w->w, w->h);
            apply_cursor_clip(w);
        }
    }
    // SW_SHOWMINIMIZED still maps the window, so only SW_HIDE hides it.
    mew4g_mutex_lock(&g_window_lock);
    w->visible = wp->showCmd != SW_HIDE;
    w->iconic = wp->showCmd == SW_SHOWMINIMIZED || wp->showCmd == SW_SHOWMINNOACTIVE;
    if (w->iconic)
        w->style |= 0x20000000u; // WS_MINIMIZE
    else
        w->style &= ~0x20000000u; // WS_MINIMIZE
    bool visible = w->visible;
    mew4g_mutex_unlock(&g_window_lock);
    if (!visible)
        w->sdl_shown = false;
    ui_bridge_show_window(w->sdl, visible);
    return TRUE_;
}

i32 MEW4GAPI GetSystemMetrics(i32 index) {
    switch (index) {
    case 0: return ui_bridge_display_width();
    case 1: return ui_bridge_display_height();
    case 2: return 17;
    case 3: return 17;
    case 4: return 23;
    case 5: return 1;
    case 6: return 1;
    case 7: return 3;
    case 8: return 3;
    case 9: return 17;
    case 10: return 17;
    case 11: return 32;
    case 12: return 32;
    case 13: return 32;
    case 14: return 32;
    case 15: return 20;
    case 16: return ui_bridge_display_width();
    case 17: return ui_bridge_display_height() - 24;
    case 19: return 1;
    case 20: return 17;
    case 21: return 17;
    case 23: return 0;
    case 28: return 112;
    case 29: return 27;
    case 30: return 23;
    case 31: return 23;
    case 32: return 3;
    case 33: return 3;
    case 34: return 112;
    case 35: return 27;
    case 36: return 112;
    case 37: return 27;
    case 38: return 75; // SM_CXICONSPACING
    case 39: return 75; // SM_CYICONSPACING
    case 43: return 5; // SM_CMOUSEBUTTONS
    case 45: return 2; // SM_CXEDGE
    case 46: return 2; // SM_CYEDGE
    case 49: return 16; // SM_CXSMICON
    case 50: return 16; // SM_CYSMICON
    case 68: return 4; // SM_CXDRAG
    case 69: return 4; // SM_CYDRAG
    case 83: return 1; // SM_CXFOCUSBORDER
    case 84: return 1; // SM_CYFOCUSBORDER
    case 75: return 1; // SM_MOUSEWHEELPRESENT
    case 76: return 0; // SM_XVIRTUALSCREEN
    case 77: return 0; // SM_YVIRTUALSCREEN
    case 78: return ui_bridge_display_width(); // SM_CXVIRTUALSCREEN
    case 79: return ui_bridge_display_height(); // SM_CYVIRTUALSCREEN
    case 80: return 1; // SM_CMONITORS
    case 81: return 1; // SM_SAMEDISPLAYFORMAT
    case 82: return 0; // SM_IMMENABLED
    case 91: return 0; // SM_MOUSEHORIZONTALWHEELPRESENT
    default: return 0;
    }
}

u32 MEW4GAPI LoadCursorA(u32 inst, const char* name) {
    (void)inst;
    // Standard cursors are MAKEINTRESOURCE ordinals (e.g. IDC_ARROW = 32512);
    // hand back a non-NULL pseudo-handle so SetCursor can show them again.
    uptr v = (uptr)name;
    return (u32)(v < 0x10000 ? (v ? v : 0x7F00) : 0x00010001);
}

u32 MEW4GAPI LoadCursorW(u32 inst, const u16* name) {
    (void)inst;
    uptr v = (uptr)name;
    return (u32)(v < 0x10000 ? (v ? v : 0x7F00) : 0x00010001);
}

u32 load_icon_resource(u32 inst, u32 name_id, const char* name_str);

u32 MEW4GAPI LoadIconA(u32 inst, const char* name) {
    uptr v = (uptr)name;
    if (inst) {
        u32 icon = v <= 0xFFFFu ? load_icon_resource(inst, (u32)v, nullptr)
                                : load_icon_resource(inst, 0, name);
        if (icon)
            return icon;
    }
    if (v && v <= 0xFFFFu && (!inst || (v >= 32512 && v <= 32518)))
        return (u32)v;
    return 0;
}

u32 MEW4GAPI LoadIconW(u32 inst, const u16* name) {
    uptr v = (uptr)name;
    if (inst) {
        char narrow[512];
        bool ok = v <= 0xFFFFu;
        if (!ok && utf16_to_utf8(name, -1, narrow, sizeof(narrow)) >= 0)
            ok = true;
        if (ok) {
            u32 icon = v <= 0xFFFFu ? load_icon_resource(inst, (u32)v, nullptr)
                                    : load_icon_resource(inst, 0, narrow);
            if (icon)
                return icon;
        }
    }
    if (v && v <= 0xFFFFu && (!inst || (v >= 32512 && v <= 32518)))
        return (u32)v;
    return 0;
}

u32 MEW4GAPI GetCursor(void) {
    return __atomic_load_n(&g_cursor_handle, __ATOMIC_RELAXED);
}

u32 MEW4GAPI SetCursor(u32 cursor) {
    u32 old = __atomic_exchange_n(&g_cursor_handle, cursor, __ATOMIC_ACQ_REL);
    if (cursor != old)
        apply_cursor_shape(cursor);
    mark_cursor_visibility_dirty();
    return old;
}


static bool guest_thread_exists(u32 thread_id) {
    if (!thread_id)
        return false;
    if (thread_id == guest_thread_current_id() || thread_id == guest_thread_main_id())
        return true;
    u32 ids[128];
    u32 n = thread_snapshot_ids(ids, ARRAY_SIZE(ids));
    for (u32 i = 0; i < n; i++) {
        if (ids[i] == thread_id)
            return true;
    }
    return false;
}

BOOL MEW4GAPI PostThreadMessageA(u32 thread_id, u32 msg, u32 wp, u32 lp) {
    // Zero is not a thread id on Windows, and posting to a thread that no
    // longer exists fails rather than silently retargeting the message.
    if (!guest_thread_exists(thread_id)) {
        teb_set_last_error(ERROR_INVALID_THREAD_ID);
        return FALSE_;
    }
    post_thread_message(thread_id, msg, wp, lp);
    return TRUE_;
}
BOOL MEW4GAPI PostThreadMessageW(u32 thread_id, u32 msg, u32 wp, u32 lp) {
    return PostThreadMessageA(thread_id, msg, wp, lp);
}

BOOL MEW4GAPI PostMessageA(u32 hwnd, u32 msg, u32 wp, u32 lp) {
    if (hwnd == 0xFFFFu) { // HWND_BROADCAST
        u32 targets[256];
        u32 n = 0;
        mew4g_mutex_lock(&g_window_lock);
        for (u32 i = 0; i < g_window_count && n < ARRAY_SIZE(targets); i++) {
            if (g_windows[i]->parent == 0)
                targets[n++] = g_windows[i]->handle;
        }
        mew4g_mutex_unlock(&g_window_lock);
        for (u32 i = 0; i < n; i++)
            post_message(targets[i], msg, wp, lp);
        return TRUE_;
    }
    if (hwnd && !window_from_handle(hwnd)) {
        teb_set_last_error(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE_;
    }
    post_message(hwnd, msg, wp, lp);
    return TRUE_;
}

BOOL MEW4GAPI PostMessageW(u32 hwnd, u32 msg, u32 wp, u32 lp) {
    return PostMessageA(hwnd, msg, wp, lp);
}

u32 send_message_impl(u32 hwnd, u32 msg, u32 wp, u32 lp,
                             bool has_timeout, u32 timeout_ms, bool* timed_out) {
    if (timed_out)
        *timed_out = false;
    if (hwnd == 0xFFFFu) { // HWND_BROADCAST
        u32 targets[256];
        u32 n = 0;
        mew4g_mutex_lock(&g_window_lock);
        for (u32 i = 0; i < g_window_count && n < ARRAY_SIZE(targets); i++) {
            if (g_windows[i]->parent == 0)
                targets[n++] = g_windows[i]->handle;
        }
        mew4g_mutex_unlock(&g_window_lock);
        for (u32 i = 0; i < n; i++)
            send_message_impl(targets[i], msg, wp, lp, has_timeout, timeout_ms, nullptr);
        return 1;
    }
    Window* w = window_from_handle(hwnd);
    if (!w)
        return 0;
    typedef u32(MEW4GAPI *WndProc)(u32, u32, u32, u32);
    if (!w->wndproc)
        return 0;
    if (w->owner_thread != guest_thread_current_id()) {
        u32 self = guest_thread_current_id();
        SentMessage* sent = (SentMessage*)calloc(1, sizeof(SentMessage));
        if (!sent)
            return 0;
        sent->target_thread = w->owner_thread;
        sent->hwnd = hwnd; sent->message = msg; sent->wp = wp; sent->lp = lp;
        sent->in_queue = true;
        u64 deadline_ms = has_timeout ? (time_monotonic_ns() / 1000000ull + timeout_ms) : 0;
        mew4g_mutex_lock(&g_msgs.lock);
        SentMessage** link = &g_sent_messages;
        while (*link) link = &(*link)->next;
        *link = sent;
        mew4g_cond_broadcast(&g_msgs.cond);
        mew4g_mutex_unlock(&g_msgs.lock);
        wait_wake_signal();
        mew4g_mutex_lock(&g_msgs.lock);
        while (!sent->done) {
            if (guest_thread_process_exited() || !window_from_handle(hwnd) ||
                (has_timeout && (time_monotonic_ns() / 1000000ull) >= deadline_ms)) {
                bool free_now = false;
                if (sent->in_queue) {
                    SentMessage** cur = &g_sent_messages;
                    while (*cur) {
                        if (*cur == sent) {
                            *cur = sent->next;
                            break;
                        }
                        cur = &(*cur)->next;
                    }
                    sent->in_queue = false;
                    free_now = true;
                } else {
                    sent->abandoned = true;
                }
                if (has_timeout && timed_out && !sent->done)
                    *timed_out = true;
                mew4g_mutex_unlock(&g_msgs.lock);
                if (free_now)
                    free(sent);
                return 0;
            }
            bool has_incoming = false;
            for (SentMessage* sm = g_sent_messages; sm; sm = sm->next) {
                if (sm->target_thread == self) {
                    has_incoming = true;
                    break;
                }
            }
            if (has_incoming) {
                mew4g_mutex_unlock(&g_msgs.lock);
                dispatch_sent_messages();
                mew4g_mutex_lock(&g_msgs.lock);
                continue;
            }
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 10000000;
            if (ts.tv_nsec >= 1000000000) { ++ts.tv_sec; ts.tv_nsec -= 1000000000; }
            mew4g_cond_timedwait(&g_msgs.cond, &g_msgs.lock, &ts);
        }
        u32 result = sent->result;
        mew4g_mutex_unlock(&g_msgs.lock);
        free(sent);
        return result;
    }
    GuestCallFp fp;
    return ((WndProc)(uptr)w->wndproc)(hwnd, msg, wp, lp);
}

u32 MEW4GAPI SendMessageA(u32 hwnd, u32 msg, u32 wp, u32 lp) {
    return send_message_impl(hwnd, msg, wp, lp, false, 0, nullptr);
}

u32 MEW4GAPI SendMessageW(u32 hwnd, u32 msg, u32 wp, u32 lp) {
    return SendMessageA(hwnd, msg, wp, lp);
}

void MEW4GAPI PostQuitMessage(i32 code) {
    LOG_DEBUG("user32: PostQuitMessage(%d)", code);
    post_message(0, WM_QUIT, (u32)code, 0);
}

// Windows sends WM_SETCURSOR while retrieving client mouse input, not from
// the host event thread or when the application dispatches the mouse message.
static void set_cursor_for_mouse_message(const MSG& msg) {
    if (g_capture_hwnd || msg.message < WM_MOUSEMOVE || msg.message > WM_XBUTTONUP ||
        msg.message == WM_MOUSEWHEEL)
        return;
    Window* w = window_from_handle(msg.hwnd);
    if (!w)
        return;
    i32 x = (i16)(msg.lParam & 0xffff);
    i32 y = (i16)(msg.lParam >> 16);
    if (x < 0 || y < 0 || x >= w->w || y >= w->h)
        return;
    SendMessageA(msg.hwnd, WM_SETCURSOR, msg.hwnd,
                 HTCLIENT | (msg.message << 16));
}

i32 MEW4GAPI GetMessageA(MSG* msg, u32 hwnd, u32 min, u32 max) {
    if (!msg)
        return -1;
    if (hwnd && hwnd != (u32)-1 && !window_from_handle(hwnd)) {
        teb_set_last_error(1400); // ERROR_INVALID_WINDOW_HANDLE
        return -1;
    }
    u32 self = guest_thread_current_id();
    for (;;) {
        flush_cursor_visibility();
        dispatch_sent_messages();
        if (pop_message(msg, hwnd, min, max)) {
            set_cursor_for_mouse_message(*msg);
            LOG_DEBUG("user32: GetMessage -> hwnd=%08x msg=%04x", msg->hwnd, msg->message);
            if (msg->message == WM_QUIT)
                return 0;
            return 1;
        }
        if (guest_thread_process_exited()) {
            memset(msg, 0, sizeof(*msg));
            msg->message = WM_QUIT;
            return 0;
        }
        mew4g_mutex_lock(&g_msgs.lock);
        bool has_work = false;
        for (SentMessage* sm = g_sent_messages; sm; sm = sm->next) {
            if (sm->target_thread == self) {
                has_work = true;
                break;
            }
        }
        if (!has_work) {
            for (u32 i = 0; i < g_msgs.count; i++) {
                u32 at = (g_msgs.head + i) % ARRAY_SIZE(g_msgs.msgs);
                if (message_matches(&g_msgs.msgs[at], self, hwnd, min, max)) {
                    has_work = true;
                    break;
                }
            }
        }
        if (!has_work) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 10000000;
            if (ts.tv_nsec >= 1000000000) {
                ts.tv_sec++;
                ts.tv_nsec -= 1000000000;
            }
            mew4g_cond_timedwait(&g_msgs.cond, &g_msgs.lock, &ts);
        }
        mew4g_mutex_unlock(&g_msgs.lock);
    }
}

i32 MEW4GAPI GetMessageW(MSG* msg, u32 hwnd, u32 min, u32 max) {
    return GetMessageA(msg, hwnd, min, max);
}

BOOL MEW4GAPI PeekMessageA(MSG* msg, u32 hwnd, u32 min, u32 max, u32 remove) {
    if (!msg)
        return FALSE_;
    flush_cursor_visibility();
    dispatch_sent_messages();
    MSG tmp;
    bool have = (remove & PM_REMOVE) ? pop_message(&tmp, hwnd, min, max)
                                     : peek_message(&tmp, hwnd, min, max);
    if (!have) {
        if (guest_thread_process_exited()) {
            memset(msg, 0, sizeof(*msg));
            msg->message = WM_QUIT;
            return TRUE_;
        }
        return FALSE_;
    }
    if (remove & PM_REMOVE)
        set_cursor_for_mouse_message(tmp);
    *msg = tmp;
    g_last_msg_time = tmp.time;
    g_last_msg_pos = (u32)(u16)tmp.pt.x | ((u32)(u16)tmp.pt.y << 16);
    return TRUE_;
}

BOOL MEW4GAPI PeekMessageW(MSG* msg, u32 hwnd, u32 min, u32 max, u32 remove) {
    return PeekMessageA(msg, hwnd, min, max, remove);
}

BOOL MEW4GAPI TranslateMessage(const MSG* msg) {
    if (!msg)
        return FALSE_;
    if (msg->message != WM_KEYDOWN && msg->message != WM_SYSKEYDOWN)
        return FALSE_;
    // Text characters are posted straight from SDL's text input event (see
    // user32_on_sdl_event), which follows the host keyboard layout and already
    // has dead keys and composed input resolved. Translating the key here as
    // well posted a second character from a US-only table, so every printable
    // key produced a doubled - and on any other layout wrong - WM_CHAR.
    //
    // Only the characters that are not text input are generated here: the
    // editing and control keys, whose characters are identical on every
    // layout, and Windows produces them here too.
    u32 vk = msg->wParam;
    bool ctrl = (GetKeyState(0x11) & 0x8000) != 0; // VK_CONTROL, either side
    u32 ch = 0;
    switch (vk) {
    case 0x0D: ch = ctrl ? 0x0A : 0x0D; break; // VK_RETURN; Ctrl+Enter is LF
    case 0x09: ch = 0x09; break;               // VK_TAB
    case 0x08: ch = ctrl ? 0x7F : 0x08; break; // VK_BACK; Ctrl+Backspace is DEL
    case 0x1B: ch = 0x1B; break;               // VK_ESCAPE
    default:
        if (vk >= 'A' && vk <= 'Z' && ctrl)
            ch = vk - 'A' + 1; // Ctrl+letter: 0x01..0x1A on every layout
        break;
    }
    if (!ch)
        return FALSE_;
    post_message(msg->hwnd, msg->message == WM_SYSKEYDOWN ? WM_SYSCHAR : WM_CHAR,
                 ch, msg->lParam);
    return TRUE_;
}

u32 MEW4GAPI DispatchMessageA(const MSG* msg) {
    if (!msg || msg->message == WM_QUIT)
        return 0;
    if (msg->message == WM_TIMER && msg->lParam) {
        typedef void(MEW4GAPI *TimerProc)(u32, u32, u32, u32);
        GuestCallFp fp;
        ((TimerProc)(uptr)msg->lParam)(msg->hwnd, WM_TIMER, msg->wParam, time_get_tick_count());
        return 0;
    }
    // Keyboard state is applied by pop_message, when the message leaves the
    // queue (see apply_queued_key_state); dispatching it only runs the window
    // procedure. Do not apply it here as well, or a message that is retrieved
    // and then dispatched would move the state twice.
    u32 result = SendMessageA(msg->hwnd, msg->message, msg->wParam, msg->lParam);
    unpin_raw_message(*msg);
    if (msg->message == WM_INPUT && g_current_raw_handle == msg->lParam)
        g_current_raw_handle = 0;
    return result;
}

u32 MEW4GAPI DispatchMessageW(const MSG* msg) {
    return DispatchMessageA(msg);
}

static u32 def_window_proc_impl(u32 hwnd, u32 msg, u32 wp, u32 lp, bool wide) {
    switch (msg) {
    case 0x000C: { // WM_SETTEXT
        Window* w = window_from_handle(hwnd);
        if (!w)
            return FALSE_;
        if (lp) {
            if (wide) {
                utf16_to_utf8((const u16*)(uptr)lp, -1, w->title, sizeof(w->title));
            } else {
                const char* s = (const char*)(uptr)lp;
                usize n = strlen(s);
                if (n >= sizeof(w->title))
                    n = sizeof(w->title) - 1;
                memcpy(w->title, s, n);
                w->title[n] = 0;
            }
        } else {
            w->title[0] = 0;
        }
        if (w->sdl)
            ui_bridge_set_window_title(w->sdl, w->title);
        return TRUE_;
    }
    case 0x000D: { // WM_GETTEXT
        Window* w = window_from_handle(hwnd);
        if (!w || !lp || wp == 0)
            return 0;
        if (wide) {
            u16* dst = (u16*)(uptr)lp;
            utf8_to_utf16(w->title, -1, dst, (i32)wp);
            // Return the characters actually stored (truncation included), not
            // the untruncated length the caller has no room for.
            return (u32)string_len_w(dst);
        }
        char* dst = (char*)(uptr)lp;
        usize n = strlen(w->title);
        if (n >= wp)
            n = wp - 1;
        memcpy(dst, w->title, n);
        dst[n] = 0;
        return (u32)n;
    }
    case 0x000E: { // WM_GETTEXTLENGTH
        Window* w = window_from_handle(hwnd);
        if (!w)
            return 0;
        if (wide) {
            u16 tmp[256];
            i32 n = utf8_to_utf16(w->title, -1, tmp, ARRAY_SIZE(tmp));
            return (u32)(n >= 0 ? n : string_len_w(tmp));
        }
        return (u32)strlen(w->title);
    }
    case 0x0081: // WM_NCCREATE
        return TRUE_;
    case 0x0084: // WM_NCHITTEST
        return HTCLIENT;
    case 0x0086: // WM_NCACTIVATE
        return TRUE_;
    case 0x0020: { // WM_SETCURSOR
        Window* w = window_from_handle(hwnd);
        if (!w)
            return FALSE_;
        mew4g_mutex_lock(&g_classes_lock);
        WindowClass* c = find_class_locked(w->class_name);
        u32 cursor = c ? c->cursor : 0;
        mew4g_mutex_unlock(&g_classes_lock);
        if (cursor)
            SetCursor(cursor);
        return TRUE_;
    }
    case 0x0112: // WM_SYSCOMMAND
        if ((wp & 0xfff0u) == 0xf060u) { // SC_CLOSE
            SendMessageA(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        return 0;
    default:
        return 0;
    }
}

u32 MEW4GAPI DefWindowProcA(u32 hwnd, u32 msg, u32 wp, u32 lp) {
    return def_window_proc_impl(hwnd, msg, wp, lp, false);
}

u32 MEW4GAPI DefWindowProcW(u32 hwnd, u32 msg, u32 wp, u32 lp) {
    return def_window_proc_impl(hwnd, msg, wp, lp, true);
}

i32 MEW4GAPI MessageBoxA(u32 hwnd, const char* text, const char* caption, u32 type) {
    (void)hwnd;
    LOG_WARN("MessageBoxA caption='%s' text='%s'", caption ? caption : "",
             text ? text : "");
    if (MEW4G_NO_MESSAGE_BOX)
        return 1; // IDOK
    return ui_bridge_message_box(type, caption, text);
}

i32 MEW4GAPI MessageBoxW(u32 hwnd, const u16* text, const u16* caption, u32 type) {
    char t[1024];
    char c[256];
    t[0] = 0;
    c[0] = 0;
    if (text)
        utf16_to_utf8(text, -1, t, sizeof(t));
    if (caption)
        utf16_to_utf8(caption, -1, c, sizeof(c));
    return MessageBoxA(hwnd, t, c, type);
}

i32 MEW4GAPI GetWindowLongA(u32 hwnd, i32 index) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return 0;
    if (index >= 0) {
        if (w->wnd_extra_bytes && index <= w->wnd_extra_size - 4) {
            i32 val = 0;
            memcpy(&val, w->wnd_extra_bytes + index, 4);
            return val;
        }
        return 0;
    }
    switch (index) {
    case -4: return (i32)w->wndproc;
    case -6: return (i32)(w->instance ? w->instance : 0x00400000u); // GWLP_HINSTANCE
    case -8: return (i32)w->parent; // GWLP_HWNDPARENT
    case -12: return (i32)(w->control_id ? w->control_id : w->menu); // GWLP_ID
    case -16: return (i32)w->style; // GWL_STYLE
    case -20: return (i32)w->exstyle; // GWL_EXSTYLE
    case -21: return (i32)w->userdata;
    default: return 0;
    }
}

i32 MEW4GAPI SetWindowLongA(u32 hwnd, i32 index, i32 value) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return 0;
    if (index >= 0) {
        if (w->wnd_extra_bytes && index <= w->wnd_extra_size - 4) {
            i32 old = 0;
            memcpy(&old, w->wnd_extra_bytes + index, 4);
            memcpy(w->wnd_extra_bytes + index, &value, 4);
            return old;
        }
        return 0;
    }
    i32 old = 0;
    if (index == -4) {
        old = (i32)w->wndproc;
        w->wndproc = (u32)value;
        LOG_DEBUG("user32: SetWindowLongA(%08x, GWL_WNDPROC, %08x)", hwnd, (u32)value);
    } else if (index == -6) {
        old = (i32)(w->instance ? w->instance : 0x00400000u);
        w->instance = (u32)value;
    } else if (index == -8) {
        old = (i32)w->parent;
        w->parent = (u32)value;
    } else if (index == -12) {
        old = (i32)w->control_id;
        w->control_id = (u32)value;
    } else if (index == -21) {
        old = (i32)w->userdata;
        w->userdata = (u32)value;
    } else if (index == -16) {
        old = (i32)w->style;
        u32 old_style = w->style;
        w->style = (u32)value;
        // Fullscreen is tracked separately from style; DXVK owns it on Vulkan.
        window_sync_border(w->sdl, w->style);
        // Games that toggle fullscreen by destroying and recreating their D3D
        // device (Sonic Mania) return to a framed window without sending the
        // WSI leave-fullscreen event. Detect the borderless -> framed style
        // transition so SDL exits desktop fullscreen and applies the pending
        // windowed geometry instead of remaining stuck fullscreen.
        bool was_borderless = (old_style & WS_POPUP_) &&
                              !(old_style & (WS_CAPTION_ | WS_THICKFRAME_));
        bool now_framed = (w->style & (WS_CAPTION_ | WS_THICKFRAME_)) != 0;
        if (w->sdl && was_borderless && now_framed) {
            user32_force_clear_dxvk_fullscreen(w->sdl);
            ui_bridge_set_window_fullscreen(w->sdl, false, 0, 0, 0);
        }
    } else if (index == -20) {
        old = (i32)w->exstyle;
        w->exstyle = (u32)value;
    }
    return old;
}

u32 MEW4GAPI GetForegroundWindow(void) {
    return foreground_window();
}

} // extern "C"
