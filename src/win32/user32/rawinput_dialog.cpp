#include "internal.h"

// --- Raw Input API --------------------------------------------------------

BOOL MEW4GAPI RegisterRawInputDevices(const RawInputDevice32* devices, u32 count,
                                     u32 size) {
    if (!devices || size < sizeof(RawInputDevice32) || count > kRawMaxDevices) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    // Windows validates the whole array before registering anything: a
    // RIDEV_REMOVE entry must not name a target window, and RIDEV_INPUTSINK
    // (receive input while not in the foreground) must name one.
    for (u32 i = 0; i < count; i++) {
        const RawInputDevice32& d = devices[i];
        bool remove = (d.flags & 0x00000001u) != 0;
        bool inputsink = (d.flags & 0x00000100u) != 0;
        if ((remove && d.target) || (!remove && inputsink && !d.target)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE_;
        }
    }
    // RIDEV_REMOVE (0x1) unregisters a usage instead of adding it, and a
    // re-registration replaces the existing entry rather than duplicating it.
    mew4g_mutex_lock(&g_input_lock);
    bool was_raw_mouse = g_raw_mouse;
    for (u32 i = 0; i < count; i++) {
        const RawInputDevice32& d = devices[i];
        if (d.flags & 0x00000001u) {
            for (u32 j = 0; j < g_raw_device_count; j++) {
                if (g_raw_devices[j].usage_page == d.usage_page &&
                    g_raw_devices[j].usage == d.usage) {
                    for (u32 k = j; k + 1 < g_raw_device_count; k++)
                        g_raw_devices[k] = g_raw_devices[k + 1];
                    g_raw_device_count--;
                    break;
                }
            }
            continue;
        }
        bool replaced = false;
        for (u32 j = 0; j < g_raw_device_count; j++) {
            if (g_raw_devices[j].usage_page == d.usage_page &&
                g_raw_devices[j].usage == d.usage) {
                g_raw_devices[j] = d;
                replaced = true;
                break;
            }
        }
        if (!replaced && g_raw_device_count < kRawMaxDevices)
            g_raw_devices[g_raw_device_count++] = d;
    }
    // Raw-input games read mouse deltas from WM_INPUT. Allow SDL relative mode
    // as soon as the guest hides the cursor; menus still get an absolute pointer.
    g_raw_mouse = raw_registered(kRawMouse);
    bool raw_mouse = g_raw_mouse;
    mew4g_mutex_unlock(&g_input_lock);
    if (raw_mouse != was_raw_mouse)
        update_mouse_mode();
    LOG_DEBUG("user32: RegisterRawInputDevices count=%u raw_mouse=%d", count, raw_mouse);
    return TRUE_;
}

u32 MEW4GAPI GetRawInputData(u32 hraw, u32 command, void* data, u32* size,
                             u32 header_size) {
    (void)header_size;
    u32 slot = hraw & (kRawMaxPackets - 1);
    u8 packet_copy[kRawPacketSize];
    // Validate and copy under the same lock, so the producer cannot reuse the
    // slot between the handle check and the copy.
    mew4g_mutex_lock(&g_input_lock);
    bool valid = (hraw & kRawHandleTagMask) == kRawHandleTag &&
                 g_raw_handle[slot] == hraw;
    if (valid) {
        memcpy(packet_copy, g_raw_packets[slot], sizeof(packet_copy));
        // Prevent coalescing from changing a packet after a header or size
        // query as well as after a complete read.
        g_raw_inspected[slot] = true;
    }
    mew4g_mutex_unlock(&g_input_lock);
    if (!valid) {
        if (size)
            *size = 0;
        return (u32)-1;
    }
    const u8* packet = packet_copy;
    u32 total = *(const u32*)(packet + 4);
    if (total < 16 || total > kRawPacketSize)
        total = kRawPacketSize;
    u32 needed = command == kRidHeader ? 16 : total;
    if (!data) {
        if (size)
            *size = needed;
        return 0;
    }
    if (!size || *size < needed) {
        if (size)
            *size = needed;
        return (u32)-1;
    }
    memcpy(data, packet, needed);
    *size = needed;
    if (command == kRidInput) {
        mew4g_mutex_lock(&g_input_lock);
        if (g_raw_handle[slot] == hraw) {
            g_raw_read[slot] = true;
            if (!g_raw_pending[slot] && g_current_raw_handle != hraw)
                g_raw_queued[slot] = false;
        }
        mew4g_mutex_unlock(&g_input_lock);
    }
    return needed;
}

u32 MEW4GAPI GetRawInputDeviceList(void* list, u32* count, u32 size) {
    const u32 devices = 2;
    if (!count)
        return (u32)-1;
    if (!list) {
        *count = devices;
        return 0;
    }
    if (*count < devices || size < 8) {
        *count = devices;
        return (u32)-1;
    }
    struct Entry {
        u32 handle;
        u32 type;
    } entries[2] = {{0x4b42, kRawKeyboard}, {0x4d4f, kRawMouse}};
    memcpy(list, entries, sizeof(entries));
    *count = devices;
    return devices;
}

static u32 raw_device_info(u32 device, u32 command, void* data, u32* size,
                           bool wide) {
    if (!size)
        return (u32)-1;
    if (command == kRidiDeviceName) {
        const char* name = device == 0x4b42 ? "\\\\?\\mew4g-keyboard"
                                            : "\\\\?\\mew4g-mouse";
        // RIDI_DEVICENAME reports its pcbSize in characters, not bytes, and the
        // W form must hand back a UTF-16 string.
        u16 wname[64];
        u32 chars;
        if (wide)
            chars = (u32)utf8_to_utf16(name, -1, wname, 64) + 1;
        else
            chars = (u32)strlen(name) + 1;
        if (!data) {
            *size = chars;
            return 0;
        }
        if (*size < chars) {
            *size = chars;
            return (u32)-1;
        }
        if (wide)
            memcpy(data, wname, chars * sizeof(u16));
        else
            memcpy(data, name, chars);
        *size = chars;
        return chars;
    }
    if (command == kRidiDeviceInfo) {
        bool keyboard = device == 0x4b42;
        // RID_DEVICE_INFO is cbSize + dwType + union{mouse, keyboard, hid}:
        // always 32 bytes on 32-bit Windows regardless of device type.
        u32 needed = 32;
        if (!data) {
            *size = needed;
            return 0;
        }
        if (*size < needed) {
            *size = needed;
            return (u32)-1;
        }
        u8* out = (u8*)data;
        memset(out, 0, needed);
        *(u32*)(out + 0) = needed;                       // cbSize
        *(u32*)(out + 4) = keyboard ? kRawKeyboard : kRawMouse; // dwType
        if (keyboard) {
            // RID_DEVICE_INFO_KEYBOARD: type, sub-type, mode, function keys,
            // indicators, total keys.
            *(u32*)(out + 8) = 0x81;  // IBM enhanced 101/102-key
            *(u32*)(out + 12) = 0;    // sub-type
            *(u32*)(out + 16) = 1;    // keyboard mode
            *(u32*)(out + 20) = 12;   // function keys
            *(u32*)(out + 24) = 3;    // indicators
            *(u32*)(out + 28) = 101;  // total keys
        } else {
            // RID_DEVICE_INFO_MOUSE: id, buttons, sample rate, horizontal wheel.
            *(u32*)(out + 8) = 0;     // dwId
            *(u32*)(out + 12) = 5;    // buttons
            *(u32*)(out + 16) = 0;    // sample rate
            *(u32*)(out + 20) = 1;    // has horizontal wheel
        }
        *size = needed;
        return needed;
    }
    *size = 0;
    return (u32)-1;
}

u32 MEW4GAPI GetRawInputDeviceInfoA(u32 device, u32 command, void* data, u32* size) {
    return raw_device_info(device, command, data, size, false);
}

u32 MEW4GAPI GetRawInputDeviceInfoW(u32 device, u32 command, void* data, u32* size) {
    return raw_device_info(device, command, data, size, true);
}

u32 MEW4GAPI GetRawInputBuffer(void* data, u32* size, u32 header_size) {
    (void)data;
    (void)header_size;
    if (size)
        *size = 0;
    return 0;
}

u32 MEW4GAPI DefRawInputProc(void* input, i32 count, u32 size) {
    (void)input;
    (void)count;
    (void)size;
    return 0;
}


// --- Dialog templates ------------------------------------------------------
namespace {



void dlg_utf16(const u16* src, char* out, usize cap) {
    if (!out || cap == 0)
        return;
    i32 n = utf16_to_utf8(src, -1, out, (i32)cap);
    if (n < 0)
        out[0] = 0;
}

const char* dlg_control_class(u16 ordinal) {
    switch (ordinal) {
    case 0x80: return "Button";
    case 0x81: return "Edit";
    case 0x82: return "Static";
    case 0x83: return "ListBox";
    case 0x84: return "ScrollBar";
    case 0x85: return "ComboBox";
    default: return "#32770";
    }
}

void dlg_read_menu(DlgReader& r) {
    u16 first = r.u16v();
    if (first == 0)
        return;
    if (first == 0xffff) {
        r.u16v();
        return;
    }
    r.p -= 2;
    r.str();
}

void dlg_read_class(DlgReader& r, char* out, usize cap) {
    if (!r.avail(2)) {
        out[0] = 0;
        return;
    }
    u16 first = *(const u16*)r.p;
    if (first == 0) {
        r.p += 2;
        strncpy(out, "#32770", cap - 1);
        out[cap - 1] = 0;
        return;
    }
    if (first == 0xffff) {
        r.p += 2;
        u16 ordinal = r.u16v();
        strncpy(out, dlg_control_class(ordinal), cap - 1);
        out[cap - 1] = 0;
        return;
    }
    dlg_utf16(r.str(), out, cap);
}

i32 dlg_x(i32 v) { return v * 8 / 4; }
i32 dlg_y(i32 v) { return v * 16 / 8; }

u32 dialog_create_template(const void* data, u32 size, u32 parent, u32 proc, u32 initparam,
                           u32 inst) {
    DlgReader r = {(const u8*)data, (const u8*)data + size};
    if (!r.avail(4))
        return 0;
    bool ex = false;
    u16 v0 = r.u16v();
    u16 v1 = r.u16v();
    if (v0 == 1 && v1 == 0xffff) {
        ex = true;
        r.u32v(); // help id
    } else {
        r.p -= 4;
    }

    u32 style = 0, exstyle = 0;
    if (ex) {
        exstyle = r.u32v();
        style = r.u32v();
    } else {
        style = r.u32v();
        exstyle = r.u32v();
    }
    u16 item_count = r.u16v();
    i16 x = r.i16v(), y = r.i16v(), cx = r.i16v(), cy = r.i16v();
    if (item_count > 1024)
        return 0;

    dlg_read_menu(r);
    char class_name[64];
    dlg_read_class(r, class_name, sizeof(class_name));
    const u16* title_w = r.str();
    char title[256];
    dlg_utf16(title_w, title, sizeof(title));

    if (style & kDsSetFont) {
        r.u16v(); // point size
        if (ex)
            r.skip(4); // weight, italic, charset
        r.str(); // typeface
    }

    i32 px = (x == (i16)0x8000) ? 100 : dlg_x(x);
    i32 py = (y == (i16)0x8000) ? 100 : dlg_y(y);
    i32 pw = dlg_x(cx);
    i32 ph = dlg_y(cy);
    if (pw <= 0)
        pw = 640;
    if (ph <= 0)
        ph = 480;

    u32 hdlg = CreateWindowExA(exstyle, class_name, title, style, px, py, pw, ph, parent,
                               0, inst, nullptr);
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

    for (u16 i = 0; i < item_count && r.p < r.end; i++) {
        usize off = (usize)(r.p - (const u8*)data);
        usize pad = (4u - (off & 3u)) & 3u;
        r.skip(pad);
        if (!r.avail(ex ? 24 : 18))
            break;
        u32 item_style = 0, item_ex = 0;
        if (ex) {
            r.u32v(); // help id
            item_ex = r.u32v();
            item_style = r.u32v();
        } else {
            item_style = r.u32v();
            item_ex = r.u32v();
        }
        i16 ix = r.i16v(), iy = r.i16v(), icx = r.i16v(), icy = r.i16v();
        u32 id = ex ? r.u32v() : (u32)r.u16v();
        char item_class[64];
        dlg_read_class(r, item_class, sizeof(item_class));
        char text[256];
        text[0] = 0;
        if (r.avail(2) && *(const u16*)r.p == 0xffff) {
            r.u16v();
            r.u16v(); // resource ordinal
        } else {
            const u16* text_w = r.str();
            dlg_utf16(text_w, text, sizeof(text));
        }
        u16 extra = r.u16v();
        r.skip(extra);
        CreateWindowExA(item_ex, item_class, text, item_style, dlg_x(ix), dlg_y(iy),
                        dlg_x(icx), dlg_y(icy), hdlg, id, inst, nullptr);
    }

    if (proc)
        SendMessageA(hdlg, kWmInitDialog, 0, initparam);
    return hdlg;
}

} // namespace

u32 MEW4GAPI CreateDialogParamA(u32 inst, const char* name, u32 parent, u32 proc,
                                u32 initparam) {
    Module* m = inst ? module_find_by_base(inst) : module_main();
    if (!m)
        m = module_main();
    if (!m)
        return 0;
    const ImageResourceDataEntry* entry = nullptr;
    bool found = false;
    u32 id = (u32)(uptr)name;
    if (id <= 0xffff) {
        found = resource_find(m, 5, nullptr, id, nullptr, &entry);
    } else if (name) {
        found = resource_find(m, 5, nullptr, 0, name, &entry);
    }
    if (!found || !entry)
        return 0;
    const void* data = resource_load(m, (u32)(uptr)entry);
    u32 size = resource_size(m, (u32)(uptr)entry);
    if (!data || size < 8)
        return 0;
    return dialog_create_template(data, size, parent, proc, initparam, inst);
}

u32 MEW4GAPI CreateDialogParamW(u32 inst, const u16* name, u32 parent, u32 proc,
                                u32 initparam) {
    uptr raw = (uptr)name;
    if (raw <= 0xffff)
        return CreateDialogParamA(inst, (const char*)raw, parent, proc, initparam);
    char utf8[256];
    utf16_to_utf8(name, -1, utf8, sizeof(utf8));
    return CreateDialogParamA(inst, utf8, parent, proc, initparam);
}

u32 MEW4GAPI GetDlgItem(u32 hwnd, i32 id) {
    u32 found = 0;
    mew4g_mutex_lock(&g_window_lock);
    for (u32 i = 0; i < g_window_count; i++) {
        Window* w = g_windows[i];
        if (w->parent == hwnd && w->control_id == (u32)id) {
            found = w->handle;
            break;
        }
    }
    mew4g_mutex_unlock(&g_window_lock);
    return found;
}

u32 MEW4GAPI SendDlgItemMessageA(u32 hwnd, i32 id, u32 msg, u32 wp, u32 lp) {
    u32 child = GetDlgItem(hwnd, id);
    return child ? SendMessageA(child, msg, wp, lp) : 0;
}

u32 MEW4GAPI SendDlgItemMessageW(u32 hwnd, i32 id, u32 msg, u32 wp, u32 lp) {
    return SendDlgItemMessageA(hwnd, id, msg, wp, lp);
}

BOOL MEW4GAPI SetDlgItemTextA(u32 hwnd, i32 id, const char* text) {
    u32 child = GetDlgItem(hwnd, id);
    return child ? (BOOL)SendMessageA(child, WM_SETTEXT, 0, (u32)(uptr)text) : FALSE_;
}

BOOL MEW4GAPI SetDlgItemTextW(u32 hwnd, i32 id, const u16* text) {
    u32 child = GetDlgItem(hwnd, id);
    if (!child)
        return FALSE_;
    char utf8[512];
    utf16_to_utf8(text, -1, utf8, sizeof(utf8));
    return (BOOL)SendMessageA(child, WM_SETTEXT, 0, (u32)(uptr)utf8);
}

i32 MEW4GAPI GetDlgItemTextA(u32 hwnd, i32 id, char* text, i32 cap) {
    if (!text || cap <= 0)
        return 0;
    text[0] = 0;
    u32 child = GetDlgItem(hwnd, id);
    if (!child)
        return 0;
    u32 n = SendMessageA(child, WM_GETTEXT, (u32)cap, (u32)(uptr)text);
    if (n == 0)
        return GetWindowTextA(child, text, cap);
    return (i32)n;
}

i32 MEW4GAPI GetDlgItemTextW(u32 hwnd, i32 id, u16* text, i32 cap) {
    if (!text || cap <= 0)
        return 0;
    text[0] = 0;
    u32 child = GetDlgItem(hwnd, id);
    if (!child)
        return 0;
    char utf8[512];
    u32 n = SendMessageA(child, WM_GETTEXT, sizeof(utf8), (u32)(uptr)utf8);
    if (n == 0)
        return GetWindowTextW(child, text, cap);
    utf8_to_utf16(utf8, -1, text, cap);
    return string_len_w(text);
}

// --- Synthetic input, layout queries and tracking -------------------------

i32 MEW4GAPI VkKeyScanA(char ch) {
    switch (ch) {
    case ' ': return 0x20;
    case '\t': return 0x09;
    case '\r': return 0x0D;
    case '\b': return 0x08;
    case 0x1B: return 0x1B;
    default: break;
    }
    if (ch >= 'a' && ch <= 'z')
        return 'A' + (ch - 'a');
    if (ch >= 'A' && ch <= 'Z')
        return 0x100 | ('A' + (ch - 'A'));
    if (ch >= '0' && ch <= '9')
        return ch;
    const char* shifted = ")!@#$%^&*(";
    for (i32 i = 0; shifted[i]; i++)
        if (ch == shifted[i])
            return 0x100 | ('0' + i);
    switch (ch) {
    case '-': return 0xBD;
    case '=': return 0xBB;
    case '[': return 0xDB;
    case ']': return 0xDD;
    case '\\': return 0xDC;
    case ';': return 0xBA;
    case '\'': return 0xDE;
    case ',': return 0xBC;
    case '.': return 0xBE;
    case '/': return 0xBF;
    case '`': return 0xC0;
    case '_': return 0x100 | 0xBD;
    case '+': return 0x100 | 0xBB;
    case '{': return 0x100 | 0xDB;
    case '}': return 0x100 | 0xDD;
    case '|': return 0x100 | 0xDC;
    case ':': return 0x100 | 0xBA;
    case '"': return 0x100 | 0xDE;
    case '<': return 0x100 | 0xBC;
    case '>': return 0x100 | 0xBE;
    case '?': return 0x100 | 0xBF;
    case '~': return 0x100 | 0xC0;
    default: return -1;
    }
}

i32 MEW4GAPI VkKeyScanW(u16 ch) {
    return VkKeyScanA((char)(ch & 0xff));
}

i32 MEW4GAPI VkKeyScanExA(char ch, u32 layout) {
    (void)layout;
    return VkKeyScanA(ch);
}

i32 MEW4GAPI VkKeyScanExW(u16 ch, u32 layout) {
    (void)layout;
    return VkKeyScanA((char)(ch & 0xff));
}

u32 MEW4GAPI MapVirtualKeyExA(u32 code, u32 map_type, u32 layout) {
    (void)layout;
    return MapVirtualKeyA(code, map_type);
}

u32 MEW4GAPI MapVirtualKeyExW(u32 code, u32 map_type, u32 layout) {
    (void)layout;
    return MapVirtualKeyA(code, map_type);
}

i32 MEW4GAPI GetKeyboardType(i32 type_flag) {
    switch (type_flag) {
    case 0: return 1;  // IBM enhanced 101/102-key
    case 1: return 0;  // IBM PC/XT or compatible
    case 2: return 12; // number of function keys
    default: return 0;
    }
}

BOOL MEW4GAPI GetInputState(void) {
    return (GetQueueStatus(0x0007) >> 16) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI BlockInput(BOOL block) {
    (void)block;
    return TRUE_;
}

BOOL MEW4GAPI SwapMouseButton(BOOL swap) {
    (void)swap;
    return FALSE_; // buttons stay in their physical order
}

BOOL MEW4GAPI SetDoubleClickTime(u32 ms) {
    set_double_click_time(ms);
    return TRUE_;
}

u32 MEW4GAPI GetLastInputInfo(LASTINPUTINFO* info) {
    if (!info || info->cbSize != sizeof(LASTINPUTINFO))
        return FALSE_;
    info->dwTime = __atomic_load_n(&g_last_input_time, __ATOMIC_RELAXED);
    return TRUE_;
}

static u32 input_target_window(void) {
    if (g_focus_hwnd)
        return g_focus_hwnd;
    mew4g_mutex_lock(&g_window_lock);
    u32 h = g_window_count ? g_windows[0]->handle : 0;
    mew4g_mutex_unlock(&g_window_lock);
    return h;
}

void MEW4GAPI keybd_event(u8 vk, u8 scan, u32 flags, u32 extra) {
    (void)extra;
    record_input_time(time_get_tick_count());
    u32 hwnd = input_target_window();
    if (!hwnd)
        return;
    bool down = (flags & 0x0002) == 0; // KEYEVENTF_KEYUP
    u8 dik = scan ? scan : (u8)scan_from_vk(vk);
    if (flags & 0x0001) // KEYEVENTF_EXTENDEDKEY
        dik |= 0x80;
    if (vk || dik)
        raw_emit_key(vk, dik, down);
    // Synthetic input comes from the driver's point of view, so it moves the
    // physical as well as the queue state (GetAsyncKeyState sees it before the
    // posted message is retrieved).
    mew4g_mutex_lock(&g_input_lock);
    bool was_down = dik ? g_dik_state[dik] != 0 : (vk && g_key_down[vk] != 0);
    if (dik)
        g_dik_state[dik] = down ? 0x80 : 0;
    if (vk) {
        g_key_down[vk] = down ? 1 : 0;
        if (down && !was_down)
            g_key_pressed[vk] = 1;
    }
    u32 side = side_vk_from_scan(dik);
    if (side) {
        g_key_down[side] = down ? 1 : 0;
        if (down && !was_down) {
            g_key_pressed[side] = 1;
            mark_generic_modifier_pressed(side);
        }
        sync_generic_modifier(g_key_down, side);
    }
    mew4g_mutex_unlock(&g_input_lock);
    if (dik && was_down != down)
        user32_push_input_event(1, dik, down ? 0x80 : 0, (u32)time_get_tick_count64());
    u32 lp = 1u | ((u32)(dik & 0x7f) << 16);
    if (dik & 0x80)
        lp |= 1u << 24;
    if (!down)
        lp |= (1u << 30) | (1u << 31);
    post_message(hwnd, down ? WM_KEYDOWN : WM_KEYUP, vk, lp);
}

void MEW4GAPI mouse_event(u32 flags, i32 dx, i32 dy, u32 data, u32 extra) {
    (void)extra;
    if (flags & 0x19ffu) // movement, buttons, or wheel
        record_input_time(time_get_tick_count());
    u32 hwnd = input_target_window();
    if (!hwnd)
        return;
    Window* target = window_from_handle(hwnd);
    i32 origin_x = target ? client_x(target) : 0;
    i32 origin_y = target ? client_y(target) : 0;
    if (flags & 0x0001) { // MOUSEEVENTF_MOVE
        i32 cur_x = 0, cur_y = 0;
        if (flags & 0x8000) { // MOUSEEVENTF_ABSOLUTE
            // Win32 normalises absolute coords to 0..65535 over the virtual screen.
            i32 sw = ui_bridge_display_width();
            i32 sh = ui_bridge_display_height();
            if (sw <= 0) sw = 1;
            if (sh <= 0) sh = 1;
            cur_x = (i32)(((i64)(u32)dx * sw) / 65535);
            cur_y = (i32)(((i64)(u32)dy * sh) / 65535);
            cursor_set_pos(cur_x, cur_y);
        } else {
            mew4g_mutex_lock(&g_input_lock);
            g_cursor_x += dx;
            g_cursor_y += dy;
            cur_x = g_cursor_x;
            cur_y = g_cursor_y;
            g_mouse_dx += dx;
            g_mouse_dy += dy;
            mew4g_mutex_unlock(&g_input_lock);
            if (dx || dy)
                raw_emit_mouse_move(dx, dy);
            if (__atomic_load_n(&g_dinput_mouse, __ATOMIC_RELAXED)) {
                if (dx)
                    user32_push_input_event(2, 0, (u32)dx, (u32)time_get_tick_count64());
                if (dy)
                    user32_push_input_event(2, 4, (u32)dy, (u32)time_get_tick_count64());
            }
        }
        warp_cursor(cur_x, cur_y);
        i32 cx = cur_x - origin_x;
        i32 cy = cur_y - origin_y;
        post_message(hwnd, WM_MOUSEMOVE, mouse_message_keys(),
                     (u32)((cy << 16) | (cx & 0xffff)));
    }
    struct { u32 flag; u32 msg_down; u32 msg_up; u32 index; } buttons[] = {
        {0x0002, WM_LBUTTONDOWN, WM_LBUTTONUP, 0},
        {0x0008, WM_RBUTTONDOWN, WM_RBUTTONUP, 1},
        {0x0020, WM_MBUTTONDOWN, WM_MBUTTONUP, 2},
    };
    for (u32 i = 0; i < ARRAY_SIZE(buttons); i++) {
        u32 down_flag = buttons[i].flag;
        u32 up_flag = down_flag << 1;
        for (int step = 0; step < 2; step++) {
            bool down = (step == 0);
            if (!(flags & (down ? down_flag : up_flag)))
                continue;
            mew4g_mutex_lock(&g_input_lock);
            g_mouse_buttons[buttons[i].index] = down ? 0x80 : 0;
            if (down) {
                static const u8 mouse_vks_btn[5] = {1, 2, 4, 5, 6}; // L, R, M, X1, X2
                g_key_pressed[mouse_vks_btn[buttons[i].index]] = 1;
            }
            i32 cur_x = g_cursor_x, cur_y = g_cursor_y;
            mew4g_mutex_unlock(&g_input_lock);
            raw_emit_mouse_button(buttons[i].index == 0 ? (down ? 0x0001 : 0x0002)
                                  : buttons[i].index == 1 ? (down ? 0x0004 : 0x0008)
                                                          : (down ? 0x0010 : 0x0020));
            if (__atomic_load_n(&g_dinput_mouse, __ATOMIC_RELAXED))
                user32_push_input_event(2, 12 + buttons[i].index, down ? 0x80 : 0,
                                        (u32)time_get_tick_count64());
            post_message(hwnd, down ? buttons[i].msg_down : buttons[i].msg_up,
                         mouse_message_keys(),
                         (u32)(((cur_y - origin_y) << 16) |
                               ((cur_x - origin_x) & 0xffff)));
        }
    }
    if (flags & 0x0180) { // MOUSEEVENTF_XDOWN | MOUSEEVENTF_XUP
        // The side buttons are named in dwData: XBUTTON1 (1) or XBUTTON2 (2).
        // They used to fall through here, so a game that synthesised a
        // browser-style back/forward click saw nothing at all.
        u32 xbutton = data == 1 ? 0u : data == 2 ? 1u : 2u;
        if (xbutton < 2) {
            u32 idx = 3 + xbutton;
            for (int step = 0; step < 2; step++) {
                bool down = (step == 0);
                if (!(flags & (down ? 0x0080u : 0x0100u)))
                    continue;
                mew4g_mutex_lock(&g_input_lock);
                g_mouse_buttons[idx] = down ? 0x80 : 0;
                if (down) {
                    static const u8 mouse_vks[5] = {1, 2, 4, 5, 6}; // L, R, M, X1, X2
                    g_key_pressed[mouse_vks[idx]] = 1;
                }
                i32 cur_x = g_cursor_x, cur_y = g_cursor_y;
                mew4g_mutex_unlock(&g_input_lock);
                raw_emit_mouse_button(xbutton == 0 ? (down ? 0x0040 : 0x0080)
                                                   : (down ? 0x0100 : 0x0200));
                if (__atomic_load_n(&g_dinput_mouse, __ATOMIC_RELAXED))
                    user32_push_input_event(2, 12 + idx, down ? 0x80 : 0,
                                            (u32)time_get_tick_count64());
                post_message(hwnd, down ? WM_XBUTTONDOWN : WM_XBUTTONUP,
                             ((xbutton + 1) << 16) | mouse_message_keys(),
                             (u32)(((cur_y - origin_y) << 16) |
                                   ((cur_x - origin_x) & 0xffff)));
            }
        }
    }
    if (flags & 0x0800) { // MOUSEEVENTF_WHEEL
        i32 delta = (i32)data;
        if (delta) {
            // Synthetic wheel input has to reach the same three consumers as a
            // real wheel: Raw Input, DirectInput and window messages.
            raw_emit_mouse_wheel(delta, false);
            if (__atomic_load_n(&g_dinput_mouse, __ATOMIC_RELAXED)) {
                user32_push_input_event(2, 8, (u32)delta,
                                        (u32)time_get_tick_count64());
                mew4g_mutex_lock(&g_input_lock);
                g_mouse_wheel_pending += delta;
                mew4g_mutex_unlock(&g_input_lock);
            }
            // WM_MOUSEWHEEL carries screen coordinates.
            i32 cur_x = 0, cur_y = 0;
            cursor_get_pos(&cur_x, &cur_y);
            post_message(hwnd, WM_MOUSEWHEEL,
                         ((u32)delta << 16) | mouse_message_keys(),
                         (u32)(((u32)(i16)cur_y << 16) |
                               ((u32)cur_x & 0xffff)));
        }
    }
    if (flags & 0x1000) { // MOUSEEVENTF_HWHEEL
        i32 delta = (i32)data;
        if (delta) {
            raw_emit_mouse_wheel(delta, true);
            i32 cur_x = 0, cur_y = 0;
            cursor_get_pos(&cur_x, &cur_y);
            post_message(hwnd, WM_MOUSEHWHEEL,
                         ((u32)delta << 16) | mouse_message_keys(),
                         (u32)(((u32)(i16)cur_y << 16) |
                               ((u32)cur_x & 0xffff)));
        }
    }
}

u32 MEW4GAPI SendInput(u32 n_inputs, void* inputs, i32 cb_size) {
    if (cb_size != 28 || (n_inputs && !inputs))
        return 0;
    struct GuestInput {
        u32 type; // 0 mouse, 1 keyboard, 2 hardware
        u32 mi_dx;
        u32 mi_dy;
        u32 mi_data;
        u32 mi_flags;
        u32 mi_time;
        u32 mi_extra;
    };
    const GuestInput* arr = (const GuestInput*)inputs;
    for (u32 i = 0; i < n_inputs; i++) {
        u32 type = arr[i].type;
        if (type == 0) {
            mouse_event(arr[i].mi_flags, (i32)arr[i].mi_dx, (i32)arr[i].mi_dy,
                        arr[i].mi_data, arr[i].mi_extra);
            if ((arr[i].mi_flags & 0x19ffu) && arr[i].mi_time)
                record_input_time(arr[i].mi_time);
        } else if (type == 1) {
            u32 kd_flags = arr[i].mi_flags;
            u16 vk = (u16)(arr[i].mi_dx & 0xffffu);
            u16 sc = (u16)((arr[i].mi_dx >> 16) & 0xffffu);
            // Guest KEYBDINPUT layout: wVk, wScan, dwFlags, time, dwExtraInfo.
            // Our packed mirror above shifts fields by one u32, so re-read
            // them from the raw bytes to match the Windows layout.
            const u8* raw = (const u8*)&arr[i] + 4;
            u16 wvk = (u16)(raw[0] | (raw[1] << 8));
            u16 wscan = (u16)(raw[2] | (raw[3] << 8));
            u32 dwflags = (u32)raw[4] | ((u32)raw[5] << 8) |
                          ((u32)raw[6] << 16) | ((u32)raw[7] << 24);
            (void)vk; (void)sc; (void)kd_flags;
            if (dwflags & 0x0004u) { // KEYEVENTF_UNICODE
                record_input_time(arr[i].mi_data ? arr[i].mi_data : time_get_tick_count());
                u32 hwnd = input_target_window();
                if (!hwnd)
                    continue;
                bool up = (dwflags & 0x0002u) != 0;
                if (!up) {
                    raw_emit_key(wvk ? wvk : 0, wscan ? (u8)wscan : 0, true);
                    post_message(hwnd, WM_CHAR, wscan, 1);
                } else {
                    raw_emit_key(wvk ? wvk : 0, wscan ? (u8)wscan : 0, false);
                }
                continue;
            }
            u32 mapped = dwflags & ~(0x0008u); // KEYEVENTF_SCANCODE: vk==0
            if ((dwflags & 0x0008u) && wvk == 0)
                keybd_event(0, (u8)wscan, mapped, 0);
            else
                keybd_event((u8)wvk, (u8)wscan, mapped, 0);
            if (arr[i].mi_data)
                record_input_time(arr[i].mi_data);
        }
        // type 2 (hardware) has no input effect; counted as injected.
    }
    return n_inputs;
}

BOOL MEW4GAPI TrackMouseEvent(void* event) {
    if (!event)
        return FALSE_;
    // struct TRACKMOUSEEVENT { DWORD cbSize; DWORD dwFlags; HWND hwndTrack; DWORD dwHoverTime; }
    u32* e = (u32*)event;
    if (e[0] < 16)
        return FALSE_;
    if (e[1] & 0x00000002) // TME_LEAVE
        __atomic_store_n(&g_track_leave_hwnd, e[2], __ATOMIC_RELEASE);
    return TRUE_;
}

i32 MEW4GAPI GetMouseMovePointsEx(u32 size, const void* points, void* buffer,
                                  i32 count, u32 resolution) {
    (void)size; (void)points; (void)buffer; (void)count; (void)resolution;
    return -1;
}

void user32_release_pending_windows(void) {
    // Runs on the main thread after every pump: drop software windows whose
    // owning guest thread has exited (the startup splash).
    void* pending[ARRAY_SIZE(g_pending_sdl_windows)];
    u32 n = 0;
    mew4g_mutex_lock(&g_window_lock);
    n = g_pending_sdl_window_count;
    for (u32 i = 0; i < n; i++)
        pending[i] = g_pending_sdl_windows[i];
    g_pending_sdl_window_count = 0;
    Window* retired = g_retired_windows;
    g_retired_windows = nullptr;
    mew4g_mutex_unlock(&g_window_lock);
    for (u32 i = 0; i < n; i++)
        ui_bridge_destroy_window(pending[i]);
    while (retired) {
        Window* next = retired->retired_next;
        free(retired->backbuffer);
        free(retired->wnd_extra_bytes);
        free(retired);
        retired = next;
    }
}

void user32_release_orphaned_windows(void) {
    // Shutdown: release the software windows and the 3D windows kept alive
    // for device teardown.
    user32_release_pending_windows();
    void* pending[ARRAY_SIZE(g_orphaned_sdl_windows)];
    u32 n = 0;
    mew4g_mutex_lock(&g_window_lock);
    n = g_orphaned_sdl_count;
    for (u32 i = 0; i < n; i++)
        pending[i] = g_orphaned_sdl_windows[i];
    g_orphaned_sdl_count = 0;
    mew4g_mutex_unlock(&g_window_lock);
    for (u32 i = 0; i < n; i++)
        ui_bridge_destroy_window(pending[i]);
}

