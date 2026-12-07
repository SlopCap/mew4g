#include "internal.h"

// ---------------------------------------------------------------------------
// Dialogs, DDE, hotkeys and misc text helpers
// ---------------------------------------------------------------------------

BOOL MEW4GAPI IsDialogMessageW(u32 hwnd, MSG* msg) {
    (void)hwnd; (void)msg;
    return FALSE_;
}

u32 MEW4GAPI CreateDialogIndirectParamW(u32 inst, const void* tmpl, u32 parent,
                                        u32 proc, u32 initparam) {
    u32 style = 0x80cf0000u; // WS_POPUP|WS_CAPTION|WS_SYSMENU fallback
    i32 x = 0, y = 0, cx = 240, cy = 120;
    if (tmpl) {
        const u8* p = (const u8*)tmpl;
        style = *(const u32*)p;
        x = *(const i16*)(p + 12);
        y = *(const i16*)(p + 14);
        cx = *(const i16*)(p + 16);
        cy = *(const i16*)(p + 18);
        if (cx <= 0) cx = 240;
        if (cy <= 0) cy = 120;
    }
    u32 hdlg = CreateWindowExA(0, "#32770", "", style, x, y, cx, cy, parent, 0, inst,
                               nullptr);
    Window* dlg = window_from_handle(hdlg);
    if (!dlg)
        return 0;
    dlg->wndproc = proc;
    dlg->is_dialog = true;
    if (dlg->wnd_extra_size < 32) {
        u8* extra = (u8*)calloc(1, 32);
        if (extra) {
            if (dlg->wnd_extra_bytes && dlg->wnd_extra_size > 0)
                memcpy(extra, dlg->wnd_extra_bytes, (usize)dlg->wnd_extra_size);
            free(dlg->wnd_extra_bytes);
            dlg->wnd_extra_bytes = extra;
            dlg->wnd_extra_size = 32;
        }
    }
    if (proc)
        SendMessageA(hdlg, 0x110 /*WM_INITDIALOG*/, 0, initparam);
    return hdlg;
}

i32 MEW4GAPI DialogBoxParamW(u32 inst, const u16* name, u32 parent, u32 proc,
                             u32 initparam) {
    ModalDialogState state = {0, 0, false, g_modal_dialog};
    g_modal_dialog = &state;
    bool enabled = parent && IsWindowEnabled(parent);
    if (enabled) EnableWindow(parent, FALSE_);
    u32 dlg = CreateDialogParamW(inst, name, parent, proc, initparam);
    if (!state.hwnd) state.hwnd = dlg;
    if (!dlg && !state.ended) {
        if (enabled) EnableWindow(parent, TRUE_);
        g_modal_dialog = state.previous;
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return -1;
    }
    MSG msg;
    while (!state.ended && IsWindow(dlg)) {
        i32 r = GetMessageA(&msg, 0, 0, 0);
        if (r <= 0) {
            if (r == 0) PostQuitMessage((i32)msg.wParam);
            break;
        }
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }
    if (enabled) EnableWindow(parent, TRUE_);
    g_modal_dialog = state.previous;
    return state.result;
}

i32 MEW4GAPI MessageBeep(u32 type) {
    (void)type;
    return 1;
}

BOOL MEW4GAPI ExitWindowsEx(u32 flags, u32 reason) {
    (void)flags; (void)reason;
    return TRUE_;
}

u32 MEW4GAPI WaitForInputIdle(u32 process, u32 ms) {
    (void)process; (void)ms;
    return 0;
}

BOOL MEW4GAPI WinHelpW(u32 hwnd, const u16* file, u32 cmd, u32 data) {
    (void)hwnd; (void)file; (void)cmd; (void)data;
    return TRUE_;
}

static u8 acp_to_lower_byte(u8 b) {
    u32 l = unicode::to_lower(unicode::codepage_to_wide(1252, b));
    i32 mapped = l <= 0xffff ? unicode::wide_to_codepage(1252, (u16)l) : -1;
    return mapped >= 0 ? (u8)mapped : b;
}

const char* MEW4GAPI CharLowerA(const char* s) {
    if (!s)
        return s;
    if ((uptr)s < 0x10000)
        return (const char*)(uptr)acp_to_lower_byte((u8)(uptr)s);
    char* p = (char*)(uptr)s;
    for (; *p; p++)
        *p = (char)acp_to_lower_byte((u8)*p);
    return s;
}

// Char*BuffW translate up to cchLength characters in place and stop at a NUL.
// The return value is the number of characters translated, matching Windows.
u32 MEW4GAPI CharLowerBuffW(u16* str, u32 len) {
    if (!str)
        return 0;
    u32 i = 0;
    while (i < len && str[i])
        i++;
    unicode::map(str, (i32)i, str, (i32)i, unicode::kLower);
    return i;
}

u32 MEW4GAPI CharLowerBuffA(char* str, u32 len) {
    if (!str)
        return 0;
    u32 i = 0;
    for (; i < len && str[i]; i++)
        str[i] = (char)acp_to_lower_byte((u8)str[i]);
    return i;
}

u32 MEW4GAPI CharUpperBuffW(u16* str, u32 len) {
    if (!str)
        return 0;
    u32 i = 0;
    while (i < len && str[i])
        i++;
    unicode::map(str, (i32)i, str, (i32)i, unicode::kUpper);
    return i;
}

i32 MEW4GAPI wvsprintfA(char* out, const char* fmt, void* arglist) {
    if (!out || !fmt)
        return 0;
    u32* args = (u32*)arglist;
    char* o = out;
    char* end = out + 1023;
    auto putc_cap = [&](char ch) {
        if (o < end)
            *o++ = ch;
    };
    auto next_arg = [&]() -> u32 {
        return args ? *args++ : 0;
    };
    for (const char* p = fmt; *p && o < end; p++) {
        if (*p != '%') {
            putc_cap(*p);
            continue;
        }
        p++;
        while (*p == '-' || *p == '+' || *p == '0' || *p == ' ' || *p == '#') p++;
        while (*p >= '0' && *p <= '9') p++;
        if (*p == '.') {
            p++;
            while (*p >= '0' && *p <= '9') p++;
        }
        while (*p == 'h' || *p == 'l' || *p == 'L') p++;
        if (!*p)
            break;
        switch (*p) {
        case 's':
        case 'S': {
            const char* s = (const char*)(uptr)next_arg();
            if (!s) s = "(null)";
            while (*s && o < end) putc_cap(*s++);
            break;
        }
        case 'c':
        case 'C':
            putc_cap((char)next_arg());
            break;
        case 'd':
        case 'i': {
            i32 v = (i32)next_arg();
            u32 uv = (v < 0) ? (0u - (u32)v) : (u32)v;
            char tmp[32];
            i32 n = 0;
            if (v < 0) putc_cap('-');
            do { tmp[n++] = (char)('0' + uv % 10); uv /= 10; } while (uv);
            while (n && o < end) putc_cap(tmp[--n]);
            break;
        }
        case 'u': {
            u32 v = next_arg();
            char tmp[32];
            i32 n = 0;
            do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
            while (n && o < end) putc_cap(tmp[--n]);
            break;
        }
        case 'x':
        case 'X': {
            u32 v = next_arg();
            const char* hex = (*p == 'x') ? "0123456789abcdef" : "0123456789ABCDEF";
            char tmp[32];
            i32 n = 0;
            do { tmp[n++] = hex[v & 0xf]; v >>= 4; } while (v);
            while (n && o < end) putc_cap(tmp[--n]);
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
            while (n && o < end) putc_cap(tmp[--n]);
            break;
        }
        case '%': putc_cap('%'); break;
        default: putc_cap('%'); putc_cap(*p); break;
        }
    }
    *o = 0;
    return (i32)(o - out);
}

HotKey_ g_hotkeys[32];

BOOL MEW4GAPI RegisterHotKey(u32 hwnd, i32 id, u32 mods, u32 vk) {
    for (u32 i = 0; i < ARRAY_SIZE(g_hotkeys); i++) {
        if (g_hotkeys[i].used && g_hotkeys[i].id == id && g_hotkeys[i].hwnd == hwnd) {
            g_hotkeys[i].mods = mods;
            g_hotkeys[i].vk = vk;
            return TRUE_;
        }
    }
    for (u32 i = 0; i < ARRAY_SIZE(g_hotkeys); i++) {
        if (!g_hotkeys[i].used) {
            g_hotkeys[i].used = true;
            g_hotkeys[i].hwnd = hwnd;
            g_hotkeys[i].id = id;
            g_hotkeys[i].mods = mods;
            g_hotkeys[i].vk = vk;
            return TRUE_;
        }
    }
    return FALSE_;
}

BOOL MEW4GAPI UnregisterHotKey(u32 hwnd, i32 id) {
    for (u32 i = 0; i < ARRAY_SIZE(g_hotkeys); i++) {
        if (g_hotkeys[i].used && g_hotkeys[i].id == id && g_hotkeys[i].hwnd == hwnd) {
            g_hotkeys[i].used = false;
            return TRUE_;
        }
    }
    return FALSE_;
}

RegMsg_ g_reg_msgs[64];
u32 g_reg_msg_count = 0;

u32 MEW4GAPI RegisterWindowMessageW(const u16* name) {
    char utf8[128];
    utf16_to_utf8(name, -1, utf8, sizeof(utf8));
    for (u32 i = 0; i < g_reg_msg_count; i++)
        if (strcasecmp(g_reg_msgs[i].name, utf8) == 0)
            return g_reg_msgs[i].id;
    if (g_reg_msg_count >= ARRAY_SIZE(g_reg_msgs))
        return 0xC000;
    RegMsg_* m = &g_reg_msgs[g_reg_msg_count];
    strncpy(m->name, utf8, sizeof(m->name) - 1);
    m->name[sizeof(m->name) - 1] = 0;
    m->id = 0xC000 + g_reg_msg_count;
    g_reg_msg_count++;
    return m->id;
}

i32 MEW4GAPI GetTabbedTextExtentW(u32 hdc, const u16* text, i32 count, i32 ntabs,
                                 const i32* tabs) {
    if (!text)
        return 0;
    if (count < 0)
        count = string_len_w(text);
    i32 x = 0, height = 0;
    i32 tab_index = 0;
    i32 seg_start = 0;
    char utf8[1024];
    for (i32 i = 0; i <= count; i++) {
        if (i == count || text[i] == '\t') {
            i32 n = utf8_to_utf16(nullptr, 0, nullptr, 0);
            (void)n;
            i32 len = i - seg_start;
            if (len > 0) {
                utf16_to_utf8(text + seg_start, len, utf8, sizeof(utf8));
                i32 w = 0, h = 0;
                gdi_text_extent(hdc, utf8, -1, &w, &h);
                x += w;
                if (h > height) height = h;
            }
            if (i < count) {
                i32 stop = (ntabs > 0 && tab_index < ntabs) ? tabs[tab_index]
                                                           : x + 8 * 8;
                tab_index++;
                if (stop > x)
                    x = stop;
                seg_start = i + 1;
            }
        }
    }
    return (height << 16) | (x & 0xffff);
}

i32 MEW4GAPI TabbedTextOutW(u32 hdc, i32 x, i32 y, const u16* text, i32 count,
                           i32 ntabs, const i32* tabs, i32 origin) {
    if (!text)
        return 0;
    if (count < 0)
        count = string_len_w(text);
    i32 cx = x, height = 0;
    i32 tab_index = 0;
    i32 seg_start = 0;
    char utf8[1024];
    for (i32 i = 0; i <= count; i++) {
        if (i == count || text[i] == '\t') {
            i32 len = i - seg_start;
            if (len > 0) {
                utf16_to_utf8(text + seg_start, len, utf8, sizeof(utf8));
                gdi_draw_text(hdc, cx, y, utf8, -1);
                i32 w = 0, h = 0;
                gdi_text_extent(hdc, utf8, -1, &w, &h);
                cx += w;
                if (h > height) height = h;
            }
            if (i < count) {
                i32 stop = (ntabs > 0 && tab_index < ntabs)
                               ? origin + tabs[tab_index]
                               : cx + 8 * 8;
                tab_index++;
                if (stop > cx)
                    cx = stop;
                seg_start = i + 1;
            }
        }
    }
    return ((y + height) << 16) | (cx & 0xffff);
}

BOOL MEW4GAPI GrayStringW(u32 hdc, u32 hbrush, u32 output, i32 lparam, i32 count,
                          i32 x, i32 y, i32 w, i32 h) {
    (void)hbrush; (void)w; (void)h;
    if (output) {
        typedef BOOL(MEW4GAPI* OutFn)(u32, i32, i32);
        GuestCallFp fp;
        return ((OutFn)(uptr)output)(hdc, lparam, count);
    }
    if (!lparam)
        return FALSE_;
    char utf8[1024];
    utf16_to_utf8((const u16*)(uptr)lparam, count, utf8, sizeof(utf8));
    return gdi_draw_text(hdc, x, y, utf8, -1) ? TRUE_ : FALSE_;
}

// Minimal DDE surface: no conversation can be established, and the last error
// reports that, which is what the common-control code expects.

BOOL MEW4GAPI DdeInitializeW(u32* pid, u32 callback, u32 cmd, u32 res) {
    (void)callback; (void)cmd; (void)res;
    if (pid)
        *pid = 1;
    return DMLERR_NO_ERROR;
}

u32 MEW4GAPI DdeGetLastError(u32 id) {
    (void)id;
    return DMLERR_NO_CONV_ESTABLISHED;
}

u32 MEW4GAPI DdeConnect(u32 id, u32 service, u32 topic, void* ctx) {
    (void)id; (void)service; (void)topic; (void)ctx;
    return 0;
}

u32 MEW4GAPI DdeCreateStringHandleW(u32 id, const u16* str, i32 cp) {
    (void)id; (void)str; (void)cp;
    return 0;
}

u32 MEW4GAPI DdeCreateDataHandle(u32 id, const u8* data, u32 len, u32 offset,
                                u32 format, u32 advf) {
    (void)id; (void)data; (void)len; (void)offset; (void)format; (void)advf;
    return 0;
}

u32 MEW4GAPI DdeClientTransaction(const u8* data, u32 len, u32 conv, u32 fmt,
                                 u32 type, u32 timeout, u32* result) {
    (void)data; (void)len; (void)conv; (void)fmt; (void)type; (void)timeout;
    if (result)
        *result = 0;
    return 0;
}

BOOL MEW4GAPI DdeDisconnect(u32 conv) {
    (void)conv;
    return FALSE_;
}

u32 MEW4GAPI DdeGetData(u32 data, u8* out, u32 max, u32 offset) {
    (void)data; (void)out; (void)max; (void)offset;
    return 0;
}

BOOL MEW4GAPI DdeFreeStringHandle(u32 id, u32 str) {
    (void)id; (void)str;
    return TRUE_;
}

BOOL MEW4GAPI DdeFreeDataHandle(u32 data) {
    (void)data;
    return TRUE_;
}

u32 MEW4GAPI DdeQueryStringW(u32 id, u32 str, u16* out, u32 max, i32 cp) {
    (void)id; (void)str; (void)cp;
    if (out && max)
        out[0] = 0;
    return 0;
}

BOOL MEW4GAPI DdeUninitialize(u32 id) {
    (void)id;
    return TRUE_;
}

u32 MEW4GAPI DdeNameService(u32 id, u32 service, u32 res, u32 cmd) {
    (void)id; (void)service; (void)res; (void)cmd;
    return 0;
}

BOOL MEW4GAPI DdePostAdvise(u32 id, u32 topic, u32 item) {
    (void)id; (void)topic; (void)item;
    return FALSE_;
}

