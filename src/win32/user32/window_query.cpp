#include "internal.h"

// ---------------------------------------------------------------------------
// Window/class queries, update region, scroll bars, properties, clipboard
// ---------------------------------------------------------------------------


extern "C" u32 MEW4GAPI GetDC(u32 hwnd);

u32 MEW4GAPI GetWindow(u32 hwnd, u32 cmd) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return 0;
    if (cmd == 4) // GW_OWNER
        return 0;
    // Every other walk of g_windows holds this lock: another guest thread may
    // destroy a window and free its Window while we enumerate. w is only
    // compared by pointer here, never dereferenced.
    u32 result = 0;
    mew4g_mutex_lock(&g_window_lock);
    if (cmd == 5) { // GW_CHILD
        for (u32 i = 0; i < g_window_count; i++) {
            if (g_windows[i]->parent == hwnd) {
                result = g_windows[i]->handle;
                break;
            }
        }
    } else {
        u32 idx = 0xffffffffu;
        u32 parent = 0;
        for (u32 i = 0; i < g_window_count; i++)
            if (g_windows[i] == w) { idx = i; parent = g_windows[i]->parent; break; }
        if (idx != 0xffffffffu) {
            if (cmd == 0) { // GW_HWNDFIRST
                for (u32 i = 0; i < g_window_count; i++)
                    if (g_windows[i]->parent == parent) { result = g_windows[i]->handle; break; }
            } else if (cmd == 1) { // GW_HWNDLAST
                for (u32 i = g_window_count; i > 0; i--)
                    if (g_windows[i - 1]->parent == parent) { result = g_windows[i - 1]->handle; break; }
            } else if (cmd == 2) { // GW_HWNDNEXT
                for (u32 i = idx + 1; i < g_window_count; i++)
                    if (g_windows[i]->parent == parent) { result = g_windows[i]->handle; break; }
            } else if (cmd == 3) { // GW_HWNDPREV
                for (u32 i = idx; i > 0; i--)
                    if (g_windows[i - 1]->parent == parent) { result = g_windows[i - 1]->handle; break; }
            } else if (cmd == 6) {
                result = hwnd;
            }
        }
    }
    mew4g_mutex_unlock(&g_window_lock);
    return result;
}

i32 MEW4GAPI GetDlgCtrlID(u32 hwnd) {
    Window* w = window_from_handle(hwnd);
    return w ? (i32)w->control_id : 0;
}

i32 MEW4GAPI GetClassNameW(u32 hwnd, u16* buf, i32 cap) {
    char tmp[128];
    i32 n = GetClassNameA(hwnd, tmp, sizeof(tmp));
    if (n <= 0 || !buf || cap <= 0)
        return 0;
    utf8_to_utf16(tmp, -1, buf, cap);
    return string_len_w(buf);
}

i32 MEW4GAPI GetWindowTextLengthW(u32 hwnd) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return 0;
    return utf8_to_utf16(w->title, -1, nullptr, 0);
}

BOOL MEW4GAPI IsWindowEnabled(u32 hwnd) {
    Window* w = window_from_handle(hwnd);
    return w && w->enabled ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI IsZoomed(u32 hwnd) {
    Window* w = window_from_handle(hwnd);
    return w && w->zoomed ? TRUE_ : FALSE_;
}

u32 MEW4GAPI GetWindowDC(u32 hwnd) {
    return GetDC(hwnd);
}

u32 MEW4GAPI GetDCEx(u32 hwnd, u32 hrgn, u32 flags) {
    (void)hrgn; (void)flags;
    return GetDC(hwnd);
}

u32 MEW4GAPI WindowFromPoint(POINT pt) {
    // Walk the list under the lock: guest threads destroy windows while other
    // threads hit-test, and an unlocked walk dereferenced freed Window objects.
    // Children are skipped - their coordinates are parent-relative, so they
    // cannot be matched against a screen point.
    u32 found = 0;
    mew4g_mutex_lock(&g_window_lock);
    for (u32 i = g_window_count; i-- > 0;) {
        Window* w = g_windows[i];
        if (!w || !w->visible || w->parent)
            continue;
        RECT frame = window_frame(w);
        if (pt.x >= w->x && pt.x < w->x + frame.left + w->w + frame.right &&
            pt.y >= w->y && pt.y < w->y + frame.top + w->h + frame.bottom) {
            found = w->handle;
            break;
        }
    }
    mew4g_mutex_unlock(&g_window_lock);
    return found;
}

u32 MEW4GAPI ChildWindowFromPoint(u32 hwnd, POINT pt) {
    u32 found = hwnd;
    mew4g_mutex_lock(&g_window_lock);
    for (u32 i = 0; i < g_window_count; i++) {
        Window* w = g_windows[i];
        if (!w || w->parent != hwnd)
            continue;
        if (pt.x >= w->x && pt.x < w->x + w->w && pt.y >= w->y && pt.y < w->y + w->h) {
            found = w->handle;
            break;
        }
    }
    mew4g_mutex_unlock(&g_window_lock);
    return found;
}

BOOL MEW4GAPI BringWindowToTop(u32 hwnd) {
    return window_from_handle(hwnd) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI FlashWindow(u32 hwnd, BOOL invert) {
    (void)invert;
    return window_from_handle(hwnd) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI ValidateRect(u32 hwnd, const RECT* rect) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return FALSE_;
    (void)rect;
    w->has_update = false;
    return TRUE_;
}

BOOL MEW4GAPI RedrawWindow(u32 hwnd, const RECT* rect, u32 hrgn, u32 flags) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return FALSE_;
    (void)hrgn;
    if (flags & 0x1) { // RDW_INVALIDATE
        w->has_update = true;
        if (rect)
            w->update = *rect;
        else {
            w->update.left = 0;
            w->update.top = 0;
            w->update.right = w->w;
            w->update.bottom = w->h;
        }
    }
    if (flags & 0x0100u) // RDW_UPDATENOW
        post_message(hwnd, WM_PAINT, 0, 0);
    return TRUE_;
}

BOOL MEW4GAPI GetUpdateRect(u32 hwnd, RECT* rect, BOOL erase) {
    (void)erase;
    Window* w = window_from_handle(hwnd);
    if (!w)
        return FALSE_;
    RECT empty = {0, 0, 0, 0};
    if (!rect)
        rect = &empty;
    if (w->has_update) {
        *rect = w->update;
        return TRUE_;
    }
    *rect = empty;
    return FALSE_;
}

i32 MEW4GAPI GetUpdateRgn(u32 hwnd, u32 hrgn, BOOL erase) {
    (void)erase;
    Window* w = window_from_handle(hwnd);
    if (!w)
        return 0;
    RECT r;
    if (w->has_update) {
        r = w->update;
    } else {
        r.left = r.top = r.right = r.bottom = 0;
    }
    gdi_region_set_rect(hrgn, &r);
    return w->has_update ? 2 : 1;
}

BOOL MEW4GAPI ScrollWindow(u32 hwnd, i32 dx, i32 dy, const RECT* rect, const RECT* clip) {
    (void)dx; (void)dy; (void)clip;
    Window* w = window_from_handle(hwnd);
    if (!w)
        return FALSE_;
    w->has_update = true;
    if (rect)
        w->update = *rect;
    else {
        w->update.left = 0;
        w->update.top = 0;
        w->update.right = w->w;
        w->update.bottom = w->h;
    }
    return TRUE_;
}

BOOL MEW4GAPI GetScrollInfo(u32 hwnd, i32 bar, ScrollInfo_* info) {
    Window* w = window_from_handle(hwnd);
    if (!w || !info || (bar != 0 && bar != 1))
        return FALSE_;
    if (info->fMask & 0x1) {
        info->nMin = w->scroll_min[bar];
        info->nMax = w->scroll_max[bar];
    }
    if (info->fMask & 0x2)
        info->nPage = (u32)w->scroll_page[bar];
    if (info->fMask & 0x4)
        info->nPos = w->scroll_pos[bar];
    if (info->fMask & 0x10)
        info->nTrackPos = w->scroll_pos[bar];
    return TRUE_;
}

i32 MEW4GAPI SetScrollInfo(u32 hwnd, i32 bar, const ScrollInfo_* info, BOOL redraw) {
    (void)redraw;
    Window* w = window_from_handle(hwnd);
    if (!w || !info || (bar != 0 && bar != 1))
        return 0;
    if (info->fMask & 0x1) {
        w->scroll_min[bar] = info->nMin;
        w->scroll_max[bar] = info->nMax;
    }
    if (info->fMask & 0x2)
        w->scroll_page[bar] = (i32)info->nPage;
    if (info->fMask & 0x4) {
        i32 p = info->nPos;
        if (p < w->scroll_min[bar]) p = w->scroll_min[bar];
        i32 hi = w->scroll_max[bar] - w->scroll_page[bar] + 1;
        if (p > hi) p = hi;
        w->scroll_pos[bar] = p;
    }
    return w->scroll_pos[bar];
}

BOOL MEW4GAPI SetWindowRgn(u32 hwnd, u32 hrgn, BOOL redraw) {
    (void)redraw;
    Window* w = window_from_handle(hwnd);
    if (!w)
        return FALSE_;
    w->window_rgn = hrgn;
    return TRUE_;
}

WinProp_ g_props[128];
mew4g_mutex_t g_props_lock = MEW4G_MUTEX_INITIALIZER;

static bool utf16_iequal_(const u16* a, const u16* b) {
    if (!a || !b)
        return false;
    while (*a && *b) {
        u16 ca = *a++;
        u16 cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (u16)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (u16)(cb + ('a' - 'A'));
        if (ca != cb)
            return false;
    }
    return *a == *b;
}

static bool prop_matches_(const WinProp_* p, u32 hwnd, const u16* name) {
    if (!p->used || p->hwnd != hwnd)
        return false;
    if ((uptr)name <= 0xFFFFu)
        return p->is_atom && p->atom == (u16)(uptr)name;
    return !p->is_atom && utf16_iequal_(p->name, name);
}

void purge_window_props(u32 hwnd) {
    mew4g_mutex_lock(&g_props_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_props); i++) {
        if (g_props[i].used && g_props[i].hwnd == hwnd) {
            g_props[i].used = false;
            g_props[i].data = nullptr;
        }
    }
    mew4g_mutex_unlock(&g_props_lock);
}

BOOL MEW4GAPI SetPropW(u32 hwnd, const u16* name, void* data) {
    if (!window_from_handle(hwnd) || !name)
        return FALSE_;
    bool is_atom = (uptr)name <= 0xFFFFu;
    mew4g_mutex_lock(&g_props_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_props); i++) {
        if (prop_matches_(&g_props[i], hwnd, name)) {
            g_props[i].data = data;
            mew4g_mutex_unlock(&g_props_lock);
            return TRUE_;
        }
    }
    for (u32 i = 0; i < ARRAY_SIZE(g_props); i++) {
        if (!g_props[i].used) {
            g_props[i].used = true;
            g_props[i].is_atom = is_atom;
            g_props[i].hwnd = hwnd;
            g_props[i].data = data;
            if (is_atom) {
                g_props[i].atom = (u16)(uptr)name;
                g_props[i].name[0] = 0;
            } else {
                g_props[i].atom = 0;
                usize n = 0;
                while (name[n] && n + 1 < ARRAY_SIZE(g_props[i].name)) {
                    g_props[i].name[n] = name[n];
                    n++;
                }
                g_props[i].name[n] = 0;
            }
            mew4g_mutex_unlock(&g_props_lock);
            return TRUE_;
        }
    }
    mew4g_mutex_unlock(&g_props_lock);
    return FALSE_;
}

void* MEW4GAPI GetPropW(u32 hwnd, const u16* name) {
    if (!name)
        return nullptr;
    mew4g_mutex_lock(&g_props_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_props); i++) {
        if (prop_matches_(&g_props[i], hwnd, name)) {
            void* d = g_props[i].data;
            mew4g_mutex_unlock(&g_props_lock);
            return d;
        }
    }
    mew4g_mutex_unlock(&g_props_lock);
    return nullptr;
}

void* MEW4GAPI RemovePropW(u32 hwnd, const u16* name) {
    if (!name)
        return nullptr;
    mew4g_mutex_lock(&g_props_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_props); i++) {
        if (prop_matches_(&g_props[i], hwnd, name)) {
            void* d = g_props[i].data;
            g_props[i].used = false;
            g_props[i].data = nullptr;
            mew4g_mutex_unlock(&g_props_lock);
            return d;
        }
    }
    mew4g_mutex_unlock(&g_props_lock);
    return nullptr;
}

u32 MEW4GAPI SetClipboardData(u32 format, u32 data) {
    mew4g_mutex_lock(&g_clipboard_lock);
    if (!g_clipboard_thread || g_clipboard_thread != guest_thread_current_id()) {
        mew4g_mutex_unlock(&g_clipboard_lock);
        teb_set_last_error(ERROR_CLIPBOARD_NOT_OPEN_);
        return 0;
    }
    ClipEntry_* slot = nullptr;
    for (u32 i = 0; i < ARRAY_SIZE(g_clip_data); i++) {
        if (g_clip_data[i].used && g_clip_data[i].fmt == format) {
            slot = &g_clip_data[i];
            break;
        }
        if (!g_clip_data[i].used && !slot) slot = &g_clip_data[i];
    }
    if (slot) *slot = {true, format, data};
    mew4g_mutex_unlock(&g_clipboard_lock);
    return slot ? data : 0;
}

u32 MEW4GAPI GetClipboardData(u32 format) {
    mew4g_mutex_lock(&g_clipboard_lock);
    u32 data = 0;
    if (g_clipboard_thread && g_clipboard_thread == guest_thread_current_id()) {
        for (u32 i = 0; i < ARRAY_SIZE(g_clip_data); i++)
            if (g_clip_data[i].used && g_clip_data[i].fmt == format) {
                data = g_clip_data[i].data;
                break;
            }
    } else {
        teb_set_last_error(ERROR_CLIPBOARD_NOT_OPEN_);
    }
    mew4g_mutex_unlock(&g_clipboard_lock);
    return data;
}

u32 MEW4GAPI EnumClipboardFormats(u32 format) {
    mew4g_mutex_lock(&g_clipboard_lock);
    u32 best = 0xffffffffu;
    for (u32 i = 0; i < ARRAY_SIZE(g_clip_data); i++) {
        if (!g_clip_data[i].used || g_clip_data[i].fmt <= format)
            continue;
        if (g_clip_data[i].fmt < best)
            best = g_clip_data[i].fmt;
    }
    mew4g_mutex_unlock(&g_clipboard_lock);
    return best == 0xffffffffu ? 0 : best;
}

BOOL MEW4GAPI IsClipboardFormatAvailable(u32 format) {
    mew4g_mutex_lock(&g_clipboard_lock);
    bool found = false;
    for (u32 i = 0; i < ARRAY_SIZE(g_clip_data); i++)
        if (g_clip_data[i].used && g_clip_data[i].fmt == format) {
            found = true;
            break;
        }
    mew4g_mutex_unlock(&g_clipboard_lock);
    return found ? TRUE_ : FALSE_;
}

i32 MEW4GAPI GetClipboardFormatNameW(u32 format, u16* buf, i32 cap) {
    if (format < 0xC000 || !buf || cap <= 0)
        return 0;
    for (u32 i = 0; i < g_clipboard_format_count; i++) {
        if (g_clipboard_formats[i].id == format) {
            utf8_to_utf16(g_clipboard_formats[i].name, -1, buf, cap);
            return string_len_w(buf);
        }
    }
    return 0;
}

