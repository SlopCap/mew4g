#include "internal.h"

// ---------------------------------------------------------------------------
// Menus
// ---------------------------------------------------------------------------



MenuObj* menu_from_handle(u32 hmenu) {
    return (MenuObj*)handle_get(hmenu, HANDLE_MENU);
}

u32 menu_create(void) {
    MenuObj* m = (MenuObj*)calloc(1, sizeof(MenuObj));
    if (!m)
        return 0;
    u32 h = handle_alloc(HANDLE_MENU, m);
    if (!h) {
        free(m);
        return 0;
    }
    return h;
}

u32 MEW4GAPI CreateMenu(void) {
    return menu_create();
}

u32 MEW4GAPI CreatePopupMenu(void) {
    return menu_create();
}

static void menu_remove_at(MenuObj* m, u32 at) {
    if (at >= m->count)
        return;
    for (u32 i = at; i + 1 < m->count; i++)
        m->items[i] = m->items[i + 1];
    m->count--;
    memset(&m->items[m->count], 0, sizeof(MenuItemW));
}

BOOL MEW4GAPI DestroyMenu(u32 hmenu) {
    MenuObj* m = menu_from_handle(hmenu);
    if (!m)
        return FALSE_;
    for (u32 i = 0; i < m->count; i++) {
        if ((m->items[i].flags & 0x10) && m->items[i].submenu)
            DestroyMenu(m->items[i].submenu);
    }
    handle_close(hmenu, nullptr, nullptr);
    free(m);
    return TRUE_;
}

i32 menu_index(MenuObj* m, u32 item, u32 flags) {
    if (!m)
        return -1;
    if (flags & 0x400) // MF_BYPOSITION
        return item < m->count ? (i32)item : -1;
    for (u32 i = 0; i < m->count; i++)
        if (m->items[i].id == item)
            return (i32)i;
    return -1;
}

static void menu_item_from_text(MenuItemW* it, u32 flags, u32 id, const u16* text,
                                u32 submenu) {
    it->used = true;
    it->flags = flags;
    it->state = (u16)(flags & 0x3u); // MF_GRAYED/MF_DISABLED
    if (flags & 0x8) it->state |= 0x8; // MF_CHECKED
    if (flags & 0x80) it->state |= 0x80; // MF_HILITE
    it->type = 0;
    if (flags & 0x800) it->type = 0x800; // separator
    else if (flags & 0x4) it->type = 4;  // bitmap
    else if (flags & 0x100) it->type = 0x100; // owner-draw
    it->id = id;
    it->submenu = submenu;
    it->item_data = 0;
    it->text[0] = 0;
    if (text && (uptr)text > 0x10000)
        utf16_to_utf8(text, -1, it->text, sizeof(it->text));
}

BOOL MEW4GAPI AppendMenuW(u32 hmenu, u32 flags, u32 id, const u16* item) {
    MenuObj* m = menu_from_handle(hmenu);
    if (!m || m->count >= ARRAY_SIZE(m->items)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    u32 submenu = 0;
    const u16* text = item;
    if (flags & 0x10) // MF_POPUP: id is the submenu handle, item is its label
        submenu = id;
    menu_item_from_text(&m->items[m->count++], flags, id, text, submenu);
    return TRUE_;
}

BOOL MEW4GAPI AppendMenuA(u32 hmenu, u32 flags, u32 id, const char* item) {
    u16 text[256];
    text[0] = 0;
    if (item && (uptr)item > 0x10000)
        utf8_to_utf16(item, -1, text, ARRAY_SIZE(text));
    return AppendMenuW(hmenu, flags, id, item ? text : nullptr);
}

BOOL MEW4GAPI InsertMenuW(u32 hmenu, u32 pos, u32 flags, u32 id, const u16* item) {
    MenuObj* m = menu_from_handle(hmenu);
    if (!m || m->count >= ARRAY_SIZE(m->items))
        return FALSE_;
    u32 at = (flags & 0x400) ? pos : m->count;
    if (at > m->count)
        at = m->count;
    for (u32 i = m->count; i > at; i--)
        m->items[i] = m->items[i - 1];
    u32 submenu = 0;
    const u16* text = item;
    if (flags & 0x10)
        submenu = id;
    menu_item_from_text(&m->items[at], flags, id, text, submenu);
    m->count++;
    return TRUE_;
}

bool menu_info_has_string_(u32 mask, u32 type) {
    if (mask & 0x40u) // MIIM_STRING
        return true;
    if ((mask & 0x10u) && !(type & (0x0004u | 0x0100u | 0x0800u))) // MIIM_TYPE + MFT_STRING
        return true;
    return false;
}

BOOL MEW4GAPI InsertMenuItemW(u32 hmenu, u32 item, BOOL by_position, const void* info) {
    MenuObj* m = menu_from_handle(hmenu);
    if (!m || !info || m->count >= ARRAY_SIZE(m->items))
        return FALSE_;
    const u8* p = (const u8*)info;
    u32 mask = *(const u32*)(p + 4);
    u32 type = *(const u32*)(p + 8);
    u32 state = *(const u32*)(p + 12);
    u32 id = *(const u32*)(p + 16);
    u32 submenu = *(const u32*)(p + 20);
    u32 checked = *(const u32*)(p + 24);
    u32 unchecked = *(const u32*)(p + 28);
    u32 data = *(const u32*)(p + 32);
    u32 text_ptr = *(const u32*)(p + 36);
    u32 at = by_position ? item : m->count;
    if (at > m->count)
        at = m->count;
    for (u32 i = m->count; i > at; i--)
        m->items[i] = m->items[i - 1];
    MenuItemW* it = &m->items[at];
    memset(it, 0, sizeof(*it));
    it->used = true;
    it->flags = type | ((state & 0x3) ? 0x3 : 0) | ((state & 0x8) ? 0x8 : 0) |
                ((state & 0x80) ? 0x80 : 0) | (submenu ? 0x10u : 0u);
    it->type = (u16)(type & 0xffff);
    it->state = (u16)state;
    it->id = id;
    it->submenu = submenu;
    it->checked_bitmap = checked;
    it->unchecked_bitmap = unchecked;
    it->item_data = data;
    if (menu_info_has_string_(mask, type) && text_ptr > 0xFFFFu)
        utf16_to_utf8((const u16*)(uptr)text_ptr, -1, it->text, sizeof(it->text));
    m->count++;
    return TRUE_;
}

BOOL MEW4GAPI InsertMenuItemA(u32 hmenu, u32 item, BOOL by_position, const void* info) {
    if (!info)
        return FALSE_;
    const u8* p = (const u8*)info;
    // MENUITEMINFOA has the same layout as the W form; only dwTypeData
    // points at an ANSI string and cch counts bytes.
    u32 w[11];
    memcpy(w, p, sizeof(w));
    u32 mask = *(const u32*)(p + 4);
    u32 type = *(const u32*)(p + 8);
    u16 text[256];
    text[0] = 0;
    if (menu_info_has_string_(mask, type)) {
        u32 text_ptr = *(const u32*)(p + 36);
        if (text_ptr > 0xFFFFu) {
            utf8_to_utf16((const char*)(uptr)text_ptr, -1, text, ARRAY_SIZE(text));
            w[9] = (u32)(uptr)text;
        }
    }
    return InsertMenuItemW(hmenu, item, by_position, w);
}

BOOL MEW4GAPI SetMenuItemInfoW(u32 hmenu, u32 item, BOOL by_position, const void* info) {
    MenuObj* m = menu_from_handle(hmenu);
    i32 at = menu_index(m, item, by_position ? 0x400 : 0);
    if (at < 0 || !info)
        return FALSE_;
    const u8* p = (const u8*)info;
    u32 mask = *(const u32*)(p + 4);
    u32 type = *(const u32*)(p + 8);
    MenuItemW* it = &m->items[at];
    if (mask & 1) it->state = *(const u16*)(p + 12);
    if (mask & 0x10) it->type = *(const u16*)(p + 8);
    if (mask & 2) it->id = *(const u32*)(p + 16);
    if (mask & 4) it->submenu = *(const u32*)(p + 20);
    if (mask & 8) {
        it->checked_bitmap = *(const u32*)(p + 24);
        it->unchecked_bitmap = *(const u32*)(p + 28);
    }
    if (mask & 0x20) it->item_data = *(const u32*)(p + 32);
    if (menu_info_has_string_(mask, type)) {
        u32 text_ptr = *(const u32*)(p + 36);
        it->text[0] = 0;
        if (text_ptr > 0xFFFFu)
            utf16_to_utf8((const u16*)(uptr)text_ptr, -1, it->text, sizeof(it->text));
    }
    return TRUE_;
}

BOOL MEW4GAPI GetMenuItemInfoW(u32 hmenu, u32 item, BOOL by_position, void* info) {
    MenuObj* m = menu_from_handle(hmenu);
    i32 at = menu_index(m, item, by_position ? 0x400 : 0);
    if (at < 0 || !info)
        return FALSE_;
    u8* p = (u8*)info;
    u32 mask = *(const u32*)(p + 4);
    MenuItemW* it = &m->items[at];
    if (mask & 1) *(u32*)(p + 12) = it->state;
    if (mask & 0x10) *(u32*)(p + 8) = it->type;
    if (mask & 2) *(u32*)(p + 16) = it->id;
    if (mask & 4) *(u32*)(p + 20) = it->submenu;
    if (mask & 8) {
        *(u32*)(p + 24) = it->checked_bitmap;
        *(u32*)(p + 28) = it->unchecked_bitmap;
    }
    if (mask & 0x20) *(u32*)(p + 32) = it->item_data;
    if (mask & 0x40) {
        u32 text_ptr = *(const u32*)(p + 36);
        u32 cap = *(const u32*)(p + 40);
        i32 need = utf8_to_utf16(it->text, -1, nullptr, 0);
        if (need < 0)
            need = 0;
        if (text_ptr > 0x10000 && cap) {
            u32 copied = (u32)need < cap - 1 ? (u32)need : cap - 1;
            u16* out = (u16*)(uptr)text_ptr;
            utf8_to_utf16(it->text, -1, out, (i32)cap);
            out[copied] = 0;
            *(u32*)(p + 40) = copied;
        } else {
            // When dwTypeData is NULL, report required character count.
            *(u32*)(p + 40) = (u32)need;
        }
    }
    return TRUE_;
}

BOOL MEW4GAPI ModifyMenuW(u32 hmenu, u32 pos, u32 flags, u32 id, const u16* item) {
    MenuObj* m = menu_from_handle(hmenu);
    i32 at = menu_index(m, pos, flags & 0x400);
    if (at < 0)
        return FALSE_;
    u32 submenu = 0;
    const u16* text = item;
    if (flags & 0x10)
        submenu = id;
    menu_item_from_text(&m->items[at], flags, id, text, submenu);
    return TRUE_;
}

BOOL MEW4GAPI RemoveMenu(u32 hmenu, u32 item, u32 flags) {
    MenuObj* m = menu_from_handle(hmenu);
    i32 at = menu_index(m, item, flags & 0x400);
    if (at < 0)
        return FALSE_;
    menu_remove_at(m, (u32)at);
    return TRUE_;
}

BOOL MEW4GAPI DeleteMenu(u32 hmenu, u32 item, u32 flags) {
    MenuObj* m = menu_from_handle(hmenu);
    i32 at = menu_index(m, item, flags & 0x400);
    if (at < 0)
        return FALSE_;
    if ((m->items[at].flags & 0x10) && m->items[at].submenu)
        DestroyMenu(m->items[at].submenu);
    menu_remove_at(m, (u32)at);
    return TRUE_;
}

i32 MEW4GAPI GetMenuItemCount(u32 hmenu) {
    MenuObj* m = menu_from_handle(hmenu);
    return m ? (i32)m->count : -1;
}

u32 MEW4GAPI GetMenuItemID(u32 hmenu, i32 pos) {
    MenuObj* m = menu_from_handle(hmenu);
    if (!m || pos < 0 || (u32)pos >= m->count)
        return 0xffffffffu;
    if (m->items[pos].flags & 0x10)
        return 0xffffffffu;
    return m->items[pos].id;
}

BOOL MEW4GAPI GetMenuState(u32 hmenu, u32 id, u32 flags) {
    MenuObj* m = menu_from_handle(hmenu);
    i32 at = menu_index(m, id, flags & 0x400);
    if (at < 0)
        return 0xffffffffu;
    MenuItemW* it = &m->items[at];
    u32 r = it->type | (it->state & 0xff);
    if (!(it->state & 0x3)) r |= 0x0; // enabled
    if (it->flags & 0x10) r |= 0x10;
    return r;
}

u32 MEW4GAPI GetSubMenu(u32 hmenu, i32 pos) {
    MenuObj* m = menu_from_handle(hmenu);
    if (!m || pos < 0 || (u32)pos >= m->count)
        return 0;
    return m->items[pos].submenu;
}

i32 MEW4GAPI GetMenuStringW(u32 hmenu, u32 id, u16* buf, i32 cap, u32 flags) {
    MenuObj* m = menu_from_handle(hmenu);
    i32 at = menu_index(m, id, flags & 0x400);
    if (at < 0)
        return 0;
    if (!buf || cap <= 0)
        return (i32)strlen(m->items[at].text);
    i32 n = utf8_to_utf16(m->items[at].text, -1, buf, cap);
    return n < cap ? n : cap - 1;
}

u32 MEW4GAPI CheckMenuItem(u32 hmenu, u32 id, u32 check) {
    MenuObj* m = menu_from_handle(hmenu);
    i32 at = menu_index(m, id, check & 0x400);
    if (at < 0)
        return 0xffffffffu;
    u32 old = m->items[at].state;
    if (check & 0x8)
        m->items[at].state |= 0x8;
    else
        m->items[at].state &= (u16)~0x8u;
    return old;
}

BOOL MEW4GAPI CheckMenuRadioItem(u32 hmenu, u32 first, u32 last, u32 check,
                                 u32 flags) {
    MenuObj* m = menu_from_handle(hmenu);
    if (!m)
        return FALSE_;
    for (u32 i = 0; i < m->count; i++) {
        MenuItemW* it = &m->items[i];
        if (it->id >= first && it->id <= last) {
            if (it->id == check) {
                it->state |= 0x8;
                it->type |= 0x200;
            } else {
                it->state &= (u16)~0x8u;
            }
        }
    }
    (void)flags;
    return TRUE_;
}

BOOL MEW4GAPI SetMenuItemBitmaps(u32 hmenu, u32 id, u32 flags, u32 checked,
                                  u32 unchecked) {
    MenuObj* m = menu_from_handle(hmenu);
    i32 at = menu_index(m, id, flags & 0x400);
    if (at < 0)
        return FALSE_;
    m->items[at].checked_bitmap = checked;
    m->items[at].unchecked_bitmap = unchecked;
    return TRUE_;
}

i32 MEW4GAPI GetMenuCheckMarkDimensions(void) {
    return (13 << 16) | 13;
}

u32 MEW4GAPI GetLastActivePopup(u32 hwnd) {
    return hwnd;
}

BOOL MEW4GAPI SetMenu(u32 hwnd, u32 hmenu) {
    Window* w = window_from_handle(hwnd);
    if (!w)
        return FALSE_;
    w->menu = hmenu;
    return TRUE_;
}

u32 MEW4GAPI TrackPopupMenu(u32 hmenu, u32 flags, i32 x, i32 y, i32 reserved,
                             u32 hwnd, const RECT* rect) {
    (void)hmenu; (void)flags; (void)x; (void)y; (void)reserved; (void)hwnd; (void)rect;
    // No native popup is rendered; TPM_RETURNCMD would return the chosen id.
    return 0;
}

BOOL MEW4GAPI DefMDIChildProcW(u32 hwnd, u32 msg, u32 wp, u32 lp);

BOOL MEW4GAPI DefFrameProcW(u32 hwnd, u32 mdi, u32 msg, u32 wp, u32 lp) {
    (void)hwnd;
    return DefMDIChildProcW(hwnd, msg, wp, lp) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI DefMDIChildProcW(u32 hwnd, u32 msg, u32 wp, u32 lp) {
    return (BOOL)DefWindowProcW(hwnd, msg, wp, lp);
}

