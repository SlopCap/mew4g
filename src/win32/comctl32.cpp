#include "win32/comctl32.h"
#include "win32/win32.h"
#include "core/handles.h"
#include "core/log.h"
#include "module/module.h"
#include "win32/user32.h"

extern "C" u32 MEW4GAPI CreateCompatibleDC(u32 hdc);
extern "C" BOOL MEW4GAPI DeleteDC(u32 hdc);
extern "C" u32 MEW4GAPI SelectObject(u32 hdc, u32 obj);
extern "C" BOOL MEW4GAPI BitBlt(u32 hdcDest, i32 x, i32 y, i32 w, i32 h, u32 hdcSrc,
                              i32 sx, i32 sy, u32 rop);
extern "C" BOOL MEW4GAPI StretchBlt(u32 hdcDest, i32 x, i32 y, i32 w, i32 h, u32 hdcSrc,
                                 i32 sx, i32 sy, i32 sw, i32 sh, u32 rop);
extern "C" BOOL MEW4GAPI DeleteObject(u32 obj);
// Defined with C++ linkage in gdi.cpp/user32.cpp.
u32 MEW4GAPI GetObjectType(u32 obj);
u32 MEW4GAPI gdi_bitmap_clone(u32 hbm);
BOOL MEW4GAPI GetIconInfo(u32 hicon, void* info);
// Defined in user32.cpp with C++ linkage, so this forward declaration must
// match it rather than use C linkage.
BOOL MEW4GAPI TrackMouseEvent(void* event);

#include <strings.h>
#include "core/strings.h"

struct ImageListObj {
    i32 cx;
    i32 cy;
    u32 flags;
    u32 bk_color;
    u32 count;
    u32 cap;
    u32* images;
    u32* masks;
    // 1 when the slot holds a bitmap this list cloned and must destroy.
    // Windows image lists own their images: the caller may delete the source
    // bitmap or icon as soon as ImageList_Add/ReplaceIcon returns.
    u8* owned;
};

// ICONINFO has the same 20-byte layout on 32-bit Windows.
struct ICONINFO_ {
    u32 f_icon;
    u32 hot_x;
    u32 hot_y;
    u32 mask;
    u32 color;
};

struct INITCOMMONCONTROLSEX {
    u32 dwSize;
    u32 dwICC;
};

struct DLLVERSIONINFO {
    u32 cbSize;
    u32 dwMajorVersion;
    u32 dwMinorVersion;
    u32 dwBuildNumber;
    u32 dwPlatformID;
};

static ImageListObj* imagelist_from(u32 h) {
    return (ImageListObj*)handle_get(h, HANDLE_OTHER);
}

static bool ensure_cap(ImageListObj* il, u32 need) {
    if (need <= il->cap)
        return true;
    u32 ncap = il->cap ? il->cap : 8;
    while (ncap < need)
        ncap *= 2;
    u32* ni = (u32*)realloc(il->images, (usize)ncap * 4);
    if (!ni)
        return false;
    il->images = ni;
    u32* nm = (u32*)realloc(il->masks, (usize)ncap * 4);
    if (!nm)
        return false;
    il->masks = nm;
    u8* no = (u8*)realloc(il->owned, (usize)ncap);
    if (!no)
        return false;
    il->owned = no;
    for (u32 i = il->cap; i < ncap; i++)
        il->images[i] = il->masks[i] = il->owned[i] = 0;
    il->cap = ncap;
    return true;
}

// Return an owned bitmap for an image passed to the list. Bitmaps are copied
// directly; icons and cursors are converted through their colour bitmap.
static u32 imagelist_copy_image(u32 image) {
    if (!image)
        return 0;
    if (GetObjectType(image) == 7) // OBJ_BITMAP
        return gdi_bitmap_clone(image);
    ICONINFO_ info = {};
    if (!GetIconInfo(image, &info))
        return 0;
    // GetIconInfo returns newly allocated bitmaps owned by the caller; keep
    // the one we need and delete the other so neither leaks.
    if (info.color) {
        if (info.mask)
            DeleteObject(info.mask);
        return info.color;
    }
    // A monochrome icon keeps its image in the AND mask.
    return info.mask;
}

static void imagelist_drop_image(ImageListObj* il, u32 slot) {
    if (slot < il->cap && il->owned[slot] && il->images[slot])
        DeleteObject(il->images[slot]);
    if (slot < il->cap)
        il->owned[slot] = 0;
}

extern "C" u32 MEW4GAPI CreateWindowExA(u32, const char*, const char*, u32, i32, i32, i32,
                                      i32, u32, u32, u32, void*);
extern "C" u32 MEW4GAPI DefWindowProcA(u32, u32, u32, u32);
extern "C" u32 MEW4GAPI DefWindowProcW(u32, u32, u32, u32);

static void register_comctl_classes(void) {
    static bool done = false;
    if (done)
        return;
    done = true;
    u32 proc = (u32)(uptr)&DefWindowProcA;
    const char* classes[] = {
        "msctls_statusbar32", "msctls_progress32", "msctls_trackbar32",
        "msctls_updown32", "msctls_hotkey32", "SysListView32", "SysTreeView32",
        "SysTabControl32", "ToolbarWindow32", "ReBarWindow32", "SysHeader32",
        "SysAnimate32", "SysMonthCal32", "SysDateTimePick32",
    };
    for (u32 i = 0; i < ARRAY_SIZE(classes); i++)
        user32_register_internal_class(classes[i], proc);
}

extern "C" {

void MEW4GAPI InitCommonControls(void) {
    register_comctl_classes();
}

BOOL MEW4GAPI InitCommonControlsEx(const INITCOMMONCONTROLSEX* icc) {
    (void)icc;
    register_comctl_classes();
    return TRUE_;
}

u32 MEW4GAPI ImageList_Create(i32 cx, i32 cy, u32 flags, i32 initial, i32 grow) {
    (void)grow;
    ImageListObj* il = (ImageListObj*)calloc(1, sizeof(ImageListObj));
    if (!il)
        return 0;
    il->cx = cx;
    il->cy = cy;
    il->flags = flags;
    il->bk_color = 0xffffffffu; // CLR_NONE
    il->cap = initial > 0 ? (u32)initial : 8;
    il->images = (u32*)calloc(il->cap, 4);
    il->masks = (u32*)calloc(il->cap, 4);
    il->owned = (u8*)calloc(il->cap, 1);
    if (!il->images || !il->masks || !il->owned) {
        free(il->images);
        free(il->masks);
        free(il->owned);
        free(il);
        return 0;
    }
    u32 h = handle_alloc(HANDLE_OTHER, il);
    if (!h) {
        free(il->images);
        free(il->masks);
        free(il->owned);
        free(il);
    }
    return h;
}

BOOL MEW4GAPI ImageList_Destroy(u32 himl) {
    ImageListObj* il = imagelist_from(himl);
    if (!il)
        return FALSE_;
    handle_close(himl, nullptr, nullptr);
    for (u32 i = 0; i < il->count; i++)
        imagelist_drop_image(il, i);
    free(il->images);
    free(il->masks);
    free(il->owned);
    free(il);
    return TRUE_;
}

i32 MEW4GAPI ImageList_Add(u32 himl, u32 image, u32 mask) {
    ImageListObj* il = imagelist_from(himl);
    if (!il)
        return -1;
    if (!ensure_cap(il, il->count + 1))
        return -1;
    u32 copy = imagelist_copy_image(image);
    il->images[il->count] = copy ? copy : image;
    il->masks[il->count] = mask;
    il->owned[il->count] = copy ? 1 : 0;
    return (i32)il->count++;
}

i32 MEW4GAPI ImageList_AddMasked(u32 himl, u32 image, u32 mask_color) {
    (void)mask_color;
    return ImageList_Add(himl, image, 0);
}

i32 MEW4GAPI ImageList_Replace(u32 himl, i32 index, u32 image, u32 mask) {
    ImageListObj* il = imagelist_from(himl);
    if (!il || index < 0 || (u32)index >= il->count)
        return FALSE_;
    u32 copy = imagelist_copy_image(image);
    imagelist_drop_image(il, (u32)index);
    il->images[index] = copy ? copy : image;
    il->masks[index] = mask;
    il->owned[index] = copy ? 1 : 0;
    return TRUE_;
}

i32 MEW4GAPI ImageList_ReplaceIcon(u32 himl, i32 index, u32 icon) {
    ImageListObj* il = imagelist_from(himl);
    if (!il)
        return -1;
    u32 copy = imagelist_copy_image(icon);
    if (index < 0) {
        if (!ensure_cap(il, il->count + 1)) {
            if (copy)
                DeleteObject(copy);
            return -1;
        }
        il->images[il->count] = copy ? copy : icon;
        il->masks[il->count] = 0;
        il->owned[il->count] = copy ? 1 : 0;
        return (i32)il->count++;
    }
    if ((u32)index >= il->count) {
        if (copy)
            DeleteObject(copy);
        return -1;
    }
    imagelist_drop_image(il, (u32)index);
    il->images[index] = copy ? copy : icon;
    il->owned[index] = copy ? 1 : 0;
    return index;
}

BOOL MEW4GAPI ImageList_Remove(u32 himl, i32 index) {
    ImageListObj* il = imagelist_from(himl);
    if (!il)
        return FALSE_;
    if (index < 0) {
        for (u32 i = 0; i < il->count; i++)
            imagelist_drop_image(il, i);
        il->count = 0;
        return TRUE_;
    }
    if ((u32)index >= il->count)
        return FALSE_;
    imagelist_drop_image(il, (u32)index);
    for (u32 i = (u32)index; i + 1 < il->count; i++) {
        il->images[i] = il->images[i + 1];
        il->masks[i] = il->masks[i + 1];
        il->owned[i] = il->owned[i + 1];
    }
    il->count--;
    il->owned[il->count] = 0;
    return TRUE_;
}

u32 MEW4GAPI ImageList_GetImageCount(u32 himl) {
    ImageListObj* il = imagelist_from(himl);
    return il ? il->count : 0;
}

BOOL MEW4GAPI ImageList_GetIconSize(u32 himl, i32* cx, i32* cy) {
    ImageListObj* il = imagelist_from(himl);
    if (!il)
        return FALSE_;
    if (cx)
        *cx = il->cx;
    if (cy)
        *cy = il->cy;
    return TRUE_;
}

BOOL MEW4GAPI ImageList_SetIconSize(u32 himl, i32 cx, i32 cy) {
    ImageListObj* il = imagelist_from(himl);
    if (!il)
        return FALSE_;
    // Windows removes every image from the list when its dimensions change.
    for (u32 i = 0; i < il->count; i++)
        imagelist_drop_image(il, i);
    il->count = 0;
    il->cx = cx;
    il->cy = cy;
    return TRUE_;
}

u32 MEW4GAPI ImageList_GetBkColor(u32 himl) {
    ImageListObj* il = imagelist_from(himl);
    return il ? il->bk_color : 0xffffffffu;
}

u32 MEW4GAPI ImageList_SetBkColor(u32 himl, u32 color) {
    ImageListObj* il = imagelist_from(himl);
    if (!il)
        return 0xffffffffu;
    u32 old = il->bk_color;
    il->bk_color = color;
    return old;
}

static bool draw_image(u32 himl, i32 index, u32 hdc, i32 x, i32 y, i32 dx, i32 dy) {
    ImageListObj* il = imagelist_from(himl);
    if (!il || index < 0 || (u32)index >= il->count || !il->images[index])
        return false;
    u32 mem = CreateCompatibleDC(hdc);
    if (!mem)
        return false;
    u32 old = SelectObject(mem, il->images[index]);
    bool ok;
    if (dx > 0 && dy > 0)
        ok = StretchBlt(hdc, x, y, dx, dy, mem, 0, 0, il->cx, il->cy, 0x00CC0020);
    else
        ok = BitBlt(hdc, x, y, il->cx, il->cy, mem, 0, 0, 0x00CC0020);
    SelectObject(mem, old);
    DeleteDC(mem);
    return ok;
}

BOOL MEW4GAPI ImageList_Draw(u32 himl, i32 index, u32 hdc, i32 x, i32 y, u32 style) {
    (void)style;
    return draw_image(himl, index, hdc, x, y, 0, 0) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI ImageList_DrawEx(u32 himl, i32 index, u32 hdc, i32 x, i32 y, i32 dx, i32 dy,
                             u32 bg, u32 fg, u32 style) {
    (void)bg;
    (void)fg;
    (void)style;
    return draw_image(himl, index, hdc, x, y, dx, dy) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI ImageList_GetImageInfo(u32 himl, i32 index, void* info) {
    (void)himl;
    (void)index;
    (void)info;
    return FALSE_;
}

u32 MEW4GAPI ImageList_GetIcon(u32 himl, i32 index, u32 flags) {
    (void)himl;
    (void)index;
    (void)flags;
    return 0;
}

BOOL MEW4GAPI ImageList_BeginDrag(u32 himl, i32 index, i32 x, i32 y) {
    (void)himl;
    (void)index;
    (void)x;
    (void)y;
    return FALSE_;
}

BOOL MEW4GAPI ImageList_DragMove(i32 x, i32 y) {
    (void)x;
    (void)y;
    return FALSE_;
}

void MEW4GAPI ImageList_EndDrag(void) {
}

BOOL MEW4GAPI ImageList_DragEnter(u32 hwnd, i32 x, i32 y) {
    (void)hwnd;
    (void)x;
    (void)y;
    return FALSE_;
}

BOOL MEW4GAPI ImageList_DragLeave(u32 hwnd) {
    (void)hwnd;
    return FALSE_;
}

BOOL MEW4GAPI ImageList_DragShowNolock(BOOL show) {
    (void)show;
    return FALSE_;
}

BOOL MEW4GAPI ImageList_SetDragCursorImage(u32 himl, i32 index, i32 x, i32 y) {
    (void)himl;
    (void)index;
    (void)x;
    (void)y;
    return FALSE_;
}

u32 MEW4GAPI ImageList_GetDragImage(POINT* pt, POINT* hotspot) {
    if (pt) {
        pt->x = pt->y = 0;
    }
    if (hotspot) {
        hotspot->x = hotspot->y = 0;
    }
    return 0;
}

BOOL MEW4GAPI ImageList_Write(u32 himl, void* stream) {
    (void)himl;
    (void)stream;
    return FALSE_;
}

u32 MEW4GAPI ImageList_Read(void* stream) {
    (void)stream;
    return 0;
}

u32 MEW4GAPI CreateStatusWindowA(i32 style, const char* text, u32 parent, u32 id) {
    register_comctl_classes();
    return CreateWindowExA(0, "msctls_statusbar32", text ? text : "",
                           WS_CHILD | WS_VISIBLE | (u32)style, 0, 0, 0, 0, parent, id, 0,
                           0);
}

u32 MEW4GAPI CreateStatusWindowW(i32 style, const u16* text, u32 parent, u32 id) {
    char tmp[512];
    utf16_to_utf8(text, -1, tmp, sizeof(tmp));
    return CreateStatusWindowA(style, tmp, parent, id);
}

u32 MEW4GAPI CreateUpDownControl(u32 style, i32 x, i32 y, i32 cx, i32 cy, u32 parent,
                               u32 id, u32 inst, u32 buddy, i32 max, i32 min, i32 pos) {
    (void)buddy; (void)max; (void)min; (void)pos;
    register_comctl_classes();
    return CreateWindowExA(0, "msctls_updown32", "", WS_CHILD | WS_VISIBLE | style, x, y,
                           cx, cy, parent, id, inst, 0);
}

i32 MEW4GAPI DllGetVersion(DLLVERSIONINFO* info) {
    if (!info)
        return (i32)0x80070057u; // E_INVALIDARG
    info->dwMajorVersion = 6;
    info->dwMinorVersion = 0;
    info->dwBuildNumber = 0;
    info->dwPlatformID = 2;
    return 0;
}

BOOL MEW4GAPI InitializeFlatSB(u32 hwnd) {
    (void)hwnd;
    return TRUE_;
}

void MEW4GAPI UninitializeFlatSB(u32 hwnd) {
    (void)hwnd;
}

BOOL MEW4GAPI FlatSB_GetScrollProp(u32 hwnd, i32 prop, i32* value) {
    (void)hwnd;
    (void)prop;
    if (value)
        *value = 0;
    return FALSE_;
}

BOOL MEW4GAPI FlatSB_SetScrollProp(u32 hwnd, i32 prop, i32 value, BOOL redraw) {
    (void)hwnd;
    (void)prop;
    (void)value;
    (void)redraw;
    return FALSE_;
}

BOOL MEW4GAPI FlatSB_EnableScrollBar(u32 hwnd, i32 flags, u32 arrows) {
    (void)hwnd;
    (void)flags;
    (void)arrows;
    return FALSE_;
}

BOOL MEW4GAPI FlatSB_ShowScrollBar(u32 hwnd, i32 bar, BOOL show) {
    (void)hwnd;
    (void)bar;
    (void)show;
    return FALSE_;
}

BOOL MEW4GAPI FlatSB_GetScrollRange(u32 hwnd, i32 bar, i32* min, i32* max) {
    (void)hwnd;
    (void)bar;
    if (min) *min = 0;
    if (max) *max = 0;
    return FALSE_;
}

BOOL MEW4GAPI FlatSB_GetScrollInfo(u32 hwnd, i32 bar, void* info) {
    (void)hwnd;
    (void)bar;
    (void)info;
    return FALSE_;
}

i32 MEW4GAPI FlatSB_GetScrollPos(u32 hwnd, i32 bar) {
    (void)hwnd;
    (void)bar;
    return 0;
}

i32 MEW4GAPI FlatSB_SetScrollPos(u32 hwnd, i32 bar, i32 pos, BOOL redraw) {
    (void)hwnd;
    (void)bar;
    (void)pos;
    (void)redraw;
    return 0;
}

i32 MEW4GAPI FlatSB_SetScrollInfo(u32 hwnd, i32 bar, void* info, BOOL redraw) {
    (void)hwnd;
    (void)bar;
    (void)info;
    (void)redraw;
    return 0;
}

i32 MEW4GAPI FlatSB_SetScrollRange(u32 hwnd, i32 bar, i32 min, i32 max, BOOL redraw) {
    (void)hwnd;
    (void)bar;
    (void)min;
    (void)max;
    (void)redraw;
    return 0;
}

i32 MEW4GAPI TaskDialogIndirect(const void* config, i32* button, i32* radio, BOOL* verified) {
    (void)config;
    if (button) *button = 0;
    if (radio) *radio = 0;
    if (verified) *verified = FALSE_;
    return (i32)0x80004005u; // E_FAIL
}

BOOL MEW4GAPI SetWindowSubclass(u32 hwnd, u32 proc, u32 id, u32 ref) {
    (void)hwnd; (void)proc; (void)id; (void)ref;
    return FALSE_;
}

BOOL MEW4GAPI GetWindowSubclass(u32 hwnd, u32 proc, u32 id, u32* ref) {
    (void)hwnd; (void)proc; (void)id;
    if (ref) *ref = 0;
    return FALSE_;
}

BOOL MEW4GAPI RemoveWindowSubclass(u32 hwnd, u32 proc, u32 id) {
    (void)hwnd; (void)proc; (void)id;
    return FALSE_;
}

BOOL MEW4GAPI _TrackMouseEvent(void* event) {
    // comctl32 merely forwards to user32; the runtime implements it there.
    return TrackMouseEvent(event);
}

u32 MEW4GAPI DefSubclassProc(u32 hwnd, u32 msg, u32 wp, u32 lp) {
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // extern "C"

static const ModuleExport g_comctl_exports[] = {
    {"InitCommonControls", 0, (void*)(uptr)&InitCommonControls, nullptr},
    {"InitCommonControlsEx", 0, (void*)(uptr)&InitCommonControlsEx, nullptr},
    {"_TrackMouseEvent", 0, (void*)(uptr)&_TrackMouseEvent, nullptr},
    {"ImageList_Create", 0, (void*)(uptr)&ImageList_Create, nullptr},
    {"ImageList_Destroy", 0, (void*)(uptr)&ImageList_Destroy, nullptr},
    {"ImageList_Add", 0, (void*)(uptr)&ImageList_Add, nullptr},
    {"ImageList_AddMasked", 0, (void*)(uptr)&ImageList_AddMasked, nullptr},
    {"ImageList_Replace", 0, (void*)(uptr)&ImageList_Replace, nullptr},
    {"ImageList_ReplaceIcon", 0, (void*)(uptr)&ImageList_ReplaceIcon, nullptr},
    {"ImageList_Remove", 0, (void*)(uptr)&ImageList_Remove, nullptr},
    {"ImageList_GetImageCount", 0, (void*)(uptr)&ImageList_GetImageCount, nullptr},
    {"ImageList_GetIconSize", 0, (void*)(uptr)&ImageList_GetIconSize, nullptr},
    {"ImageList_SetIconSize", 0, (void*)(uptr)&ImageList_SetIconSize, nullptr},
    {"ImageList_GetBkColor", 0, (void*)(uptr)&ImageList_GetBkColor, nullptr},
    {"ImageList_SetBkColor", 0, (void*)(uptr)&ImageList_SetBkColor, nullptr},
    {"ImageList_Draw", 0, (void*)(uptr)&ImageList_Draw, nullptr},
    {"ImageList_DrawEx", 0, (void*)(uptr)&ImageList_DrawEx, nullptr},
    {"ImageList_GetImageInfo", 0, (void*)(uptr)&ImageList_GetImageInfo, nullptr},
    {"ImageList_GetIcon", 0, (void*)(uptr)&ImageList_GetIcon, nullptr},
    {"ImageList_BeginDrag", 0, (void*)(uptr)&ImageList_BeginDrag, nullptr},
    {"ImageList_DragMove", 0, (void*)(uptr)&ImageList_DragMove, nullptr},
    {"ImageList_EndDrag", 0, (void*)(uptr)&ImageList_EndDrag, nullptr},
    {"ImageList_DragEnter", 0, (void*)(uptr)&ImageList_DragEnter, nullptr},
    {"ImageList_DragLeave", 0, (void*)(uptr)&ImageList_DragLeave, nullptr},
    {"ImageList_DragShowNolock", 0, (void*)(uptr)&ImageList_DragShowNolock, nullptr},
    {"ImageList_SetDragCursorImage", 0, (void*)(uptr)&ImageList_SetDragCursorImage, nullptr},
    {"ImageList_GetDragImage", 0, (void*)(uptr)&ImageList_GetDragImage, nullptr},
    {"ImageList_Write", 0, (void*)(uptr)&ImageList_Write, nullptr},
    {"ImageList_Read", 0, (void*)(uptr)&ImageList_Read, nullptr},
    {"CreateStatusWindowA", 0, (void*)(uptr)&CreateStatusWindowA, nullptr},
    {"CreateStatusWindowW", 0, (void*)(uptr)&CreateStatusWindowW, nullptr},
    {"CreateUpDownControl", 0, (void*)(uptr)&CreateUpDownControl, nullptr},
    {"DllGetVersion", 0, (void*)(uptr)&DllGetVersion, nullptr},
    {"InitializeFlatSB", 0, (void*)(uptr)&InitializeFlatSB, nullptr},
    {"UninitializeFlatSB", 0, (void*)(uptr)&UninitializeFlatSB, nullptr},
    {"FlatSB_GetScrollProp", 0, (void*)(uptr)&FlatSB_GetScrollProp, nullptr},
    {"FlatSB_SetScrollProp", 0, (void*)(uptr)&FlatSB_SetScrollProp, nullptr},
    {"FlatSB_EnableScrollBar", 0, (void*)(uptr)&FlatSB_EnableScrollBar, nullptr},
    {"FlatSB_ShowScrollBar", 0, (void*)(uptr)&FlatSB_ShowScrollBar, nullptr},
    {"FlatSB_GetScrollRange", 0, (void*)(uptr)&FlatSB_GetScrollRange, nullptr},
    {"FlatSB_GetScrollInfo", 0, (void*)(uptr)&FlatSB_GetScrollInfo, nullptr},
    {"FlatSB_GetScrollPos", 0, (void*)(uptr)&FlatSB_GetScrollPos, nullptr},
    {"FlatSB_SetScrollPos", 0, (void*)(uptr)&FlatSB_SetScrollPos, nullptr},
    {"FlatSB_SetScrollInfo", 0, (void*)(uptr)&FlatSB_SetScrollInfo, nullptr},
    {"FlatSB_SetScrollRange", 0, (void*)(uptr)&FlatSB_SetScrollRange, nullptr},
    {"TaskDialogIndirect", 0, (void*)(uptr)&TaskDialogIndirect, nullptr},
    {"SetWindowSubclass", 0, (void*)(uptr)&SetWindowSubclass, nullptr},
    {"GetWindowSubclass", 0, (void*)(uptr)&GetWindowSubclass, nullptr},
    {"RemoveWindowSubclass", 0, (void*)(uptr)&RemoveWindowSubclass, nullptr},
    {"DefSubclassProc", 0, (void*)(uptr)&DefSubclassProc, nullptr},
};

void comctl32_init(void) {
    Module* m = module_find("comctl32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_comctl_exports); i++) {
        if (module_set_export_fn(m, g_comctl_exports[i].name, g_comctl_exports[i].fn) ||
            module_add_export(m, g_comctl_exports[i].name, g_comctl_exports[i].fn))
            installed++;
    }
    // Real comctl32 ordinals: identical in the Windows XP SP2, Windows 8.1
    // and Windows 10 export tables. wxWidgets imports 16/17 by ordinal.
    static const ModuleOrdinal ordinals[] = {
        {6, "CreateStatusWindowA"},
        {16, "CreateUpDownControl"},
        {17, "InitCommonControls"},
        {21, "CreateStatusWindowW"},
        {24, "DllGetVersion"},
        {345, "TaskDialogIndirect"},
        {410, "SetWindowSubclass"},
        {411, "GetWindowSubclass"},
        {412, "RemoveWindowSubclass"},
        {413, "DefSubclassProc"},
    };
    module_install_ordinals(m, ordinals, (u32)ARRAY_SIZE(ordinals));
    LOG_DEBUG("comctl32: installed %u exports", installed);
}
