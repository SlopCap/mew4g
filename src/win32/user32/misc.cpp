#include "internal.h"

// ---------------------------------------------------------------------------
// Deferred window positioning and bitmap loading
// ---------------------------------------------------------------------------



u32 MEW4GAPI BeginDeferWindowPos(i32 count) {
    if (count <= 0 || count > 32)
        count = 32;
    DeferObj_* d = (DeferObj_*)calloc(1, sizeof(DeferObj_));
    (void)count;
    if (!d)
        return 0;
    u32 h = handle_alloc(HANDLE_OTHER, d);
    if (!h) {
        free(d);
        return 0;
    }
    return h;
}

u32 MEW4GAPI DeferWindowPos(u32 hdwp, u32 hwnd, u32 after, i32 x, i32 y, i32 cx,
                            i32 cy, u32 flags) {
    DeferObj_* d = (DeferObj_*)handle_get(hdwp, HANDLE_OTHER);
    if (!d || d->count >= ARRAY_SIZE(d->items))
        return 0;
    DeferItem_* it = &d->items[d->count++];
    it->hwnd = hwnd;
    it->after = after;
    it->x = x;
    it->y = y;
    it->cx = cx;
    it->cy = cy;
    it->flags = flags;
    return hdwp;
}

BOOL MEW4GAPI EndDeferWindowPos(u32 hdwp) {
    DeferObj_* d = (DeferObj_*)handle_get(hdwp, HANDLE_OTHER);
    if (!d)
        return FALSE_;
    for (u32 i = 0; i < d->count; i++) {
        DeferItem_* it = &d->items[i];
        if (window_from_handle(it->hwnd))
            SetWindowPos(it->hwnd, it->after, it->x, it->y, it->cx, it->cy, it->flags);
    }
    handle_close(hdwp, nullptr, nullptr);
    free(d);
    return TRUE_;
}

u32 MEW4GAPI LoadBitmapW(u32 inst, const u16* name) {
    (void)inst;
    uptr raw = (uptr)name;
    if (raw > 0x10000) {
        char path[512];
        utf16_to_utf8(name, -1, path, sizeof(path));
        u32 bmp = gdi_bitmap_load_file(path);
        if (bmp)
            return bmp;
    }
    return gdi_bitmap_new(32, 32);
}

// ── Remaining user32 helpers ───────────────────────────────────────────

i32 MEW4GAPI wvsprintfW(u16* out, const u16* fmt, void* arglist) {
    if (!out || !fmt)
        return 0;
    u32* args = (u32*)arglist;
    u16* o = out;
    u16* end = out + 1023;
    auto putc_cap = [&](u16 ch) {
        if (o < end)
            *o++ = ch;
    };
    auto next_arg = [&]() -> u32 {
        return args ? *args++ : 0;
    };
    for (const u16* p = fmt; *p && o < end; p++) {
        if (*p != '%') {
            putc_cap(*p);
            continue;
        }
        p++;
        while (*p == '-' || *p == '+' || *p == '0' || *p == ' ' || *p == '#') p++;
        while (*p >= '0' && *p <= '9') p++;
        if (*p == '.') { p++; while (*p >= '0' && *p <= '9') p++; }
        while (*p == 'h' || *p == 'l' || *p == 'L') p++;
        if (!*p)
            break;
        switch (*p) {
        case 's': {
            const u16* s = (const u16*)(uptr)next_arg();
            if (!s) {
                static const u16 null_text[] = {'(', 'n', 'u', 'l', 'l', ')', 0};
                s = null_text;
            }
            while (*s && o < end) putc_cap(*s++);
            break;
        }
        case 'S': {
            const char* s = (const char*)(uptr)next_arg();
            if (!s) s = "(null)";
            while (*s && o < end) putc_cap((u16)(u8)*s++);
            break;
        }
        case 'c':
        case 'C':
            putc_cap((u16)next_arg());
            break;
        case 'd':
        case 'i': {
            i32 v = (i32)next_arg();
            u32 uv = (v < 0) ? (0u - (u32)v) : (u32)v;
            char tmp[32];
            i32 n = 0;
            if (v < 0) putc_cap('-');
            do { tmp[n++] = (char)('0' + uv % 10); uv /= 10; } while (uv);
            while (n && o < end) putc_cap((u16)(u8)tmp[--n]);
            break;
        }
        case 'u': {
            u32 v = next_arg();
            char tmp[32];
            i32 n = 0;
            do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
            while (n && o < end) putc_cap((u16)(u8)tmp[--n]);
            break;
        }
        case 'x':
        case 'X': {
            u32 v = next_arg();
            const char* hex = (*p == 'x') ? "0123456789abcdef" : "0123456789ABCDEF";
            char tmp[32];
            i32 n = 0;
            do { tmp[n++] = hex[v & 0xf]; v >>= 4; } while (v);
            while (n && o < end) putc_cap((u16)(u8)tmp[--n]);
            break;
        }
        case 'p': {
            u32 v = next_arg();
            const char* hex = "0123456789abcdef";
            putc_cap('0');
            putc_cap('x');
            char tmp[32];
            i32 n = 0;
            do { tmp[n++] = hex[v & 0xf]; v >>= 4; } while (v);
            while (n && o < end) putc_cap((u16)(u8)tmp[--n]);
            break;
        }
        case '%': putc_cap('%'); break;
        default: putc_cap('%'); putc_cap(*p); break;
        }
    }
    *o = 0;
    return (i32)(o - out);
}

BOOL MEW4GAPI WinHelpA(u32 hwnd, const char* file, u32 cmd, u32 data) {
    u16 wide[512] = {};
    if (file && (uptr)file > 0x10000)
        utf8_to_utf16(file, -1, wide, ARRAY_SIZE(wide));
    return WinHelpW(hwnd, file ? wide : nullptr, cmd, data);
}

BOOL MEW4GAPI TabbedTextOutA(u32 hdc, i32 x, i32 y, const char* text, i32 count,
                            i32 ntabs, const i32* tabs, i32 origin) {
    if (!text)
        return 0;
    u16 wide[1024];
    i32 n = utf8_to_utf16(text, count, wide, ARRAY_SIZE(wide));
    return TabbedTextOutW(hdc, x, y, wide, n, ntabs, tabs, origin);
}

BOOL MEW4GAPI GrayStringA(u32 hdc, u32 hbrush, u32 output, i32 lparam, i32 count,
                         i32 x, i32 y, i32 w, i32 h) {
    // When a custom GRAYSTRINGPROC callback is provided, lparam is opaque
    // caller data (not necessarily a C string) and must be forwarded as-is.
    if (output)
        return GrayStringW(hdc, hbrush, output, lparam, count, x, y, w, h);
    u16 wide[1024];
    if (lparam && (uptr)lparam > 0x10000)
        utf8_to_utf16((const char*)(uptr)lparam, count, wide, ARRAY_SIZE(wide));
    else
        wide[0] = 0;
    return GrayStringW(hdc, hbrush, 0, lparam ? (i32)(uptr)wide : 0, count, x, y, w, h);
}

i32 MEW4GAPI GetTabbedTextExtentA(u32 hdc, const char* text, i32 count, i32 ntabs,
                                  const i32* tabs) {
    if (!text)
        return 0;
    u16 wide[1024];
    i32 n = utf8_to_utf16(text, count, wide, ARRAY_SIZE(wide));
    return GetTabbedTextExtentW(hdc, wide, n, ntabs, tabs);
}

BOOL MEW4GAPI DdeInitializeA(u32* pid, u32 callback, u32 cmd, u32 res) {
    return DdeInitializeW(pid, callback, cmd, res);
}

u32 MEW4GAPI DdeCreateStringHandleA(u32 id, const char* str, i32 cp) {
    u16 wide[512] = {};
    if (str)
        utf8_to_utf16(str, -1, wide, ARRAY_SIZE(wide));
    return DdeCreateStringHandleW(id, str ? wide : nullptr, cp);
}

u32 MEW4GAPI DdeQueryStringA(u32 id, u32 str, char* out, u32 max, i32 cp) {
    if (!out || !max)
        return 0;
    u16 wide[512];
    u32 n = DdeQueryStringW(id, str, wide, ARRAY_SIZE(wide), cp);
    if (n > 0)
        return (u32)utf16_to_utf8(wide, -1, out, (i32)max);
    out[0] = 0;
    return 0;
}

BOOL MEW4GAPI DefMDIChildProcA(u32 hwnd, u32 msg, u32 wp, u32 lp) {
    return DefMDIChildProcW(hwnd, msg, wp, lp);
}

BOOL MEW4GAPI DefFrameProcA(u32 hwnd, u32 mdi, u32 msg, u32 wp, u32 lp) {
    return DefFrameProcW(hwnd, mdi, msg, wp, lp);
}

i32 MEW4GAPI MessageBoxExA(u32 hwnd, const char* text, const char* caption, u32 type,
                           u16 lang) {
    (void)lang;
    return MessageBoxA(hwnd, text, caption, type);
}

i32 MEW4GAPI MessageBoxExW(u32 hwnd, const u16* text, const u16* caption, u32 type,
                           u16 lang) {
    (void)lang;
    return MessageBoxW(hwnd, text, caption, type);
}

i32 MEW4GAPI MessageBoxIndirectA(const void* params) {
    if (!params)
        return 0;
    const u8* p = (const u8*)params;
    u32 hwnd = *(const u32*)(p + 4);
    const char* text = *(const char* const*)(p + 12);
    const char* caption = *(const char* const*)(p + 16);
    u32 style = *(const u32*)(p + 20);
    u32 instance = *(const u32*)(p + 8);
    char text_buf[1024] = {}, caption_buf[256] = {};
    Module* module = module_find_by_base(instance);
    u16 wide[1024];
    u32 len = 0;
    if (text && (uptr)text <= 0xffffu) {
        if (module && resource_load_string(module, (u32)(uptr)text, wide, ARRAY_SIZE(wide), &len))
            utf16_to_utf8(wide, -1, text_buf, sizeof(text_buf));
        text = text_buf;
    }
    if (caption && (uptr)caption <= 0xffffu) {
        if (module && resource_load_string(module, (u32)(uptr)caption, wide, ARRAY_SIZE(wide), &len))
            utf16_to_utf8(wide, -1, caption_buf, sizeof(caption_buf));
        caption = caption_buf;
    }
    return MessageBoxA(hwnd, text, caption, style);
}

i32 MEW4GAPI MessageBoxIndirectW(const void* params) {
    if (!params)
        return 0;
    const u8* p = (const u8*)params;
    u32 hwnd = *(const u32*)(p + 4);
    const u16* text = *(const u16* const*)(p + 12);
    const u16* caption = *(const u16* const*)(p + 16);
    u32 style = *(const u32*)(p + 20);
    u32 instance = *(const u32*)(p + 8);
    Module* module = module_find_by_base(instance);
    u16 text_buf[1024] = {}, caption_buf[256] = {};
    u32 len = 0;
    if (text && (uptr)text <= 0xffffu) {
        if (module)
            resource_load_string(module, (u32)(uptr)text, text_buf, ARRAY_SIZE(text_buf), &len);
        text = text_buf;
    }
    if (caption && (uptr)caption <= 0xffffu) {
        if (module)
            resource_load_string(module, (u32)(uptr)caption, caption_buf, ARRAY_SIZE(caption_buf), &len);
        caption = caption_buf;
    }
    return MessageBoxW(hwnd, text, caption, style);
}

BOOL MEW4GAPI InvalidateRgn(u32 hwnd, u32 hrgn, BOOL erase) {
    (void)hrgn;
    return InvalidateRect(hwnd, nullptr, erase);
}

u32 MEW4GAPI ReuseDDElParam(u32 lparam, u32 msg_in, u32 msg_out, u32 lo, u32 hi) {
    (void)lparam; (void)msg_in; (void)msg_out;
    return ((hi & 0xffff) << 16) | (lo & 0xffff);
}

BOOL MEW4GAPI UnpackDDElParam(u32 msg, u32 lparam, u32* lo, u32* hi) {
    (void)msg;
    if (lo) *lo = lparam & 0xffff;
    if (hi) *hi = (lparam >> 16) & 0xffff;
    return TRUE_;
}

extern "C" i32 MEW4GAPI MulDiv(i32 number, i32 numerator, i32 denominator);

BOOL MEW4GAPI WaitMessage(void) {
    MsgWaitForMultipleObjects(0, nullptr, FALSE_, INFINITE, 0x04ffu /* QS_ALLINPUT */);
    return TRUE_;
}

BOOL MEW4GAPI ReplyMessage(u32 result) {
    (void)result;
    return TRUE_;
}

BOOL MEW4GAPI InSendMessage(void) {
    return g_in_send_message ? TRUE_ : FALSE_;
}

void MEW4GAPI SetLastErrorEx(u32 code, u32 type) {
    (void)type;
    teb_set_last_error(code);
}

// ── Character conversion ─────────────────────────────────────────────────

BOOL MEW4GAPI CharToOemA(const char* src, char* dst) {
    if (!src || !dst)
        return FALSE_;
    for (; *src; src++, dst++) {
        u8 c = (u8)*src;
        *dst = c < 0x80 ? (char)c : '?';
    }
    *dst = 0;
    return TRUE_;
}

BOOL MEW4GAPI CharToOemW(const u16* src, char* dst) {
    if (!src || !dst)
        return FALSE_;
    for (; *src; src++, dst++) {
        u16 c = *src;
        *dst = c < 0x80 ? (char)c : '?';
    }
    *dst = 0;
    return TRUE_;
}

BOOL MEW4GAPI OemToCharA(const char* src, char* dst) {
    if (!src || !dst)
        return FALSE_;
    memmove(dst, src, strlen(src) + 1);
    return TRUE_;
}

BOOL MEW4GAPI CharToOemBuffA(const char* src, char* dst, u32 len) {
    if (!src || !dst)
        return FALSE_;
    for (u32 i = 0; i < len; i++) {
        u8 c = (u8)src[i];
        dst[i] = c < 0x80 ? (char)c : '?';
    }
    return TRUE_;
}

BOOL MEW4GAPI CharToOemBuffW(const u16* src, char* dst, u32 len) {
    if (!src || !dst)
        return FALSE_;
    for (u32 i = 0; i < len; i++)
        dst[i] = src[i] < 0x80 ? (char)src[i] : '?';
    return TRUE_;
}

BOOL MEW4GAPI OemToCharBuffA(const char* src, char* dst, u32 len) {
    if (!src || !dst)
        return FALSE_;
    memmove(dst, src, len);
    return TRUE_;
}

BOOL MEW4GAPI OemToCharBuffW(const char* src, u16* dst, u32 len) {
    if (!src || !dst)
        return FALSE_;
    for (u32 i = 0; i < len; i++)
        dst[i] = (u8)src[i];
    return TRUE_;
}

static u8 acp_to_upper_byte(u8 b) {
    u32 u = unicode::to_upper(unicode::codepage_to_wide(1252, b));
    i32 mapped = u <= 0xffff ? unicode::wide_to_codepage(1252, (u16)u) : -1;
    return mapped >= 0 ? (u8)mapped : b;
}

char* MEW4GAPI CharUpperA(char* str) {
    if (!str)
        return str;
    if ((uptr)str > 0xffff) {
        for (char* p = str; *p; p++)
            *p = (char)acp_to_upper_byte((u8)*p);
        return str;
    }
    return (char*)(uptr)acp_to_upper_byte((u8)(uptr)str);
}

u16* MEW4GAPI CharUpperW(u16* str) {
    if (!str)
        return str;
    if ((uptr)str > 0xffff) {
        CharUpperBuffW(str, 0x7fffffff);
        return str;
    }
    return (u16*)(uptr)unicode::to_upper((u32)(uptr)str);
}

char* MEW4GAPI CharLowerW(u16* str) {
    if (!str)
        return (char*)str;
    if ((uptr)str > 0xffff) {
        CharLowerBuffW(str, 0x7fffffff);
        return (char*)str;
    }
    return (char*)(uptr)unicode::to_lower((u32)(uptr)str);
}

u32 MEW4GAPI CharUpperBuffA(char* str, u32 len) {
    if (!str)
        return 0;
    for (u32 i = 0; i < len; i++)
        str[i] = (char)acp_to_upper_byte((u8)str[i]);
    return len;
}

BOOL MEW4GAPI IsCharAlphaA(char c) {
    return unicode::is_alpha(unicode::codepage_to_wide(1252, (u8)c)) ? TRUE_ : FALSE_;
}
BOOL MEW4GAPI IsCharAlphaW(u16 c) { return unicode::is_alpha(c) ? TRUE_ : FALSE_; }
BOOL MEW4GAPI IsCharLowerA(char c) {
    return unicode::is_lower(unicode::codepage_to_wide(1252, (u8)c)) ? TRUE_ : FALSE_;
}
BOOL MEW4GAPI IsCharLowerW(u16 c) { return unicode::is_lower(c) ? TRUE_ : FALSE_; }
BOOL MEW4GAPI IsCharAlphaNumericA(char c) {
    u16 w = unicode::codepage_to_wide(1252, (u8)c);
    return (unicode::is_alpha(w) || unicode::is_digit(w)) ? TRUE_ : FALSE_;
}

char* MEW4GAPI CharNextA(const char* str) {
    // Active ACP is single-byte Windows-1252.
    return (char*)(str && *str ? str + 1 : str);
}

u16* MEW4GAPI CharNextW(const u16* str) {
    return (u16*)(str && *str ? str + 1 : str);
}

char* MEW4GAPI CharPrevA(const char* start, const char* current) {
    // Active ACP is single-byte Windows-1252.
    return (char*)(current && current > start ? current - 1 : start);
}

u16* MEW4GAPI CharPrevW(const u16* start, const u16* current) {
    return (u16*)(current && current > start ? current - 1 : start);
}

// ── Windows, children and information ───────────────────────────────────

u32 MEW4GAPI FindWindowExA(u32 parent, u32 child_after, const char* class_name,
                           const char* title) {
    u32 result = 0;
    char atom_name[128];
    if (class_name && (uptr)class_name <= 0xffffu) {
        mew4g_mutex_lock(&g_classes_lock);
        WindowClass* c = find_class_locked(class_name);
        if (c)
            memcpy(atom_name, c->name, sizeof(atom_name));
        mew4g_mutex_unlock(&g_classes_lock);
        if (!c)
            return 0;
        class_name = atom_name;
    }
    if (title && (uptr)title <= 0xffffu)
        return 0;
    mew4g_mutex_lock(&g_window_lock);
    bool seen_after = child_after == 0;
    for (u32 i = 0; i < g_window_count; i++) {
        Window* w = g_windows[i];
        if (parent && w->parent != parent)
            continue;
        if (child_after && !seen_after) {
            if (w->handle == child_after)
                seen_after = true;
            continue;
        }
        if (class_name && class_name[0] && strcasecmp(w->class_name, class_name) != 0)
            continue;
        if (title && title[0] && strcasecmp(w->title, title) != 0)
            continue;
        result = w->handle;
        break;
    }
    mew4g_mutex_unlock(&g_window_lock);
    return result;
}

u32 MEW4GAPI FindWindowExW(u32 parent, u32 child_after, const u16* class_name,
                           const u16* title) {
    char cls[128] = "", ttl[256] = "";
    if (class_name && (uptr)class_name > 0xffffu)
        utf16_to_utf8(class_name, -1, cls, sizeof(cls));
    if (title && (uptr)title > 0xffffu)
        utf16_to_utf8(title, -1, ttl, sizeof(ttl));
    return FindWindowExA(parent, child_after,
                         class_name && (uptr)class_name <= 0xffffu ? (const char*)class_name :
                             (class_name ? cls : nullptr),
                         title && (uptr)title <= 0xffffu ? (const char*)title :
                             (title ? ttl : nullptr));
}

BOOL MEW4GAPI IsChild(u32 parent, u32 child) {
    Window* w = window_from_handle(child);
    u32 depth = 0;
    while (w && w->parent && depth++ < 64) {
        if (w->parent == parent)
            return TRUE_;
        w = window_from_handle(w->parent);
    }
    return FALSE_;
}

u32 MEW4GAPI GetAncestor(u32 hwnd, u32 flags) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return 0;
    if (flags == 1) // GA_PARENT
        return w->parent;
    if (flags == 2) { // GA_ROOT
        u32 depth = 0;
        while (w->parent && depth++ < 64) {
            Window* p = window_from_handle(w->parent);
            if (!p)
                break;
            w = p;
        }
        return w->handle;
    }
    if (flags == 3) // GA_ROOTOWNER
        return hwnd;
    return 0;
}


BOOL MEW4GAPI GetWindowInfo(u32 hwnd, WINDOWINFO_* info) {
    Window* w = window_from_handle(hwnd);
    if (!w || !info)
        return FALSE_;
    RECT frame = window_frame(w);
    memset(info, 0, sizeof(*info));
    info->cbSize = sizeof(*info);
    info->rcWindow.left = w->x;
    info->rcWindow.top = w->y;
    info->rcWindow.right = w->x + w->w + frame.left + frame.right;
    info->rcWindow.bottom = w->y + w->h + frame.top + frame.bottom;
    info->rcClient.left = client_x(w);
    info->rcClient.top = client_y(w);
    info->rcClient.right = client_x(w) + w->w;
    info->rcClient.bottom = client_y(w) + w->h;
    info->dwStyle = w->style;
    info->dwExStyle = w->exstyle;
    info->dwWindowStatus = w->zoomed ? 1 : 0;
    info->cxWindowBorders = (u32)frame.left;
    info->cyWindowBorders = (u32)frame.top;
    return TRUE_;
}


BOOL MEW4GAPI GetTitleBarInfo(u32 hwnd, TITLEBARINFO_* info) {
    Window* w = window_from_handle(hwnd);
    if (!w || !info)
        return FALSE_;
    memset(info, 0, sizeof(*info));
    info->cbSize = sizeof(*info);
    info->rcTitleBar.left = w->x;
    info->rcTitleBar.top = w->y;
    info->rcTitleBar.right = w->x + w->w + 2 * window_frame(w).left;
    info->rcTitleBar.bottom = w->y + 24;
    return TRUE_;
}


BOOL MEW4GAPI GetMenuBarInfo(u32 hwnd, i32 object, i32 item, MENUBARINFO_* info) {
    (void)object;
    (void)item;
    Window* w = window_from_handle(hwnd);
    if (!w || !info)
        return FALSE_;
    memset(info, 0, sizeof(*info));
    info->cbSize = sizeof(*info);
    info->rcBar.left = w->x;
    info->rcBar.top = w->y;
    info->rcBar.right = w->x + w->w;
    info->rcBar.bottom = w->y + 20;
    info->hMenu = w->menu;
    return TRUE_;
}

static bool gui_thread_exists(u32 thread_id) {
    if (!thread_id)
        return false;
    if (thread_id == guest_thread_current_id() || thread_id == guest_thread_main_id())
        return true;
    u32 ids[128];
    u32 count = thread_snapshot_ids(ids, ARRAY_SIZE(ids));
    for (u32 i = 0; i < count; i++) {
        if (ids[i] == thread_id)
            return true;
    }
    return false;
}

BOOL MEW4GAPI GetGUIThreadInfo(u32 id_thread, GUITHREADINFO_* info) {
    if (!info || info->cbSize != sizeof(*info)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 target = id_thread;
    if (!target) {
        // A NULL thread id selects the foreground thread. When there is no
        // foreground window, report the calling thread instead of failing.
        u32 foreground = foreground_window();
        target = foreground ? window_owner_thread(foreground) : 0;
        if (!target)
            target = guest_thread_current_id();
    }
    if (!gui_thread_exists(target)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    auto owned_by_target = [target](u32 hwnd) -> u32 {
        if (!hwnd)
            return 0;
        return window_owner_thread(hwnd) == target ? hwnd : 0;
    };
    u32 active = owned_by_target(foreground_window());
    if (active) {
        u32 root = GetAncestor(active, 2); // GA_ROOT
        if (root && window_owner_thread(root) == target)
            active = root;
    }
    u32 cb = info->cbSize;
    memset(info, 0, sizeof(*info));
    info->cbSize = cb;
    info->hwndActive = active;
    info->hwndFocus = owned_by_target((u32)g_focus_hwnd);
    info->hwndCapture = owned_by_target((u32)g_capture_hwnd);
    if (g_caret.created && g_caret.owner_thread == target) {
        info->hwndCaret = g_caret.hwnd;
        info->rcCaret.left = g_caret.x;
        info->rcCaret.top = g_caret.y;
        info->rcCaret.right = g_caret.x + g_caret.w;
        info->rcCaret.bottom = g_caret.y + g_caret.h;
        if (g_caret.visible)
            info->flags |= GUI_CARETBLINKING;
    }
    return TRUE_;
}

// ── Scroll bars ─────────────────────────────────────────────────────────

BOOL MEW4GAPI ShowScrollBar(u32 hwnd, i32 bar, BOOL show) {
    Window* w = window_from_handle(hwnd);
    if (!w || (bar != 0 && bar != 1))
        return FALSE_;
    w->scroll_visible[bar] = show != 0;
    return TRUE_;
}

i32 MEW4GAPI GetScrollPos(u32 hwnd, i32 bar) {
    Window* w = window_from_handle(hwnd);
    if (!w || (bar != 0 && bar != 1))
        return 0;
    return w->scroll_pos[bar];
}

i32 MEW4GAPI SetScrollPos(u32 hwnd, i32 bar, i32 pos, BOOL redraw) {
    (void)redraw;
    Window* w = window_from_handle(hwnd);
    if (!w || (bar != 0 && bar != 1))
        return 0;
    i32 old = w->scroll_pos[bar];
    w->scroll_pos[bar] = pos;
    return old;
}

BOOL MEW4GAPI SetScrollRange(u32 hwnd, i32 bar, i32 min_pos, i32 max_pos, BOOL redraw) {
    (void)redraw;
    Window* w = window_from_handle(hwnd);
    if (!w || (bar != 0 && bar != 1))
        return FALSE_;
    w->scroll_min[bar] = min_pos;
    w->scroll_max[bar] = max_pos;
    return TRUE_;
}

BOOL MEW4GAPI GetScrollRange(u32 hwnd, i32 bar, i32* min_pos, i32* max_pos) {
    Window* w = window_from_handle(hwnd);
    if (!w || (bar != 0 && bar != 1))
        return FALSE_;
    if (min_pos)
        *min_pos = w->scroll_min[bar];
    if (max_pos)
        *max_pos = w->scroll_max[bar];
    return TRUE_;
}

BOOL MEW4GAPI EnableScrollBar(u32 hwnd, u32 bar, u32 arrows) {
    (void)hwnd;
    (void)bar;
    (void)arrows;
    return TRUE_;
}

i32 MEW4GAPI ScrollWindowEx(u32 hwnd, i32 dx, i32 dy, const RECT* scroll, const RECT* clip,
                            u32 hrgn, RECT* update, u32 flags) {
    (void)flags;
    BOOL ok = ScrollWindow(hwnd, dx, dy, scroll, clip);
    Window* w = window_from_handle(hwnd);
    if (w && update) {
        update->left = w->update.left;
        update->top = w->update.top;
        update->right = w->update.right;
        update->bottom = w->update.bottom;
    }
    (void)hrgn;
    return ok ? 1 : 0;
}

// ── Additive rectangles / painting helpers ──────────────────────────────

BOOL MEW4GAPI InvertRect(u32 hdc, const RECT* rect) {
    (void)hdc;
    (void)rect;
    return TRUE_;
}

BOOL MEW4GAPI SubtractRect(RECT* out, const RECT* a, const RECT* b) {
    if (!out || !a || !b)
        return FALSE_;
    RECT r = *a, s = *b;
    if (r.left >= r.right || r.top >= r.bottom) { *out = {0, 0, 0, 0}; return FALSE_; }
    if (s.left <= r.left && s.top <= r.top && s.right >= r.right && s.bottom >= r.bottom) {
        *out = {0, 0, 0, 0}; return FALSE_;
    }
    if (s.left <= r.left && s.right >= r.right) {
        if (s.top <= r.top && s.bottom > r.top && s.bottom < r.bottom) r.top = s.bottom;
        else if (s.bottom >= r.bottom && s.top > r.top && s.top < r.bottom) r.bottom = s.top;
    } else if (s.top <= r.top && s.bottom >= r.bottom) {
        if (s.left <= r.left && s.right > r.left && s.right < r.right) r.left = s.right;
        else if (s.right >= r.right && s.left > r.left && s.left < r.right) r.right = s.left;
    }
    *out = r;
    return TRUE_;
}

BOOL MEW4GAPI GetCaretPos(POINT* pt) {
    if (!pt)
        return FALSE_;
    pt->x = g_caret.x;
    pt->y = g_caret.y;
    return TRUE_;
}

// ── Clipboard extra entry points ─────────────────────────────────────────

u32 g_clipboard_viewer;

u32 MEW4GAPI SetClipboardViewer(u32 hwnd) {
    u32 old = g_clipboard_viewer;
    g_clipboard_viewer = hwnd;
    return old;
}

BOOL MEW4GAPI ChangeClipboardChain(u32 hwnd, u32 next) {
    if (g_clipboard_viewer == hwnd) {
        g_clipboard_viewer = next;
        return TRUE_;
    }
    return FALSE_;
}

u32 MEW4GAPI GetOpenClipboardWindow(void) {
    mew4g_mutex_lock(&g_clipboard_lock);
    u32 hwnd = g_open_clipboard_window;
    mew4g_mutex_unlock(&g_clipboard_lock);
    return hwnd;
}

int MEW4GAPI CountClipboardFormats(void) {
    int count = 0;
    for (u32 i = 0; i < ARRAY_SIZE(g_clip_data); i++)
        if (g_clip_data[i].used)
            count++;
    return count;
}

i32 MEW4GAPI GetClipboardFormatNameA(u32 format, char* buf, i32 cap) {
    if (!buf || cap <= 0)
        return 0;
    u16 wide[256];
    i32 n = GetClipboardFormatNameW(format, (u16*)wide, (i32)ARRAY_SIZE(wide));
    if (n <= 0) {
        buf[0] = 0;
        return 0;
    }
    return utf16_to_utf8((u16*)wide, n, buf, cap);
}

u32 MEW4GAPI RegisterWindowMessageA(const char* name) {
    if (!name)
        return 0;
    u16 wide[256];
    utf8_to_utf16(name, -1, wide, ARRAY_SIZE(wide));
    return RegisterWindowMessageW(wide);
}

// ── Menus (ANSI/legacy forms) ────────────────────────────────────────────

BOOL MEW4GAPI ModifyMenuA(u32 hmenu, u32 pos, u32 flags, u32 id, const char* item) {
    u16 text[256];
    text[0] = 0;
    if (item && (uptr)item > 0x10000)
        utf8_to_utf16(item, -1, text, ARRAY_SIZE(text));
    return ModifyMenuW(hmenu, pos, flags, id, item ? text : nullptr);
}

BOOL MEW4GAPI InsertMenuA(u32 hmenu, u32 pos, u32 flags, u32 id, const char* item) {
    u16 text[256];
    text[0] = 0;
    if (item && (uptr)item > 0x10000)
        utf8_to_utf16(item, -1, text, ARRAY_SIZE(text));
    return InsertMenuW(hmenu, pos, flags, id, item ? text : nullptr);
}

i32 MEW4GAPI GetMenuStringA(u32 hmenu, u32 id, char* buf, i32 cap, u32 flags) {
    u16 wide[256];
    i32 n = GetMenuStringW(hmenu, id, (u16*)wide, (i32)ARRAY_SIZE(wide), flags);
    if (n <= 0) {
        if (buf && cap) buf[0] = 0;
        return 0;
    }
    if (!buf || cap <= 0)
        return n;
    return utf16_to_utf8((u16*)wide, n, buf, cap);
}

BOOL MEW4GAPI SetMenuItemInfoA(u32 hmenu, u32 item, BOOL by_position, const void* info) {
    if (!info)
        return FALSE_;
    u32 w[11];
    memcpy(w, info, sizeof(w));
    const u8* p = (const u8*)info;
    u32 mask = *(const u32*)(p + 4);
    u32 type = *(const u32*)(p + 8);
    u16 text[256] = {};
    if (menu_info_has_string_(mask, type)) {
        u32 text_ptr = *(const u32*)(p + 36);
        if (text_ptr > 0xFFFFu) {
            utf8_to_utf16((const char*)(uptr)text_ptr, -1, text, ARRAY_SIZE(text));
            w[9] = (u32)(uptr)text;
        }
    }
    return SetMenuItemInfoW(hmenu, item, by_position, w);
}

BOOL MEW4GAPI GetMenuItemInfoA(u32 hmenu, u32 item, BOOL by_position, void* info) {
    if (!info)
        return FALSE_;
    u32* p = (u32*)info;
    u32 text_ptr = p[9], cap = p[10];
    u16 text[512] = {};
    u32 w[11];
    memcpy(w, info, sizeof(w));
    w[9] = (u32)(uptr)text;
    w[10] = ARRAY_SIZE(text);
    if (!GetMenuItemInfoW(hmenu, item, by_position, w))
        return FALSE_;
    if (p[1] & 0x40) {
        i32 n = utf16_to_utf8(text, -1, (char*)(uptr)text_ptr,
                              text_ptr && cap ? (i32)cap : 0);
        w[10] = (u32)n;
    }
    w[9] = text_ptr;
    memcpy(info, w, sizeof(w));
    return TRUE_;
}

static struct { u32 menu; u32 item; } g_menu_default[32];

BOOL MEW4GAPI SetMenuDefaultItem(u32 hmenu, u32 item, u32 by_position) {
    for (u32 i = 0; i < ARRAY_SIZE(g_menu_default); i++) {
        if (g_menu_default[i].menu == hmenu || g_menu_default[i].menu == 0) {
            g_menu_default[i].menu = hmenu;
            g_menu_default[i].item = by_position ? (u32)-1 : item;
            return TRUE_;
        }
    }
    return FALSE_;
}

u32 MEW4GAPI GetMenuDefaultItem(u32 hmenu, u32 by_position, u32 flags) {
    (void)by_position;
    (void)flags;
    for (u32 i = 0; i < ARRAY_SIZE(g_menu_default); i++)
        if (g_menu_default[i].menu == hmenu)
            return g_menu_default[i].item;
    return (u32)-1;
}

u32 MEW4GAPI LoadMenuA(u32 inst, const char* name) {
    (void)inst;
    (void)name;
    return menu_create();
}

u32 MEW4GAPI LoadMenuW(u32 inst, const u16* name) {
    char tmp[256];
    tmp[0] = 0;
    if (name && (uptr)name <= 0xffffu)
        return LoadMenuA(inst, (const char*)name);
    if (name)
        utf16_to_utf8(name, -1, tmp, sizeof(tmp));
    return LoadMenuA(inst, name ? tmp : nullptr);
}

u32 MEW4GAPI LoadBitmapA(u32 inst, const char* name) {
    u16 wide[256];
    if (name && (uptr)name > 0x10000) {
        utf8_to_utf16(name, -1, wide, ARRAY_SIZE(wide));
        return LoadBitmapW(inst, wide);
    }
    return LoadBitmapW(inst, (const u16*)(uptr)name);
}

u32 MEW4GAPI LoadAcceleratorsA(u32 inst, const char* name) {
    u16 wide[256];
    if (name && (uptr)name > 0x10000) {
        utf8_to_utf16(name, -1, wide, ARRAY_SIZE(wide));
        return LoadAcceleratorsW(inst, wide);
    }
    return LoadAcceleratorsW(inst, (const u16*)(uptr)name);
}

i32 MEW4GAPI TranslateAccelerator(u32 hwnd, u32 haccel, MSG* msg) {
    return TranslateAcceleratorW(hwnd, haccel, msg);
}

i32 MEW4GAPI TranslateAcceleratorA(u32 hwnd, u32 haccel, MSG* msg) {
    return TranslateAcceleratorW(hwnd, haccel, msg);
}

u32 MEW4GAPI CreateAcceleratorTableA(const void* accel, i32 count) {
    return CreateAcceleratorTableW(accel, count);
}

i32 MEW4GAPI CopyAcceleratorTableW(u32 haccel, void* out, i32 count) {
    AccelObj_* a = (AccelObj_*)handle_get(haccel, HANDLE_ACCEL);
    if (!a)
        return -1;
    if (!out)
        return (i32)a->count;
    if (count <= 0)
        return 0;
    i32 n = count < (i32)a->count ? count : (i32)a->count;
    memcpy(out, a->data, (usize)n * 6);
    return n;
}

i32 MEW4GAPI CopyAcceleratorTableA(u32 haccel, void* out, i32 count) {
    return CopyAcceleratorTableW(haccel, out, count);
}

BOOL MEW4GAPI EnableMenuItemA(u32 hmenu, u32 id, u32 enable) {
    MenuObj* m = menu_from_handle(hmenu);
    i32 at = menu_index(m, id, enable & 0x400);
    if (at < 0)
        return 0xffffffffu;
    u16 old = m->items[at].state;
    if (enable & 0x1) // MF_GRAYED
        m->items[at].state |= 0x3;
    else if (enable & 0x2) // MF_DISABLED
        m->items[at].state |= 0x2;
    else
        m->items[at].state &= (u16)~0x3u;
    return old;
}

u32 MEW4GAPI TrackPopupMenuEx(u32 hmenu, u32 flags, i32 x, i32 y, u32 hwnd, const void* para) {
    (void)para;
    return TrackPopupMenu(hmenu, flags, x, y, 0, hwnd, nullptr);
}

BOOL MEW4GAPI IsMenu(u32 hmenu) {
    return menu_from_handle(hmenu) ? TRUE_ : FALSE_;
}

// ── Dialogs and controls ─────────────────────────────────────────────────

i32 MEW4GAPI GetDialogBaseUnits(void) {
    return (16 << 16) | 8;
}

BOOL MEW4GAPI MapDialogRect(u32 hdlg, RECT* rect) {
    (void)hdlg;
    if (!rect)
        return FALSE_;
    rect->left = (i32)MulDiv(rect->left, 8, 4);
    rect->right = (i32)MulDiv(rect->right, 8, 4);
    rect->top = (i32)MulDiv(rect->top, 16, 8);
    rect->bottom = (i32)MulDiv(rect->bottom, 16, 8);
    return TRUE_;
}

u32 MEW4GAPI DialogBoxParamA(u32 inst, const char* name, u32 parent, u32 proc, u32 initparam) {
    u16 wide[256];
    if (name && (uptr)name > 0x10000) {
        utf8_to_utf16(name, -1, wide, ARRAY_SIZE(wide));
        return (u32)DialogBoxParamW(inst, wide, parent, proc, initparam);
    }
    return (u32)DialogBoxParamW(inst, (const u16*)(uptr)name, parent, proc, initparam);
}

BOOL MEW4GAPI IsDialogMessageA(u32 hwnd, MSG* msg) {
    return IsDialogMessageW(hwnd, msg);
}

u32 MEW4GAPI CreateDialogIndirectParamA(u32 inst, const void* tmpl, u32 parent, u32 proc,
                                        u32 initparam) {
    return CreateDialogIndirectParamW(inst, tmpl, parent, proc, initparam);
}

u32 MEW4GAPI DialogBoxIndirectParamW(u32 inst, const void* tmpl, u32 parent, u32 proc,
                                     u32 initparam) {
    if (!tmpl) return (u32)-1;
    ModalDialogState state = {0, 0, false, g_modal_dialog};
    g_modal_dialog = &state;
    bool enabled = parent && IsWindowEnabled(parent);
    if (enabled) EnableWindow(parent, FALSE_);
    u32 dlg = CreateDialogIndirectParamW(inst, tmpl, parent, proc, initparam);
    if (!state.hwnd) state.hwnd = dlg;
    if (!dlg && !state.ended) state.result = -1;
    MSG msg;
    while (!state.ended && dlg && IsWindow(dlg)) {
        i32 r = GetMessageA(&msg, 0, 0, 0);
        if (r <= 0) { if (r == 0) PostQuitMessage((i32)msg.wParam); break; }
        if (!IsDialogMessageW(dlg, &msg)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    }
    if (enabled) EnableWindow(parent, TRUE_);
    g_modal_dialog = state.previous;
    return (u32)state.result;
}

u32 MEW4GAPI DialogBoxIndirectParamA(u32 inst, const void* tmpl, u32 parent, u32 proc,
                                     u32 initparam) {
    return DialogBoxIndirectParamW(inst, tmpl, parent, proc, initparam);
}

DlgCheckState g_dlg_checks[64];

static u32* dlg_check_slot(u32 hwnd, i32 id, bool create) {
    for (u32 i = 0; i < ARRAY_SIZE(g_dlg_checks); i++)
        if (g_dlg_checks[i].hwnd == hwnd && g_dlg_checks[i].id == id)
            return &g_dlg_checks[i].state;
    if (!create)
        return nullptr;
    for (u32 i = 0; i < ARRAY_SIZE(g_dlg_checks); i++)
        if (g_dlg_checks[i].hwnd == 0) {
            g_dlg_checks[i].hwnd = hwnd;
            g_dlg_checks[i].id = id;
            g_dlg_checks[i].state = 0;
            return &g_dlg_checks[i].state;
        }
    return nullptr;
}

u32 MEW4GAPI IsDlgButtonChecked(u32 hwnd, i32 id) {
    u32* s = dlg_check_slot(hwnd, id, false);
    return s ? *s : 0;
}

BOOL MEW4GAPI CheckDlgButton(u32 hwnd, i32 id, u32 check) {
    u32* s = dlg_check_slot(hwnd, id, true);
    if (!s)
        return FALSE_;
    *s = check;
    return TRUE_;
}

BOOL MEW4GAPI CheckRadioButton(u32 hwnd, i32 first, i32 last, i32 check) {
    for (i32 id = first; id <= last; id++) {
        u32* s = dlg_check_slot(hwnd, id, true);
        if (s)
            *s = id == check ? 1 : 0;
    }
    return TRUE_;
}

u32 MEW4GAPI GetDlgItemInt(u32 hwnd, i32 id, BOOL* translated, BOOL is_signed) {
    char text[64] = {};
    GetDlgItemTextA(hwnd, id, text, sizeof(text));
    if (!text[0]) {
        if (translated) *translated = FALSE_;
        return 0;
    }
    char* end = nullptr;
    long v = is_signed ? strtol(text, &end, 10) : (long)strtoul(text, &end, 10);
    if (translated) *translated = (end && *end == 0) ? TRUE_ : FALSE_;
    return (u32)v;
}

BOOL MEW4GAPI SetDlgItemInt(u32 hwnd, i32 id, u32 value, BOOL is_signed) {
    char text[64];
    if (is_signed)
        snprintf(text, sizeof(text), "%d", (i32)value);
    else
        snprintf(text, sizeof(text), "%u", value);
    return SetDlgItemTextA(hwnd, id, text);
}

u32 MEW4GAPI GetNextDlgTabItem(u32 hdlg, u32 ctl, BOOL previous) {
    (void)hdlg;
    u32 next = GetWindow(ctl, previous ? 3 /*GW_HWNDPREV*/ : 2 /*GW_HWNDNEXT*/);
    return next ? next : ctl;
}

u32 MEW4GAPI GetNextDlgGroupItem(u32 hdlg, u32 ctl, BOOL previous) {
    (void)hdlg;
    u32 next = GetWindow(ctl, previous ? 3 : 2);
    return next ? next : ctl;
}

// ── Class long and properties (ANSI/pointer forms) ──────────────────────

u32 MEW4GAPI GetClassLongPtrA(u32 hwnd, i32 index) { return GetClassLongA(hwnd, index); }
u32 MEW4GAPI GetClassLongPtrW(u32 hwnd, i32 index) { return GetClassLongA(hwnd, index); }
u32 MEW4GAPI SetClassLongW(u32 hwnd, i32 index, u32 value) { return SetClassLongA(hwnd, index, value); }
u32 MEW4GAPI SetClassLongPtrA(u32 hwnd, i32 index, u32 value) { return SetClassLongA(hwnd, index, value); }
u32 MEW4GAPI SetClassLongPtrW(u32 hwnd, i32 index, u32 value) { return SetClassLongA(hwnd, index, value); }

BOOL MEW4GAPI GetClassInfoExA(u32 inst, const char* name, WNDCLASSEXA* out) {
    if (!out)
        return FALSE_;
    WNDCLASSA a = {};
    if (!GetClassInfoA(inst, name, &a))
        return FALSE_;
    u32 cb = out->cbSize;
    memset(out, 0, sizeof(*out));
    out->cbSize = cb;
    out->style = a.style;
    out->lpfnWndProc = a.lpfnWndProc;
    out->cbClsExtra = a.cbClsExtra;
    out->cbWndExtra = a.cbWndExtra;
    out->hInstance = a.hInstance;
    out->hIcon = a.hIcon;
    out->hCursor = a.hCursor;
    out->hbrBackground = a.hbrBackground;
    out->lpszMenuName = a.lpszMenuName;
    out->lpszClassName = a.lpszClassName;
    out->hIconSm = a.hIcon;
    return TRUE_;
}

BOOL MEW4GAPI SetPropA(u32 hwnd, const char* name, void* data) {
    u16 wide[64];
    if (!name || (uptr)name <= 0xFFFFu)
        return SetPropW(hwnd, (const u16*)(uptr)name, data);
    utf8_to_utf16(name, -1, wide, ARRAY_SIZE(wide));
    return SetPropW(hwnd, wide, data);
}

void* MEW4GAPI GetPropA(u32 hwnd, const char* name) {
    u16 wide[64];
    if (!name || (uptr)name <= 0xFFFFu)
        return GetPropW(hwnd, (const u16*)(uptr)name);
    utf8_to_utf16(name, -1, wide, ARRAY_SIZE(wide));
    return GetPropW(hwnd, wide);
}

void* MEW4GAPI RemovePropA(u32 hwnd, const char* name) {
    u16 wide[64];
    if (!name || (uptr)name <= 0xFFFFu)
        return RemovePropW(hwnd, (const u16*)(uptr)name);
    utf8_to_utf16(name, -1, wide, ARRAY_SIZE(wide));
    return RemovePropW(hwnd, wide);
}

// ── Painting, icons and layered windows ──────────────────────────────────

u32 MEW4GAPI CreateIcon(u32 inst, i32 w, i32 h, u8 planes, u8 bpp, const void* and_bits,
                        const void* xor_bits) {
    (void)inst;
    (void)planes;
    (void)bpp;
    (void)and_bits;
    (void)xor_bits;
    u32 handle = icon_create(0, false);
    IconObj_* ico = icon_from_handle(handle);
    if (ico) {
        ico->width = w > 0 ? w : 32;
        ico->height = h > 0 ? h : 32;
    }
    return handle;
}

u32 MEW4GAPI CreateIconFromResource(const u8* bits, u32 size, BOOL icon, u32 version) {
    (void)bits;
    (void)size;
    (void)version;
    u32 handle = icon_create(0, icon == 0);
    return handle;
}

u32 MEW4GAPI CreateIconFromResourceEx(const u8* bits, u32 size, BOOL icon, u32 version,
                                      i32 cx, i32 cy, u32 flags) {
    (void)bits;
    (void)size;
    (void)version;
    (void)flags;
    u32 handle = icon_create(0, icon == 0);
    IconObj_* ico = icon_from_handle(handle);
    if (ico) {
        ico->width = cx > 0 ? cx : 32;
        ico->height = cy > 0 ? cy : 32;
    }
    return handle;
}

u32 MEW4GAPI CopyIcon(u32 hicon) {
    IconObj_* src = icon_from_handle(hicon);
    if (!src)
        return 0;
    u32 handle = icon_create(src->bitmap, src->cursor);
    IconObj_* dst = icon_from_handle(handle);
    if (dst) {
        *dst = *src;
        dst->sdl_cursor = nullptr;
    }
    return handle;
}

u32 MEW4GAPI CopyImage(u32 image, u32 type, i32 w, i32 h, u32 flags) {
    (void)type;
    (void)flags;
    if (type == 1) {
        u32 copy = CopyIcon(image);
        IconObj_* ico = icon_from_handle(copy);
        if (ico) {
            if (w > 0) ico->width = w;
            if (h > 0) ico->height = h;
        }
        return copy;
    }
    return image;
}

BOOL MEW4GAPI SetSystemCursor(u32 cursor, u32 id) {
    (void)id;
    if (cursor)
        apply_cursor_shape(cursor);
    return TRUE_;
}

LayeredInfo g_layered[32];

BOOL MEW4GAPI SetLayeredWindowAttributes(u32 hwnd, u32 color_key, u8 alpha, u32 flags) {
    for (u32 i = 0; i < ARRAY_SIZE(g_layered); i++) {
        if (g_layered[i].hwnd == hwnd || g_layered[i].hwnd == 0) {
            g_layered[i].hwnd = hwnd;
            g_layered[i].flags = flags;
            g_layered[i].alpha = alpha;
            g_layered[i].color_key = color_key;
            return TRUE_;
        }
    }
    return FALSE_;
}

BOOL MEW4GAPI GetLayeredWindowAttributes(u32 hwnd, u32* color_key, u8* alpha, u32* flags) {
    for (u32 i = 0; i < ARRAY_SIZE(g_layered); i++) {
        if (g_layered[i].hwnd == hwnd) {
            if (color_key) *color_key = g_layered[i].color_key;
            if (alpha) *alpha = g_layered[i].alpha;
            if (flags) *flags = g_layered[i].flags;
            return TRUE_;
        }
    }
    return FALSE_;
}

BOOL MEW4GAPI UpdateLayeredWindow(u32 hwnd, u32 dst_dc, const POINT* dst, const SIZE* size,
                                  u32 src_dc, const POINT* src, u32 color_key, const void* blend,
                                  u32 flags) {
    (void)hwnd; (void)dst_dc; (void)dst; (void)size; (void)src_dc; (void)src;
    (void)color_key; (void)blend; (void)flags;
    return TRUE_;
}

// ── Notifications and misc. window state ────────────────────────────────

void* MEW4GAPI RegisterDeviceNotificationA(u32 recipient, void* filter, u32 flags) {
    (void)recipient;
    (void)filter;
    (void)flags;
    return calloc(1, 16);
}

void* MEW4GAPI RegisterDeviceNotificationW(u32 recipient, void* filter, u32 flags) {
    return RegisterDeviceNotificationA(recipient, filter, flags);
}

BOOL MEW4GAPI UnregisterDeviceNotification(void* handle) {
    free(handle);
    return TRUE_;
}

static struct { u32 hwnd; u32 id; } g_help_ids[32];

BOOL MEW4GAPI SetWindowContextHelpId(u32 hwnd, u32 id) {
    for (u32 i = 0; i < ARRAY_SIZE(g_help_ids); i++) {
        if (g_help_ids[i].hwnd == hwnd || g_help_ids[i].hwnd == 0) {
            g_help_ids[i].hwnd = hwnd;
            g_help_ids[i].id = id;
            return TRUE_;
        }
    }
    return FALSE_;
}

void MEW4GAPI NotifyWinEvent(u32 event, u32 hwnd, i32 object, i32 child) {
    (void)event; (void)hwnd; (void)object; (void)child;
}

BOOL MEW4GAPI ShowOwnedPopups(u32 hwnd, BOOL show) {
    (void)hwnd;
    (void)show;
    return TRUE_;
}

BOOL MEW4GAPI LockWindowUpdate(u32 hwnd) {
    (void)hwnd;
    return TRUE_;
}

BOOL MEW4GAPI AnimateWindow(u32 hwnd, u32 time, u32 flags) {
    (void)time;
    (void)flags;
    return ShowWindow(hwnd, SW_SHOW) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI FlashWindowEx(void* info) {
    if (!info)
        return FALSE_;
    u32* p = (u32*)info;
    return FlashWindow(p[1], TRUE_);
}

BOOL MEW4GAPI AttachThreadInput(u32 attach, u32 attach_to, BOOL attach_flag) {
    (void)attach;
    (void)attach_to;
    (void)attach_flag;
    return TRUE_;
}

BOOL MEW4GAPI CloseWindow(u32 hwnd) {
    return ShowWindow(hwnd, SW_MINIMIZE) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI OpenIcon(u32 hwnd) {
    if (!IsWindow(hwnd))
        return FALSE_;
    ShowWindow(hwnd, SW_RESTORE);
    return TRUE_;
}

BOOL MEW4GAPI SendNotifyMessageA(u32 hwnd, u32 msg, u32 wp, u32 lp) {
    return PostMessageA(hwnd, msg, wp, lp);
}

BOOL MEW4GAPI SendNotifyMessageW(u32 hwnd, u32 msg, u32 wp, u32 lp) {
    return PostMessageW(hwnd, msg, wp, lp);
}

BOOL MEW4GAPI SendMessageTimeoutW(u32 hwnd, u32 msg, u32 wp, u32 lp, u32 flags, u32 timeout,
                                  u32* result) {
    (void)flags;
    if (hwnd != 0xFFFFu && !window_from_handle(hwnd)) {
        teb_set_last_error(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE_;
    }
    bool timed_out = false;
    u32 r = send_message_impl(hwnd, msg, wp, lp, true, timeout, &timed_out);
    if (timed_out) {
        teb_set_last_error(1460); // ERROR_TIMEOUT
        return FALSE_;
    }
    if (result)
        *result = r;
    return TRUE_;
}

BOOL MEW4GAPI GetWindowRgn(u32 hwnd, u32 hrgn) {
    Window* w = window_from_handle(hwnd);
    if (!w || !hrgn || !w->window_rgn)
        return 0; // ERROR
    RECT r = {0, 0, w->w, w->h};
    gdi_region_set_rect(hrgn, &r);
    return 2; // SIMPLEREGION
}

BOOL MEW4GAPI ChildWindowFromPointEx(u32 hwnd, POINT pt, u32 flags) {
    (void)flags;
    u32 found = hwnd;
    mew4g_mutex_lock(&g_window_lock);
    for (u32 i = 0; i < g_window_count; i++) {
        Window* w = g_windows[i];
        if (w->parent != hwnd)
            continue;
        if (pt.x >= w->x && pt.y >= w->y && pt.x < w->x + w->w && pt.y < w->y + w->h) {
            found = w->handle;
            break;
        }
    }
    mew4g_mutex_unlock(&g_window_lock);
    return found;
}

BOOL MEW4GAPI EnumChildWindows(u32 parent, u32 proc, i32 lparam) {
    if (!proc)
        return FALSE_;
    u32 handles[ARRAY_SIZE(g_windows)];
    u32 count = 0;
    mew4g_mutex_lock(&g_window_lock);
    for (u32 i = 0; i < g_window_count; i++) {
        Window* w = g_windows[i];
        if (w->parent == parent)
            handles[count++] = w->handle;
    }
    mew4g_mutex_unlock(&g_window_lock);
    typedef BOOL(MEW4GAPI* Cb)(u32, i32);
    Cb cb = (Cb)(uptr)proc;
    for (u32 i = 0; i < count; i++) {
        GuestCallFp fp;
        if (!cb(handles[i], lparam))
            return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI EnumThreadWindows(u32 thread, u32 proc, i32 lparam) {
    if (!proc)
        return FALSE_;
    u32 handles[ARRAY_SIZE(g_windows)];
    u32 count = 0;
    mew4g_mutex_lock(&g_window_lock);
    for (u32 i = 0; i < g_window_count; i++) {
        Window* w = g_windows[i];
        // EnumThreadWindows, like EnumWindows, skips child windows.
        if (w->owner_thread == thread && w->parent == 0)
            handles[count++] = w->handle;
    }
    mew4g_mutex_unlock(&g_window_lock);
    typedef BOOL(MEW4GAPI* Cb)(u32, i32);
    Cb cb = (Cb)(uptr)proc;
    for (u32 i = 0; i < count; i++) {
        GuestCallFp fp;
        if (!cb(handles[i], lparam))
            return FALSE_;
    }
    return TRUE_;
}

