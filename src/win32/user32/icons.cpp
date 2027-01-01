#include "internal.h"

// ---------------------------------------------------------------------------
// Class info, icons, cursors, carets and accelerators
// ---------------------------------------------------------------------------

BOOL MEW4GAPI GetClassInfoA(u32 inst, const char* name, WNDCLASSA* out) {
    (void)inst;
    if (!out)
        return FALSE_;
    mew4g_mutex_lock(&g_classes_lock);
    WindowClass* c = find_class_locked(name);
    if (!c) {
        mew4g_mutex_unlock(&g_classes_lock);
        return FALSE_;
    }
    memset(out, 0, sizeof(*out));
    out->style = c->style;
    out->lpfnWndProc = (void*)(uptr)c->wndproc;
    out->cbClsExtra = c->cls_extra;
    out->cbWndExtra = c->wnd_extra;
    out->hInstance = c->instance;
    out->hIcon = c->icon;
    out->hCursor = c->cursor;
    out->hbrBackground = c->background;
    out->lpszMenuName = c->menu_name[0] ? c->menu_name : nullptr;
    out->lpszClassName = c->name;
    mew4g_mutex_unlock(&g_classes_lock);
    return TRUE_;
}

BOOL MEW4GAPI GetClassInfoW(u32 inst, const u16* name, WNDCLASSW* out) {
    (void)inst;
    if (!name || !out)
        return FALSE_;
    char tmp[128];
    const char* lookup = nullptr;
    if ((uptr)name <= 0xFFFFu) {
        lookup = (const char*)(uptr)name;
    } else {
        utf16_to_utf8(name, -1, tmp, sizeof(tmp));
        lookup = tmp;
    }
    mew4g_mutex_lock(&g_classes_lock);
    WindowClass* c = find_class_locked(lookup);
    if (!c) {
        mew4g_mutex_unlock(&g_classes_lock);
        return FALSE_;
    }
    memset(out, 0, sizeof(*out));
    out->style = c->style;
    out->lpfnWndProc = (void*)(uptr)c->wndproc;
    out->cbClsExtra = c->cls_extra;
    out->cbWndExtra = c->wnd_extra;
    out->hInstance = c->instance;
    out->hIcon = c->icon;
    out->hCursor = c->cursor;
    out->hbrBackground = c->background;
    out->lpszClassName = c->name_w;
    mew4g_mutex_unlock(&g_classes_lock);
    return TRUE_;
}

BOOL MEW4GAPI GetClassInfoExW(u32 inst, const u16* name, WNDCLASSEXW* out) {
    if (!out)
        return FALSE_;
    WNDCLASSW w = {};
    if (!GetClassInfoW(inst, name, &w))
        return FALSE_;
    u32 cb = out->cbSize;
    memset(out, 0, sizeof(*out));
    out->cbSize = cb;
    out->style = w.style;
    out->lpfnWndProc = (void*)(uptr)w.lpfnWndProc;
    out->cbClsExtra = w.cbClsExtra;
    out->cbWndExtra = w.cbWndExtra;
    out->hInstance = w.hInstance;
    out->hIcon = w.hIcon;
    out->hCursor = w.hCursor;
    out->hbrBackground = w.hbrBackground;
    out->lpszClassName = w.lpszClassName;
    out->hIconSm = w.hIcon;
    return TRUE_;
}

u32 MEW4GAPI GetClassLongA(u32 hwnd, i32 index) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return 0;
    mew4g_mutex_lock(&g_classes_lock);
    WindowClass* c = find_class_locked(w->class_name);
    if (!c) {
        mew4g_mutex_unlock(&g_classes_lock);
        return 0;
    }
    u32 res = 0;
    if (index >= 0) {
        if (c->cls_extra_bytes && index <= c->cls_extra - 4)
            memcpy(&res, c->cls_extra_bytes + index, 4);
    } else {
        switch (index) {
        case -8: res = (u32)(uptr)(c->menu_name[0] ? c->menu_name : nullptr); break;
        case -10: res = c->background; break;
        case -12: res = c->cursor; break;
        case -14: res = c->icon; break;
        case -16: res = c->instance; break;
        case -24: res = c->wndproc; break;
        case -26: res = c->style; break;
        case -18: res = (u32)c->wnd_extra; break;
        case -20: res = (u32)c->cls_extra; break;
        case -32: res = 0xC000u + (u32)(c - g_classes); break;
        default: res = 0; break;
        }
    }
    mew4g_mutex_unlock(&g_classes_lock);
    return res;
}

u32 MEW4GAPI GetClassLongW(u32 hwnd, i32 index) {
    return GetClassLongA(hwnd, index);
}

u32 MEW4GAPI SetClassLongA(u32 hwnd, i32 index, u32 value) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return 0;
    mew4g_mutex_lock(&g_classes_lock);
    WindowClass* c = find_class_locked(w->class_name);
    if (!c) {
        mew4g_mutex_unlock(&g_classes_lock);
        return 0;
    }
    u32 old = 0;
    if (index >= 0) {
        if (c->cls_extra_bytes && index <= c->cls_extra - 4) {
            memcpy(&old, c->cls_extra_bytes + index, 4);
            memcpy(c->cls_extra_bytes + index, &value, 4);
        }
    } else {
        switch (index) {
        case -10: old = c->background; c->background = value; break;
        case -12: old = c->cursor; c->cursor = value; break;
        case -14: old = c->icon; c->icon = value; break;
        case -16: old = c->instance; c->instance = value; break;
        case -24: old = c->wndproc; c->wndproc = value; break;
        case -26: old = c->style; c->style = value; break;
        case -18: old = (u32)c->wnd_extra; c->wnd_extra = (i32)value; break;
        case -20: {
            if (value > 4096) {
                teb_set_last_error(ERROR_INVALID_PARAMETER);
                break;
            }
            u8* bytes = value ? (u8*)calloc(1, value) : nullptr;
            if (value && !bytes) {
                teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
                break;
            }
            old = (u32)c->cls_extra;
            if (bytes && c->cls_extra_bytes) {
                usize copy = value < old ? value : old;
                memcpy(bytes, c->cls_extra_bytes, copy);
            }
            free(c->cls_extra_bytes);
            c->cls_extra_bytes = bytes;
            c->cls_extra = (i32)value;
            break;
        }
        default: old = 0; break;
        }
    }
    mew4g_mutex_unlock(&g_classes_lock);
    return old;
}


IconObj_* icon_from_handle(u32 hicon) {
    return (IconObj_*)handle_get(hicon, HANDLE_ICON);
}

u32 icon_create(u32 bitmap, bool cursor) {
    IconObj_* ico = (IconObj_*)calloc(1, sizeof(IconObj_));
    if (!ico)
        return 0;
    ico->bitmap = bitmap;
    ico->width = 32;
    ico->height = 32;
    ico->cursor = cursor;
    u32 h = handle_alloc(HANDLE_ICON, ico);
    if (!h) {
        free(ico);
        return 0;
    }
    return h;
}

// LoadIcon follows an RT_GROUP_ICON to pick the first image's dimensions. The
// runtime has no .ico decoder, so the icon carries a blank bitmap but is a
// real, destroyable icon handle that WM_SETICON/DrawIcon can use.
u32 load_icon_resource(u32 inst, u32 name_id, const char* name_str) {
    Module* m = inst ? module_find_by_base(inst) : module_main();
    if (!m)
        return 0;
    const ImageResourceDataEntry* entry = nullptr;
    i32 width = 32, height = 32;
    if (resource_find(m, 14 /* RT_GROUP_ICON */, nullptr, name_id, name_str, &entry) &&
        entry) {
        u32 size = resource_size(m, (u32)(uptr)entry);
        const u8* data = (const u8*)resource_load(m, (u32)(uptr)entry);
        if (data && size >= 20 && *(const u16*)(data + 4) != 0) {
            width = data[6] ? data[6] : 256;
            height = data[7] ? data[7] : 256;
        }
    } else if (!resource_find(m, 3 /* RT_ICON */, nullptr, name_id, name_str, &entry) ||
               !entry) {
        return 0;
    }
    u32 bitmap = gdi_bitmap_new(width, height);
    u32 handle = icon_create(bitmap, false);
    IconObj_* ico = icon_from_handle(handle);
    if (ico) {
        ico->width = width;
        ico->height = height;
    }
    return handle;
}

void apply_cursor_shape(u32 cursor) {
    IconObj_* ico = icon_from_handle(cursor);
    ui_bridge_select_cursor(ico && ico->cursor ? ico->sdl_cursor : nullptr);
}

u32 MEW4GAPI CreateCursor(u32 instance, i32 hot_x, i32 hot_y, i32 width, i32 height,
                          const void* and_bits, const void* xor_bits) {
    (void)instance;
    if (!and_bits || !xor_bits || width <= 0 || height <= 0 || width > 1024 ||
        height > 1024 || hot_x < 0 || hot_y < 0 || hot_x >= width || hot_y >= height)
        return 0;
    // Win32 monochrome masks have WORD-aligned rows. SDL requires byte-aligned
    // rows and represents black, white, transparent and inverted identically.
    i32 padded_width = (width + 7) & ~7;
    size_t src_pitch = ((size_t)width + 15) / 16 * 2;
    size_t dst_pitch = (size_t)padded_width / 8;
    size_t bytes = dst_pitch * (size_t)height;
    u8* data = (u8*)calloc(2, bytes);
    if (!data) return 0;
    u8* mask = data + bytes;
    const u8* a = (const u8*)and_bits;
    const u8* x = (const u8*)xor_bits;
    for (i32 y = 0; y < height; ++y) {
        for (i32 col = 0; col < width; ++col) {
            u8 bit = (u8)(0x80u >> (col & 7));
            bool av = (a[(size_t)y * src_pitch + col / 8] & bit) != 0;
            bool xv = (x[(size_t)y * src_pitch + col / 8] & bit) != 0;
            size_t pos = (size_t)y * dst_pitch + col / 8;
            if (!av) mask[pos] |= bit;
            if (av == xv) data[pos] |= bit;
        }
    }
    void* sdl = ui_bridge_create_cursor(data, mask, padded_width, height, hot_x, hot_y);
    free(data);
    if (!sdl) return 0;
    u32 handle = icon_create(0, true);
    IconObj_* ico = icon_from_handle(handle);
    if (!ico) { ui_bridge_destroy_cursor(sdl); return 0; }
    ico->width = width; ico->height = height; ico->hot_x = hot_x; ico->hot_y = hot_y;
    ico->sdl_cursor = sdl;
    return handle;
}

u32 MEW4GAPI gdi_bitmap_clone(u32 hbm);
extern "C" BOOL MEW4GAPI DeleteObject(u32 obj);

u32 MEW4GAPI CreateIconIndirect(const void* info) {
    if (!info)
        return 0;
    const u8* p = (const u8*)info;
    BOOL is_icon = *(const BOOL*)p;
    u32 hot_x = *(const u32*)(p + 4);
    u32 hot_y = *(const u32*)(p + 8);
    u32 hbm_mask = *(const u32*)(p + 12);
    u32 hbm_color = *(const u32*)(p + 16);
    if (is_icon) {
        u32 src_bm = hbm_color ? hbm_color : hbm_mask;
        u32 cloned = src_bm ? gdi_bitmap_clone(src_bm) : 0;
        return icon_create(cloned ? cloned : src_bm, false);
    }
    const u32* pixels; i32 w, h, pitch;
    if (!hbm_color || !gdi_bitmap_pixels(hbm_color, &pixels, &w, &h, &pitch) ||
        w <= 0 || h <= 0 || w > 1024 || h > 1024 || hot_x >= (u32)w || hot_y >= (u32)h)
        return 0;
    const u32* mask = nullptr; i32 mw = 0, mh = 0, mp = 0;
    if (hbm_mask && !gdi_bitmap_pixels(hbm_mask, &mask, &mw, &mh, &mp)) return 0;
    u32* copy = (u32*)malloc((size_t)w * (size_t)h * sizeof(u32));
    if (!copy) return 0;
    bool has_alpha = false, has_transparency = false;
    for (i32 y = 0; y < h; ++y)
        for (i32 x = 0; x < w; ++x) {
            u32 pixel = pixels[(size_t)y * pitch + x];
            copy[(size_t)y * w + x] = pixel;
            if (pixel >> 24) has_alpha = true;
            if ((pixel >> 24) != 255) has_transparency = true;
        }
    if (!has_alpha || (mask && !has_transparency))
        for (i32 y = 0; y < h; ++y)
            for (i32 x = 0; x < w; ++x) {
                u32& pixel = copy[(size_t)y * w + x];
                bool transparent = mask && x < mw && y < mh &&
                                   (mask[(size_t)y * mp + x] & 0xffffff);
                pixel = (pixel & 0xffffffu) | (transparent ? 0 : 0xff000000u);
            }
    void* sdl = ui_bridge_create_color_cursor(copy, w, h, w, hot_x, hot_y);
    free(copy);
    if (!sdl) return 0;
    u32 cloned_color = gdi_bitmap_clone(hbm_color);
    u32 handle = icon_create(cloned_color ? cloned_color : hbm_color, true);
    IconObj_* ico = icon_from_handle(handle);
    if (!ico) { ui_bridge_destroy_cursor(sdl); return 0; }
    ico->width = w; ico->height = h; ico->hot_x = hot_x; ico->hot_y = hot_y;
    ico->sdl_cursor = sdl;
    return handle;
}

u32 MEW4GAPI gdi_bitmap_clone(u32 hbm);

BOOL MEW4GAPI GetIconInfo(u32 hicon, void* info) {
    IconObj_* ico = icon_from_handle(hicon);
    if (!ico || !info)
        return FALSE_;
    // Windows hands out copies; the caller owns and deletes them. Returning
    // the icon's internal bitmap made DeleteObject destroy it under the icon.
    u32 color = ico->bitmap ? gdi_bitmap_clone(ico->bitmap) : 0;
    if (ico->bitmap && !color)
        return FALSE_;
    // Windows always fills the mask bitmap; callers commonly pass it to
    // DeleteObject, so hand out a real (empty) monochrome bitmap too.
    i32 mask_w = ico->width > 0 ? ico->width : 32;
    i32 mask_h = ico->height > 0 ? ico->height : 32;
    u32 mask = gdi_bitmap_new(mask_w, mask_h);
    u8* p = (u8*)info;
    memset(p, 0, 20);
    *(BOOL*)p = ico->cursor ? 0 : 1;
    *(u32*)(p + 4) = ico->hot_x;
    *(u32*)(p + 8) = ico->hot_y;
    *(u32*)(p + 12) = mask;
    *(u32*)(p + 16) = color;
    return TRUE_;
}

BOOL MEW4GAPI DestroyIcon(u32 hicon) {
    void* ptr = nullptr;
    HandleType type = HANDLE_NONE;
    if (!handle_close(hicon, &ptr, &type) || type != HANDLE_ICON || !ptr)
        return FALSE_;
    IconObj_* ico = (IconObj_*)ptr;
    u32 expected = hicon;
    if (__atomic_compare_exchange_n(&g_cursor_handle, &expected, 0, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        ui_bridge_select_cursor(nullptr);
        apply_cursor_visibility();
    }
    if (ico->bitmap)
        DeleteObject(ico->bitmap);
    ui_bridge_destroy_cursor(ico->sdl_cursor);
    free(ico);
    return TRUE_;
}

BOOL MEW4GAPI DestroyCursor(u32 hcursor) {
    return DestroyIcon(hcursor);
}

u32 MEW4GAPI LoadCursorFromFileW(const u16* path) {
    if (!path)
        return 0;
    char utf8[512];
    utf16_to_utf8(path, -1, utf8, sizeof(utf8));
    u32 bmp = gdi_bitmap_load_file(utf8);
    return icon_create(bmp, true);
}

u32 MEW4GAPI LoadCursorFromFileA(const char* path) {
    if (!path || !*path)
        return 0;
    u16 wide[512];
    if (utf8_to_utf16(path, -1, wide, ARRAY_SIZE(wide)) <= 0)
        return 0;
    return LoadCursorFromFileW(wide);
}

BOOL MEW4GAPI DrawIcon(u32 hdc, i32 x, i32 y, u32 hicon) {
    IconObj_* ico = icon_from_handle(hicon);
    if (!ico || !ico->bitmap)
        return FALSE_;
    return gdi_draw_bitmap(hdc, ico->bitmap, x, y, 0, 0) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI DrawIconEx(u32 hdc, i32 x, i32 y, u32 hicon, i32 cx, i32 cy,
                         u32 step, u32 flicker, u32 rop) {
    (void)step; (void)flicker; (void)rop;
    IconObj_* ico = icon_from_handle(hicon);
    if (!ico || !ico->bitmap)
        return FALSE_;
    return gdi_draw_bitmap(hdc, ico->bitmap, x, y, cx, cy) ? TRUE_ : FALSE_;
}

CaretState_ g_caret = {false, false, 0, 0, 2, 16, 530, 0, 0};

BOOL MEW4GAPI CreateCaret(u32 hwnd, u32 bitmap, i32 w, i32 h) {
    (void)bitmap;
    g_caret.created = true;
    g_caret.visible = false;
    g_caret.w = w ? w : 2;
    g_caret.h = h ? h : 16;
    g_caret.hwnd = hwnd;
    g_caret.owner_thread = guest_thread_current_id();
    return TRUE_;
}

BOOL MEW4GAPI DestroyCaret(void) {
    g_caret.created = false;
    g_caret.visible = false;
    g_caret.hwnd = 0;
    g_caret.owner_thread = 0;
    return TRUE_;
}

BOOL MEW4GAPI ShowCaret(u32 hwnd) {
    (void)hwnd;
    g_caret.visible = true;
    return TRUE_;
}

BOOL MEW4GAPI HideCaret(u32 hwnd) {
    (void)hwnd;
    g_caret.visible = false;
    return TRUE_;
}

BOOL MEW4GAPI SetCaretPos(i32 x, i32 y) {
    g_caret.x = x;
    g_caret.y = y;
    return TRUE_;
}

u32 MEW4GAPI GetCaretBlinkTime(void) {
    return g_caret.blink_ms;
}

BOOL MEW4GAPI SetCaretBlinkTime(u32 ms) {
    g_caret.blink_ms = ms;
    return TRUE_;
}


u32 MEW4GAPI CreateAcceleratorTableW(const void* accel, i32 count) {
    if (!accel || count <= 0)
        return 0;
    AccelObj_* a = (AccelObj_*)calloc(1, sizeof(AccelObj_));
    if (!a)
        return 0;
    a->data = (u8*)malloc((usize)count * 6);
    if (!a->data) {
        free(a);
        return 0;
    }
    memcpy(a->data, accel, (usize)count * 6);
    a->count = (u32)count;
    u32 h = handle_alloc(HANDLE_ACCEL, a);
    if (!h) {
        free(a->data);
        free(a);
        return 0;
    }
    return h;
}

BOOL MEW4GAPI DestroyAcceleratorTable(u32 haccel) {
    void* p = handle_get(haccel, HANDLE_ACCEL);
    if (!p)
        return FALSE_;
    AccelObj_* a = (AccelObj_*)p;
    free(a->data);
    handle_close(haccel, nullptr, nullptr);
    free(a);
    return TRUE_;
}

u32 MEW4GAPI LoadAcceleratorsW(u32 inst, const u16* name) {
    (void)inst; (void)name;
    static const u8 dummy[6] = {0, 0, 0, 0, 0, 0};
    return CreateAcceleratorTableW(dummy, 1);
}

i32 MEW4GAPI TranslateAcceleratorW(u32 hwnd, u32 haccel, MSG* msg) {
    AccelObj_* a = (AccelObj_*)(msg ? handle_get(haccel, HANDLE_ACCEL) : nullptr);
    if (!a || !msg || !a->count)
        return 0;
    bool is_key = (msg->message == WM_KEYDOWN || msg->message == WM_SYSKEYDOWN);
    bool is_char = (msg->message == WM_CHAR || msg->message == WM_SYSCHAR);
    if (!is_key && !is_char)
        return 0;
    u32 key = msg->wParam & 0xffff;
    bool shift_down = (GetKeyState(0x10) & 0x8000) != 0;
    bool ctrl_down = (GetKeyState(0x11) & 0x8000) != 0;
    bool alt_down = (GetKeyState(0x12) & 0x8000) != 0 || (msg->lParam & 0x20000000u) != 0;
    for (u32 i = 0; i < a->count; i++) {
        const u8* e = a->data + i * 6;
        u8 fVirt = e[0];
        u16 vk = *(const u16*)(e + 2);
        u16 cmd = *(const u16*)(e + 4);
        bool want_virt = (fVirt & 0x01) != 0; // FVIRTKEY
        if (want_virt ? !is_key : !is_char)
            continue;
        if (want_virt) {
            bool want_shift = (fVirt & 0x04) != 0; // FSHIFT
            bool want_ctrl = (fVirt & 0x08) != 0;  // FCONTROL
            bool want_alt = (fVirt & 0x10) != 0;   // FALT
            if (want_shift != shift_down || want_ctrl != ctrl_down || want_alt != alt_down)
                continue;
        } else {
            bool want_alt = (fVirt & 0x10) != 0;
            if (want_alt != alt_down)
                continue;
        }
        if (vk != key)
            continue;
        post_message(hwnd, 0x0111 /*WM_COMMAND*/, (u32)cmd | (1u << 16), 0);
        return 1;
    }
    return 0;
}

i32 MEW4GAPI TranslateMDISysAccel(u32 hwnd, MSG* msg) {
    (void)hwnd; (void)msg;
    return 0;
}

