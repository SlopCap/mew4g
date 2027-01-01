#pragma once

// Private declarations shared by the user32 translation units.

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

extern thread_local u32 g_event_message_time;
u32 sdl_event_tick(u64 timestamp_ns);

struct WindowClass {
    bool used;
    bool is_unicode;
    char name[128];
    u16 name_w[128];
    u32 wndproc;
    u32 style;
    u32 icon;
    u32 cursor;
    u32 background;
    u32 instance;
    i32 cls_extra;
    i32 wnd_extra;
    u8* cls_extra_bytes;
    char menu_name[128];
};

struct Window {
    u32 handle;
    Window* retired_next;
    SDL_Window* sdl;
    u32 sdl_id;
    u32 owner_thread; // guest thread that created the window
    u32 wndproc;
    u32 instance;
    u32 userdata;
    u32 menu;
    u32 control_id; // child-window id (dialog controls)
    bool is_dialog;
    bool is_unicode;
    u8* wnd_extra_bytes;
    i32 wnd_extra_size;
    u32 parent;
    bool enabled;
    // Set once DestroyWindow starts tearing this window down, so a recursive
    // DestroyWindow from WM_DESTROY/WM_NCDESTROY cannot free it twice.
    bool destroying;
    char class_name[128];
    char title[256];
    i32 x, y, w, h; // outer origin, client size
    // Client size to go back to when the active fullscreen display mode is
    // left, and whether w/h currently track that mode (see
    // apply_display_mode_client_size).
    i32 windowed_w, windowed_h;
    bool fullscreen_sized;
    // WineD3D's fullscreen window setup, independent of the display mode.
    bool guest_fullscreen;
    u32 style;
    u32 exstyle;
    bool visible;    // guest intent (ShowWindow)
    bool iconic;     // guest intent (ShowWindow(SW_MINIMIZE))
    bool sdl_shown;  // first-frame reveal request accepted, not compositor focus
    // Briefly defer SDL_HideWindow for 3D windows: fullscreen toggles commonly
    // hide and immediately re-show the same window, and destroying the
    // Wayland toplevel drops keyboard focus/activation so the re-shown window
    // can remain invisible behind other windows.
    bool hide_pending;
    u64 hide_deadline_ms;
    bool software; // painted with GDI rather than a 3D swap chain
    u32* backbuffer;
    i32 back_w;
    i32 back_h;
    // Update region, scroll bars, window region and properties.
    bool has_update;
    RECT update;
    bool zoomed;
    bool zoomed_fullscreen;
    i32 restore_x, restore_y, restore_w, restore_h;
    i32 scroll_pos[2];
    i32 scroll_min[2];
    i32 scroll_max[2];
    i32 scroll_page[2];
    bool scroll_visible[2];
    u32 window_rgn;
    u32 prop_head;
};

constexpr u32 WS_POPUP_ = 0x80000000u;

constexpr u32 WS_CAPTION_ = 0x00c00000u;

constexpr u32 WS_THICKFRAME_ = 0x00040000u;

constexpr u32 CDS_FULLSCREEN_ = 0x00000004u;

struct GuestDisplayMode {
    bool active;
    i32 w, h, refresh;
};

constexpr u64 kRestartCloseWindowNs = 3000ull * 1000000ull;

struct QueuedMsg {
    MSG msg;
    u32 target_thread;
    bool seen;
};

struct MsgQueue {
    QueuedMsg msgs[4096];
    u32 head;
    u32 tail;
    u32 count;
    mew4g_mutex_t lock;
    mew4g_cond_t cond;
};

struct SentMessage {
    SentMessage* next;
    u32 target_thread, hwnd, message, wp, lp, result;
    bool done;
    bool in_queue;
    bool abandoned;
};

constexpr i32 WH_KEYBOARD = 2;

constexpr i32 WH_KEYBOARD_LL = 13;

struct KeyboardHook {
    bool used;
    u32 handle;
    i32 id;
    u32 proc;
    u32 thread;
};

constexpr u32 kKeyboardHookBase = 0x4b480000u;

struct KBDLLHOOKSTRUCT_ {
    u32 vkCode;
    u32 scanCode;
    u32 flags;
    u32 time;
    u32 dwExtraInfo;
};

struct PendingKeyHook {
    i32 id;
    u32 wp;
    u32 lp;
    u32 vk;
    u32 scan;
    u32 flags;
    u32 time;
    bool has_ll;
    u32 target_thread;
};

constexpr u32 kPendingKeyHookCap = 64;

struct AtomicWindowHandle {
    u32 value;
    operator u32() const { return __atomic_load_n(&value, __ATOMIC_RELAXED); }
    AtomicWindowHandle& operator=(u32 v) {
        __atomic_store_n(&value, v, __ATOMIC_RELAXED);
        return *this;
    }
    void clear_if(u32 expected) {
        __atomic_compare_exchange_n(&value, &expected, 0, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    }
};

constexpr u32 kRawMaxDevices = 8;

constexpr u32 kRawMaxPackets = 8192;

constexpr u32 kRawSlotBits = 13;

constexpr u32 kRawHandleTag = 0x52000000u;

constexpr u32 kRawHandleTagMask = 0xff000000u;

constexpr u32 kRawSequenceMask = 0x7ffu;

constexpr u32 kRawPacketSize = 40; // RAWINPUTHEADER + RAWMOUSE

constexpr u32 kRawKeyboard = 1;

constexpr u32 kRawMouse = 0;

constexpr u32 kRidInput = 0x10000003;

constexpr u32 kRidHeader = 0x10000005;

constexpr u32 kRidiDeviceName = 0x20000007;

constexpr u32 kRidiDeviceInfo = 0x2000000b;

struct RawInputDevice32 {
    u16 usage_page;
    u16 usage;
    u32 flags;
    u32 target;
};

struct RawInputHeader32 {
    u32 type;
    u32 size;
    u32 device;
    u32 wparam;
};

struct RawKeyboard32 {
    u16 make_code;
    u16 flags;
    u16 reserved;
    u16 vkey;
    u32 message;
    u32 extra;
};

struct RawMouse32 {
    u32 flags;
    u32 buttons;
    u32 raw_buttons;
    i32 last_x;
    i32 last_y;
    u32 extra;
};

struct WinTimer {
    bool used;
    u32 hwnd;
    u32 id;
    u32 interval;
    u64 next;
    u32 proc;
    u32 owner_thread; // thread that created it; TIMERPROCs run there
};

static constexpr u32 kClassAtomBase = 0xC000;

static const u8 kScanLetters[26] = {
    0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
    0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,
};

enum {
    kLayoutPlain = 0,
    kLayoutShift = 1,
    kLayoutAltGr = 2,
    kLayoutShiftAltGr = 3,
    kLayoutVariants = 4,
};

struct KeyboardLayout {
    bool ready;
    SDL_Keycode key[kLayoutVariants][SDL_SCANCODE_COUNT];
    u16 dik_to_scancode[256]; // 0xFFFF when the DIK has no SDL scancode
    u32 vk_to_dik[256];       // 7-bit make code; 0 when unknown
    u32 vk_to_dik_ex[256];    // 0x80|make code for extended keys
};

struct MONITORINFO_ {
    u32 cbSize;
    RECT rcMonitor;
    RECT rcWork;
    u32 dwFlags;
};

struct MONITORINFOEXA_ {
    MONITORINFO_ mi;
    char szDevice[32];
};

struct MONITORINFOEXW_ {
    MONITORINFO_ mi;
    u16 szDevice[32];
};

struct DISPLAY_DEVICEA_ {
    u32 cb;
    char DeviceName[32];
    char DeviceString[128];
    u32 StateFlags;
    char DeviceID[128];
    char DeviceKey[128];
};

struct DISPLAY_DEVICEW_ {
    u32 cb;
    u16 DeviceName[32];
    u16 DeviceString[128];
    u32 StateFlags;
    u16 DeviceID[128];
    u16 DeviceKey[128];
};

struct DEVMODEW_ {
    u16 dmDeviceName[32];
    u16 dmSpecVersion;
    u16 dmDriverVersion;
    u16 dmSize;
    u16 dmDriverExtra;
    u32 dmFields;
    u8 dmUnion[16];             // orientation/paper or position/orientation
    i16 dmColor;
    i16 dmDuplex;
    i16 dmYResolution;
    i16 dmTTOption;
    i16 dmCollate;
    u16 dmFormName[32];
    u16 dmLogPixels;
    u32 dmBitsPerPel;
    u32 dmPelsWidth;
    u32 dmPelsHeight;
    u32 dmDisplayFlags;
    u32 dmDisplayFrequency;
    u32 dmICMMethod;
    u32 dmICMIntent;
    u32 dmMediaType;
    u32 dmDitherType;
    u32 dmReserved1;
    u32 dmReserved2;
    u32 dmPanningWidth;
    u32 dmPanningHeight;
};

struct DEVMODEA_ {
    char dmDeviceName[32];
    u16 dmSpecVersion;
    u16 dmDriverVersion;
    u16 dmSize;
    u16 dmDriverExtra;
    u32 dmFields;
    u8 dmUnion[16];
    i16 dmColor;
    i16 dmDuplex;
    i16 dmYResolution;
    i16 dmTTOption;
    i16 dmCollate;
    char dmFormName[32];
    u16 dmLogPixels;
    u32 dmBitsPerPel;
    u32 dmPelsWidth;
    u32 dmPelsHeight;
    u32 dmDisplayFlags;
    u32 dmDisplayFrequency;
    u32 dmICMMethod;
    u32 dmICMIntent;
    u32 dmMediaType;
    u32 dmDitherType;
    u32 dmReserved1;
    u32 dmReserved2;
    u32 dmPanningWidth;
    u32 dmPanningHeight;
};

constexpr u32 DM_BITSPERPEL = 0x00040000u;

constexpr u32 DM_PELSWIDTH = 0x00080000u;

constexpr u32 DM_PELSHEIGHT = 0x00100000u;

constexpr u32 DM_DISPLAYFLAGS = 0x00200000u;

constexpr u32 DM_DISPLAYFREQUENCY = 0x00400000u;

constexpr i32 ENUM_CURRENT_SETTINGS = -1;

constexpr i32 ENUM_REGISTRY_SETTINGS = -2;

struct CursorInfo_ {
    u32 cbSize;
    u32 flags;
    u32 hCursor;
    i32 x;
    i32 y;
};

struct ClipEntry_ {
    bool used;
    u32 fmt;
    u32 data;
};

static constexpr u32 ERROR_CLIPBOARD_NOT_OPEN_ = 1418;

struct ClipboardFormatName {
    char name[128];
    u32 id;
};

struct WindowInputSnapshot {
    SDL_Window* sdl;
    i32 cx, cy, w, h;
    bool fullscreen;
    bool guest_fullscreen;
};

struct MouseTransform {
    SDL_Window* window;
    i32 guest_w, guest_h;
    float x, y, w, h;          // presented (letterboxed) image, window points
    i32 window_w, window_h;    // whole window, window points
    bool fullscreen;           // guest asked for desktop fullscreen
};

constexpr u32 kKeyboardLayout = 0x04090409; // en-US

constexpr u32 UOI_FLAGS = 1;

constexpr u32 UOI_NAME = 2;

constexpr u32 UOI_TYPE = 3;

constexpr u32 WSF_VISIBLE = 0x0001;

struct UserObjectFlags {
    u32 inherit;
    u32 reserved;
    u32 flags;
};

struct ModalDialogState {
    u32 hwnd;
    i32 result;
    bool ended;
    ModalDialogState* previous;
};

struct WindowPos_ {
    u32 hwnd;
    u32 insert_after;
    i32 x, y, cx, cy;
    u32 flags;
};

struct CreateStructA32 {
    u32 lpCreateParams;
    u32 hInstance;
    u32 hMenu;
    u32 hwndParent;
    i32 cy;
    i32 cx;
    i32 y;
    i32 x;
    u32 style;
    u32 lpszName;
    u32 lpszClass;
    u32 dwExStyle;
};

struct CreateStructW32 {
    u32 lpCreateParams;
    u32 hInstance;
    u32 hMenu;
    u32 hwndParent;
    i32 cy;
    i32 cx;
    i32 y;
    i32 x;
    u32 style;
    u32 lpszName;
    u32 lpszClass;
    u32 dwExStyle;
};

struct EventMessageTime {
    u32 previous;
    explicit EventMessageTime(u64 timestamp_ns)
        : previous(g_event_message_time) {
        g_event_message_time = sdl_event_tick(timestamp_ns);
    }
    ~EventMessageTime() { g_event_message_time = previous; }
};

constexpr u32 kDsSetFont = 0x00000040u;

constexpr u16 kWmInitDialog = 0x0110;

struct DlgReader {
    const u8* p;
    const u8* end;

    bool avail(u32 n) const { return (u32)(end - p) >= n; }
    u16 u16v() {
        if (!avail(2)) {
            p = end;
            return 0;
        }
        u16 v = *(const u16*)p;
        p += 2;
        return v;
    }
    u32 u32v() {
        if (!avail(4)) {
            p = end;
            return 0;
        }
        u32 v = *(const u32*)p;
        p += 4;
        return v;
    }
    i16 i16v() { return (i16)u16v(); }
    void skip(u32 n) { p = avail(n) ? p + n : end; }
    const u16* str() {
        const u16* s = (const u16*)p;
        while (avail(2) && *(const u16*)p)
            p += 2;
        if (avail(2))
            p += 2;
        else
            p = end;
        return s;
    }
};

struct MenuItemW {
    bool used;
    u32 flags;   // MF_* style
    u16 type;    // MFT_*
    u16 state;   // MFS_*
    u32 id;
    u32 submenu;
    u32 checked_bitmap;
    u32 unchecked_bitmap;
    u32 item_data;
    char text[256];
};

struct MenuObj {
    u32 count;
    MenuItemW items[512];
};

struct ScrollInfo_ {
    u32 cbSize;
    u32 fMask;
    i32 nMin;
    i32 nMax;
    u32 nPage;
    i32 nPos;
    i32 nTrackPos;
};

struct WinProp_ {
    bool used;
    bool is_atom;
    u32 hwnd;
    u16 atom;
    u16 name[64];
    void* data;
};

struct IconObj_ {
    u32 bitmap;
    i32 width;
    i32 height;
    bool cursor;
    void* sdl_cursor;
    u32 hot_x;
    u32 hot_y;
};

struct CaretState_ {
    bool created;
    bool visible;
    i32 x, y, w, h;
    u32 blink_ms;
    u32 hwnd;
    u32 owner_thread;
};

struct AccelObj_ {
    u32 count;
    u8* data;
};

struct HotKey_ {
    bool used;
    u32 hwnd;
    i32 id;
    u32 mods;
    u32 vk;
};

struct RegMsg_ {
    char name[128];
    u32 id;
};

constexpr u32 DMLERR_NO_CONV_ESTABLISHED = 0x400A;

constexpr u32 DMLERR_NO_ERROR = 0;

struct DeferItem_ {
    u32 hwnd;
    u32 after;
    i32 x, y, cx, cy;
    u32 flags;
};

struct DeferObj_ {
    u32 count;
    DeferItem_ items[32];
};

struct WINDOWINFO_ {
    u32 cbSize;
    RECT rcWindow;
    RECT rcClient;
    u32 dwStyle;
    u32 dwExStyle;
    u32 dwWindowStatus;
    u32 cxWindowBorders;
    u32 cyWindowBorders;
    u16 atomWindowType;
    u16 wCreatorVersion;
};

struct TITLEBARINFO_ {
    u32 cbSize;
    RECT rcTitleBar;
    u32 rgstate[6];
};

struct MENUBARINFO_ {
    u32 cbSize;
    RECT rcBar;
    u32 hMenu;
    u32 hwndMenu;
    u32 fBarFocused : 1;
    u32 fFocused : 1;
};

struct GUITHREADINFO_ {
    u32 cbSize;
    u32 flags;
    u32 hwndActive;
    u32 hwndFocus;
    u32 hwndCapture;
    u32 hwndMenuOwner;
    u32 hwndMoveSize;
    u32 hwndCaret;
    RECT rcCaret;
};

constexpr u32 GUI_CARETBLINKING = 0x00000001;
constexpr u32 GUI_INMOVESIZE = 0x00000002;
constexpr u32 GUI_INMENUMODE = 0x00000004;
constexpr u32 GUI_SYSTEMMENUMODE = 0x00000008;
constexpr u32 GUI_POPUPMENUMODE = 0x00000010;

struct DlgCheckState {
    u32 hwnd;
    i32 id;
    u32 state;
};

struct LayeredInfo {
    u32 hwnd;
    u32 flags;
    u8 alpha;
    u32 color_key;
};

extern WindowClass g_classes[128];
extern mew4g_mutex_t g_classes_lock;
extern Window* g_windows[128];
extern u32 g_window_count;
extern mew4g_mutex_t g_window_lock;
extern mew4g_mutex_t g_input_lock;
extern GuestDisplayMode g_display_mode;
GuestDisplayMode display_mode_snapshot(void);
extern u64 g_display_mode_changed_ns;
extern MsgQueue g_msgs;
extern SentMessage* g_sent_messages;
extern thread_local u32 g_in_send_message;
extern thread_local u32 g_event_message_time;
extern u8 g_key_down[256];
extern u8 g_key_queue[256];
extern u8 g_key_posted[256];
extern u8 g_dik_posted[256];
extern u8 g_key_pressed[256];
extern u8 g_key_toggle[256];
extern KeyboardHook g_keyboard_hooks[16];
extern mew4g_mutex_t g_key_hook_lock;
extern PendingKeyHook g_pending_key_hooks[kPendingKeyHookCap];
extern u32 g_pending_key_hook_head;
extern u32 g_pending_key_hook_count;
extern i32 g_cursor_x;
extern i32 g_cursor_y;
extern AtomicWindowHandle g_capture_hwnd;
extern AtomicWindowHandle g_focus_hwnd;
extern bool g_focus_lost;
extern i32 g_cursor_show;
extern thread_local u32 g_last_msg_time;
extern thread_local u32 g_last_msg_pos;
extern u32 g_last_input_time;
extern u8 g_dik_state[256];
extern u8 g_mouse_buttons[5];
extern RawInputDevice32 g_raw_devices[kRawMaxDevices];
extern u32 g_raw_device_count;
extern u8 g_raw_packets[kRawMaxPackets][kRawPacketSize];
extern u32 g_raw_next;
extern u32 g_raw_handle[kRawMaxPackets];
extern bool g_raw_queued[kRawMaxPackets];
extern bool g_raw_pending[kRawMaxPackets];
extern bool g_raw_inspected[kRawMaxPackets];
extern bool g_raw_read[kRawMaxPackets];
extern u32 g_raw_owner[kRawMaxPackets];
extern u32 g_raw_window[kRawMaxPackets];
extern u32 g_raw_id_seq;
extern thread_local u32 g_current_raw_handle;
extern u32 g_cursor_handle;
extern u32 g_track_leave_hwnd;
extern void* g_orphaned_sdl_windows[64];
extern u32 g_orphaned_sdl_count;
extern void* g_pending_sdl_windows[64];
extern u32 g_pending_sdl_window_count;
extern Window* g_retired_windows;
extern bool g_mouse_relative;
extern bool g_dinput_mouse;
extern bool g_raw_mouse;
extern i32 g_mouse_dx;
extern i32 g_mouse_dy;
extern float g_mouse_dx_acc;
extern float g_mouse_dy_acc;
extern float g_mouse_wheel_acc;
extern float g_mouse_hwheel_acc;
extern i32 g_mouse_wheel_pending;
extern WinTimer g_timers[64];
extern mew4g_mutex_t g_timer_lock;
extern u32 g_next_timer_id;
extern KeyboardLayout g_layout;
extern mew4g_mutex_t g_layout_lock;
extern u32 g_double_click_time;
extern ClipEntry_ g_clip_data[64];
extern mew4g_mutex_t g_clipboard_lock;
extern u32 g_open_clipboard_window;
extern u32 g_clipboard_thread;
extern ClipboardFormatName g_clipboard_formats[64];
extern u32 g_clipboard_format_count;
extern u32 g_next_clipboard_format;
extern RECT g_clip_rect;
extern bool g_clip_active;
extern bool g_clip_covers_client;
extern u32 g_winsta;
extern u32 g_desktop;
extern __thread ModalDialogState* g_modal_dialog;
extern u32 g_control_classes_registered;
extern WinProp_ g_props[128];
extern mew4g_mutex_t g_props_lock;
extern CaretState_ g_caret;
extern HotKey_ g_hotkeys[32];
extern RegMsg_ g_reg_msgs[64];
extern u32 g_reg_msg_count;
extern u32 g_clipboard_viewer;
extern DlgCheckState g_dlg_checks[64];
extern LayeredInfo g_layered[32];

u32 MEW4GAPI ActivateKeyboardLayout(u32 hkl, u32 flags);
extern "C" BOOL MEW4GAPI AdjustWindowRect(RECT* r, u32 style, BOOL menu);
extern "C" BOOL MEW4GAPI AdjustWindowRectEx(RECT* r, u32 style, BOOL menu, u32 exstyle);
BOOL MEW4GAPI AllowSetForegroundWindow(u32 pid);
BOOL MEW4GAPI AnimateWindow(u32 hwnd, u32 time, u32 flags);
BOOL MEW4GAPI AppendMenuA(u32 hmenu, u32 flags, u32 id, const char* item);
BOOL MEW4GAPI AppendMenuW(u32 hmenu, u32 flags, u32 id, const u16* item);
BOOL MEW4GAPI AttachThreadInput(u32 attach, u32 attach_to, BOOL attach_flag);
u32 MEW4GAPI BeginDeferWindowPos(i32 count);
BOOL MEW4GAPI BlockInput(BOOL block);
BOOL MEW4GAPI BringWindowToTop(u32 hwnd);
u32 MEW4GAPI CallNextHookEx(u32 hook, i32 code, u32 wp, u32 lp);
u32 MEW4GAPI CallWindowProcA(u32 proc, u32 hwnd, u32 msg, u32 wp, u32 lp);
u32 MEW4GAPI CallWindowProcW(u32 proc, u32 hwnd, u32 msg, u32 wp, u32 lp);
BOOL MEW4GAPI ChangeClipboardChain(u32 hwnd, u32 next);
i32 MEW4GAPI ChangeDisplaySettingsA(DEVMODEA_* dm, u32 flags);
i32 MEW4GAPI ChangeDisplaySettingsExA(const char* device, DEVMODEA_* dm, u32 hwnd,
                                      u32 flags, void* param);
i32 MEW4GAPI ChangeDisplaySettingsExW(const u16* device, DEVMODEW_* dm, u32 hwnd,
                                      u32 flags, void* param);
i32 MEW4GAPI ChangeDisplaySettingsW(DEVMODEW_* dm, u32 flags);
const char* MEW4GAPI CharLowerA(const char* s);
u32 MEW4GAPI CharLowerBuffA(char* str, u32 len);
u32 MEW4GAPI CharLowerBuffW(u16* str, u32 len);
char* MEW4GAPI CharLowerW(u16* str);
char* MEW4GAPI CharNextA(const char* str);
LPSTR MEW4GAPI CharNextExA(u16 codepage, const char* str, u32 flags);
u16* MEW4GAPI CharNextW(const u16* str);
char* MEW4GAPI CharPrevA(const char* start, const char* current);
LPSTR MEW4GAPI CharPrevExA(u16 codepage, const char* start, const char* current, u32 flags);
u16* MEW4GAPI CharPrevW(const u16* start, const u16* current);
BOOL MEW4GAPI CharToOemA(const char* src, char* dst);
BOOL MEW4GAPI CharToOemBuffA(const char* src, char* dst, u32 len);
BOOL MEW4GAPI CharToOemBuffW(const u16* src, char* dst, u32 len);
BOOL MEW4GAPI CharToOemW(const u16* src, char* dst);
char* MEW4GAPI CharUpperA(char* str);
u32 MEW4GAPI CharUpperBuffA(char* str, u32 len);
u32 MEW4GAPI CharUpperBuffW(u16* str, u32 len);
u16* MEW4GAPI CharUpperW(u16* str);
BOOL MEW4GAPI CheckDlgButton(u32 hwnd, i32 id, u32 check);
u32 MEW4GAPI CheckMenuItem(u32 hmenu, u32 id, u32 check);
BOOL MEW4GAPI CheckMenuRadioItem(u32 hmenu, u32 first, u32 last, u32 check,
                                 u32 flags);
BOOL MEW4GAPI CheckRadioButton(u32 hwnd, i32 first, i32 last, i32 check);
u32 MEW4GAPI ChildWindowFromPoint(u32 hwnd, POINT pt);
BOOL MEW4GAPI ChildWindowFromPointEx(u32 hwnd, POINT pt, u32 flags);
BOOL MEW4GAPI ClientToScreen(u32 hwnd, POINT* pt);
BOOL MEW4GAPI ClipCursor(const RECT* r);
BOOL MEW4GAPI CloseClipboard(void);
BOOL MEW4GAPI CloseDesktop(u32 desktop);
BOOL MEW4GAPI CloseWindow(u32 hwnd);
BOOL MEW4GAPI OpenIcon(u32 hwnd);
i32 MEW4GAPI CopyAcceleratorTableA(u32 haccel, void* out, i32 count);
i32 MEW4GAPI CopyAcceleratorTableW(u32 haccel, void* out, i32 count);
u32 MEW4GAPI CopyIcon(u32 hicon);
u32 MEW4GAPI CopyImage(u32 image, u32 type, i32 w, i32 h, u32 flags);
extern "C" BOOL MEW4GAPI CopyRect(RECT* dst, const RECT* src);
int MEW4GAPI CountClipboardFormats(void);
u32 MEW4GAPI CreateAcceleratorTableA(const void* accel, i32 count);
u32 MEW4GAPI CreateAcceleratorTableW(const void* accel, i32 count);
BOOL MEW4GAPI CreateCaret(u32 hwnd, u32 bitmap, i32 w, i32 h);
u32 MEW4GAPI CreateCursor(u32 instance, i32 hot_x, i32 hot_y, i32 width, i32 height,
                          const void* and_bits, const void* xor_bits);
u32 MEW4GAPI CreateDialogIndirectParamA(u32 inst, const void* tmpl, u32 parent, u32 proc,
                                        u32 initparam);
u32 MEW4GAPI CreateDialogIndirectParamW(u32 inst, const void* tmpl, u32 parent,
                                        u32 proc, u32 initparam);
u32 MEW4GAPI CreateDialogParamA(u32 inst, const char* name, u32 parent, u32 proc,
                                u32 initparam);
u32 MEW4GAPI CreateDialogParamW(u32 inst, const u16* name, u32 parent, u32 proc,
                                u32 initparam);
u32 MEW4GAPI CreateIcon(u32 inst, i32 w, i32 h, u8 planes, u8 bpp, const void* and_bits,
                        const void* xor_bits);
u32 MEW4GAPI CreateIconFromResource(const u8* bits, u32 size, BOOL icon, u32 version);
u32 MEW4GAPI CreateIconFromResourceEx(const u8* bits, u32 size, BOOL icon, u32 version,
                                      i32 cx, i32 cy, u32 flags);
u32 MEW4GAPI CreateIconIndirect(const void* info);
u32 MEW4GAPI CreateMenu(void);
u32 MEW4GAPI CreatePopupMenu(void);
extern "C" u32 MEW4GAPI CreateWindowExA(u32 exstyle, const char* cls, const char* title, u32 style,
                           i32 x, i32 y, i32 w, i32 h, u32 parent, u32 menu, u32 inst,
                           void* param);
extern "C" u32 MEW4GAPI CreateWindowExW(u32 exstyle, const u16* cls, const u16* title, u32 style,
                           i32 x, i32 y, i32 w, i32 h, u32 parent, u32 menu, u32 inst,
                           void* param);
u32 MEW4GAPI DdeClientTransaction(const u8* data, u32 len, u32 conv, u32 fmt,
                                 u32 type, u32 timeout, u32* result);
u32 MEW4GAPI DdeConnect(u32 id, u32 service, u32 topic, void* ctx);
u32 MEW4GAPI DdeCreateDataHandle(u32 id, const u8* data, u32 len, u32 offset,
                                u32 format, u32 advf);
u32 MEW4GAPI DdeCreateStringHandleA(u32 id, const char* str, i32 cp);
u32 MEW4GAPI DdeCreateStringHandleW(u32 id, const u16* str, i32 cp);
BOOL MEW4GAPI DdeDisconnect(u32 conv);
BOOL MEW4GAPI DdeFreeDataHandle(u32 data);
BOOL MEW4GAPI DdeFreeStringHandle(u32 id, u32 str);
u32 MEW4GAPI DdeGetData(u32 data, u8* out, u32 max, u32 offset);
u32 MEW4GAPI DdeGetLastError(u32 id);
BOOL MEW4GAPI DdeInitializeA(u32* pid, u32 callback, u32 cmd, u32 res);
BOOL MEW4GAPI DdeInitializeW(u32* pid, u32 callback, u32 cmd, u32 res);
u32 MEW4GAPI DdeNameService(u32 id, u32 service, u32 res, u32 cmd);
BOOL MEW4GAPI DdePostAdvise(u32 id, u32 topic, u32 item);
u32 MEW4GAPI DdeQueryStringA(u32 id, u32 str, char* out, u32 max, i32 cp);
u32 MEW4GAPI DdeQueryStringW(u32 id, u32 str, u16* out, u32 max, i32 cp);
BOOL MEW4GAPI DdeUninitialize(u32 id);
BOOL MEW4GAPI DefFrameProcA(u32 hwnd, u32 mdi, u32 msg, u32 wp, u32 lp);
BOOL MEW4GAPI DefFrameProcW(u32 hwnd, u32 mdi, u32 msg, u32 wp, u32 lp);
BOOL MEW4GAPI DefMDIChildProcA(u32 hwnd, u32 msg, u32 wp, u32 lp);
BOOL MEW4GAPI DefMDIChildProcW(u32 hwnd, u32 msg, u32 wp, u32 lp);
u32 MEW4GAPI DefRawInputProc(void* input, i32 count, u32 size);
extern "C" u32 MEW4GAPI DefWindowProcA(u32 hwnd, u32 msg, u32 wp, u32 lp);
extern "C" u32 MEW4GAPI DefWindowProcW(u32 hwnd, u32 msg, u32 wp, u32 lp);
u32 MEW4GAPI DeferWindowPos(u32 hdwp, u32 hwnd, u32 after, i32 x, i32 y, i32 cx,
                            i32 cy, u32 flags);
BOOL MEW4GAPI DeleteMenu(u32 hmenu, u32 item, u32 flags);
BOOL MEW4GAPI DestroyAcceleratorTable(u32 haccel);
BOOL MEW4GAPI DestroyCaret(void);
BOOL MEW4GAPI DestroyCursor(u32 hcursor);
BOOL MEW4GAPI DestroyIcon(u32 hicon);
BOOL MEW4GAPI DestroyMenu(u32 hmenu);
extern "C" BOOL MEW4GAPI DestroyWindow(u32 hwnd);
u32 MEW4GAPI DialogBoxIndirectParamA(u32 inst, const void* tmpl, u32 parent, u32 proc,
                                     u32 initparam);
u32 MEW4GAPI DialogBoxIndirectParamW(u32 inst, const void* tmpl, u32 parent, u32 proc,
                                     u32 initparam);
u32 MEW4GAPI DialogBoxParamA(u32 inst, const char* name, u32 parent, u32 proc, u32 initparam);
i32 MEW4GAPI DialogBoxParamW(u32 inst, const u16* name, u32 parent, u32 proc,
                             u32 initparam);
extern "C" u32 MEW4GAPI DispatchMessageA(const MSG* msg);
extern "C" u32 MEW4GAPI DispatchMessageW(const MSG* msg);
BOOL MEW4GAPI DrawIcon(u32 hdc, i32 x, i32 y, u32 hicon);
BOOL MEW4GAPI DrawIconEx(u32 hdc, i32 x, i32 y, u32 hicon, i32 cx, i32 cy,
                         u32 step, u32 flicker, u32 rop);
BOOL MEW4GAPI DrawMenuBar(u32 hwnd);
extern "C" u32 MEW4GAPI DrawStateA(u32 hdc, u32 hbrush, u32 proc, u32 lparam, u32 wparam,
                        i32 x, i32 y, i32 cx, i32 cy, u32 flags);
extern "C" u32 MEW4GAPI DrawStateW(u32 hdc, u32 hbrush, u32 proc, u32 lparam, u32 wparam,
                        i32 x, i32 y, i32 cx, i32 cy, u32 flags);
BOOL MEW4GAPI EmptyClipboard(void);
u32 MEW4GAPI EnableMenuItem(u32 menu, u32 item, u32 flags);
extern "C" BOOL MEW4GAPI EnableMenuItemA(u32 hmenu, u32 id, u32 enable);
BOOL MEW4GAPI EnableScrollBar(u32 hwnd, u32 bar, u32 arrows);
BOOL MEW4GAPI EnableWindow(u32 hwnd, BOOL enable);
BOOL MEW4GAPI EndDeferWindowPos(u32 hdwp);
BOOL MEW4GAPI EndDialog(u32 hwnd, i32 result);
BOOL MEW4GAPI EnumChildWindows(u32 parent, u32 proc, i32 lparam);
u32 MEW4GAPI EnumClipboardFormats(u32 format);
BOOL MEW4GAPI EnumDesktopWindows(u32 desktop, u32 proc, u32 param);
BOOL MEW4GAPI EnumDisplayDevicesA(const char* device, u32 devnum, DISPLAY_DEVICEA_* info, u32 flags);
BOOL MEW4GAPI EnumDisplayDevicesW(const u16* device, u32 devnum, DISPLAY_DEVICEW_* info, u32 flags);
BOOL MEW4GAPI EnumDisplayMonitors(u32 hdc, const RECT* clip, u32 proc, u32 data);
BOOL MEW4GAPI EnumDisplaySettingsA(const char* device, i32 mode, DEVMODEA_* dm);
BOOL MEW4GAPI EnumDisplaySettingsExA(const char* device, i32 mode, DEVMODEA_* dm, u32 flags);
BOOL MEW4GAPI EnumDisplaySettingsExW(const u16* device, i32 mode, DEVMODEW_* dm, u32 flags);
BOOL MEW4GAPI EnumDisplaySettingsW(const u16* device, i32 mode, DEVMODEW_* dm);
BOOL MEW4GAPI EnumThreadWindows(u32 thread, u32 proc, i32 lparam);
BOOL MEW4GAPI EnumWindows(void* proc, u32 lparam);
extern "C" BOOL MEW4GAPI EqualRect(const RECT* a, const RECT* b);
BOOL MEW4GAPI ExitWindowsEx(u32 flags, u32 reason);
u32 MEW4GAPI FindWindowA(const char* cls, const char* title);
u32 MEW4GAPI FindWindowExA(u32 parent, u32 child_after, const char* class_name,
                           const char* title);
u32 MEW4GAPI FindWindowExW(u32 parent, u32 child_after, const u16* class_name,
                           const u16* title);
u32 MEW4GAPI FindWindowW(const u16* cls, const u16* title);
BOOL MEW4GAPI FlashWindow(u32 hwnd, BOOL invert);
BOOL MEW4GAPI FlashWindowEx(void* info);
u32 MEW4GAPI GetActiveWindow(void);
u32 MEW4GAPI GetAncestor(u32 hwnd, u32 flags);
i16 MEW4GAPI GetAsyncKeyState(i32 vk);
u32 MEW4GAPI GetCapture(void);
u32 MEW4GAPI GetCaretBlinkTime(void);
BOOL MEW4GAPI GetCaretPos(POINT* pt);
BOOL MEW4GAPI GetClassInfoA(u32 inst, const char* name, WNDCLASSA* out);
BOOL MEW4GAPI GetClassInfoExA(u32 inst, const char* name, WNDCLASSEXA* out);
BOOL MEW4GAPI GetClassInfoExW(u32 inst, const u16* name, WNDCLASSEXW* out);
BOOL MEW4GAPI GetClassInfoW(u32 inst, const u16* name, WNDCLASSW* out);
u32 MEW4GAPI GetClassLongA(u32 hwnd, i32 index);
u32 MEW4GAPI GetClassLongPtrA(u32 hwnd, i32 index);
u32 MEW4GAPI GetClassLongPtrW(u32 hwnd, i32 index);
u32 MEW4GAPI GetClassLongW(u32 hwnd, i32 index);
i32 MEW4GAPI GetClassNameA(u32 hwnd, char* buf, i32 cap);
i32 MEW4GAPI GetClassNameW(u32 hwnd, u16* buf, i32 cap);
extern "C" BOOL MEW4GAPI GetClientRect(u32 hwnd, RECT* r);
BOOL MEW4GAPI GetClipCursor(RECT* r);
u32 MEW4GAPI GetClipboardData(u32 format);
i32 MEW4GAPI GetClipboardFormatNameA(u32 format, char* buf, i32 cap);
i32 MEW4GAPI GetClipboardFormatNameW(u32 format, u16* buf, i32 cap);
extern "C" u32 MEW4GAPI GetCursor(void);
BOOL MEW4GAPI GetCursorInfo(CursorInfo_* ci);
BOOL MEW4GAPI GetCursorPos(POINT* pt);
u32 MEW4GAPI GetDCEx(u32 hwnd, u32 hrgn, u32 flags);
u32 MEW4GAPI GetDesktopWindow(void);
i32 MEW4GAPI GetDialogBaseUnits(void);
i32 MEW4GAPI GetDlgCtrlID(u32 hwnd);
u32 MEW4GAPI GetDlgItem(u32 hwnd, i32 id);
u32 MEW4GAPI GetDlgItemInt(u32 hwnd, i32 id, BOOL* translated, BOOL is_signed);
i32 MEW4GAPI GetDlgItemTextA(u32 hwnd, i32 id, char* text, i32 cap);
i32 MEW4GAPI GetDlgItemTextW(u32 hwnd, i32 id, u16* text, i32 cap);
u32 MEW4GAPI GetDoubleClickTime(void);
u32 MEW4GAPI GetFocus(void);
extern "C" u32 MEW4GAPI GetForegroundWindow(void);
BOOL MEW4GAPI GetGUIThreadInfo(u32 id_thread, GUITHREADINFO_* info);
BOOL MEW4GAPI GetIconInfo(u32 hicon, void* info);
BOOL MEW4GAPI GetInputState(void);
i32 MEW4GAPI GetKeyNameTextA(i32 lparam, char* buf, i32 size);
i32 MEW4GAPI GetKeyNameTextW(i32 lparam, u16* buf, i32 size);
i16 MEW4GAPI GetKeyState(i32 vk);
u32 MEW4GAPI GetKeyboardLayout(u32 thread_id);
i32 MEW4GAPI GetKeyboardLayoutList(i32 count, u32* list);
BOOL MEW4GAPI GetKeyboardLayoutNameA(char* name);
BOOL MEW4GAPI GetKeyboardLayoutNameW(u16* name);
BOOL MEW4GAPI GetKeyboardState(u8* state);
i32 MEW4GAPI GetKeyboardType(i32 type_flag);
u32 MEW4GAPI GetLastActivePopup(u32 hwnd);
u32 MEW4GAPI GetLastInputInfo(LASTINPUTINFO* info);
BOOL MEW4GAPI GetLayeredWindowAttributes(u32 hwnd, u32* color_key, u8* alpha, u32* flags);
u32 MEW4GAPI GetMenu(u32 hwnd);
BOOL MEW4GAPI GetMenuBarInfo(u32 hwnd, i32 object, i32 item, MENUBARINFO_* info);
i32 MEW4GAPI GetMenuCheckMarkDimensions(void);
u32 MEW4GAPI GetMenuDefaultItem(u32 hmenu, u32 by_position, u32 flags);
i32 MEW4GAPI GetMenuItemCount(u32 hmenu);
u32 MEW4GAPI GetMenuItemID(u32 hmenu, i32 pos);
BOOL MEW4GAPI GetMenuItemInfoA(u32 hmenu, u32 item, BOOL by_position, void* info);
BOOL MEW4GAPI GetMenuItemInfoW(u32 hmenu, u32 item, BOOL by_position, void* info);
BOOL MEW4GAPI GetMenuState(u32 hmenu, u32 id, u32 flags);
i32 MEW4GAPI GetMenuStringA(u32 hmenu, u32 id, char* buf, i32 cap, u32 flags);
i32 MEW4GAPI GetMenuStringW(u32 hmenu, u32 id, u16* buf, i32 cap, u32 flags);
extern "C" i32 MEW4GAPI GetMessageA(MSG* msg, u32 hwnd, u32 min, u32 max);
u32 MEW4GAPI GetMessagePos(void);
u32 MEW4GAPI GetMessageTime(void);
i32 MEW4GAPI GetMessageExtraInfo(void);
extern "C" i32 MEW4GAPI GetMessageW(MSG* msg, u32 hwnd, u32 min, u32 max);
BOOL MEW4GAPI GetMonitorInfoA(u32 monitor, MONITORINFOEXA_* info);
BOOL MEW4GAPI GetMonitorInfoW(u32 monitor, MONITORINFOEXW_* info);
i32 MEW4GAPI GetMouseMovePointsEx(u32 size, const void* points, void* buffer,
                                  i32 count, u32 resolution);
u32 MEW4GAPI GetNextDlgGroupItem(u32 hdlg, u32 ctl, BOOL previous);
u32 MEW4GAPI GetNextDlgTabItem(u32 hdlg, u32 ctl, BOOL previous);
u32 MEW4GAPI GetOpenClipboardWindow(void);
u32 MEW4GAPI GetParent(u32 hwnd);
u32 MEW4GAPI GetProcessWindowStation(void);
void* MEW4GAPI GetPropA(u32 hwnd, const char* name);
void* MEW4GAPI GetPropW(u32 hwnd, const u16* name);
u32 MEW4GAPI GetQueueStatus(u32 flags);
u32 MEW4GAPI GetRawInputBuffer(void* data, u32* size, u32 header_size);
u32 MEW4GAPI GetRawInputData(u32 hraw, u32 command, void* data, u32* size,
                             u32 header_size);
u32 MEW4GAPI GetRawInputDeviceInfoA(u32 device, u32 command, void* data, u32* size);
u32 MEW4GAPI GetRawInputDeviceInfoW(u32 device, u32 command, void* data, u32* size);
u32 MEW4GAPI GetRawInputDeviceList(void* list, u32* count, u32 size);
BOOL MEW4GAPI GetScrollInfo(u32 hwnd, i32 bar, ScrollInfo_* info);
i32 MEW4GAPI GetScrollPos(u32 hwnd, i32 bar);
BOOL MEW4GAPI GetScrollRange(u32 hwnd, i32 bar, i32* min_pos, i32* max_pos);
u32 MEW4GAPI GetSubMenu(u32 hmenu, i32 pos);
u32 MEW4GAPI GetSysColor(i32 index);
u32 MEW4GAPI GetSysColorBrush(i32 index);
u32 MEW4GAPI GetSystemMenu(u32 hwnd, BOOL revert);
extern "C" i32 MEW4GAPI GetSystemMetrics(i32 index);
i32 MEW4GAPI GetTabbedTextExtentA(u32 hdc, const char* text, i32 count, i32 ntabs,
                                  const i32* tabs);
i32 MEW4GAPI GetTabbedTextExtentW(u32 hdc, const u16* text, i32 count, i32 ntabs,
                                 const i32* tabs);
u32 MEW4GAPI GetThreadDesktop(u32 thread_id);
BOOL MEW4GAPI GetTitleBarInfo(u32 hwnd, TITLEBARINFO_* info);
extern "C" u32 MEW4GAPI GetTopWindow(u32 hwnd);
BOOL MEW4GAPI GetUpdateRect(u32 hwnd, RECT* rect, BOOL erase);
i32 MEW4GAPI GetUpdateRgn(u32 hwnd, u32 hrgn, BOOL erase);
BOOL MEW4GAPI GetUserObjectInformationA(u32 obj, i32 index, void* info, u32 len,
                                        u32* needed);
BOOL MEW4GAPI GetUserObjectInformationW(u32 obj, i32 index, void* info, u32 len,
                                        u32* needed);
u32 MEW4GAPI GetWindow(u32 hwnd, u32 cmd);
u32 MEW4GAPI GetWindowDC(u32 hwnd);
BOOL MEW4GAPI GetWindowInfo(u32 hwnd, WINDOWINFO_* info);
extern "C" i32 MEW4GAPI GetWindowLongA(u32 hwnd, i32 index);
u32 MEW4GAPI GetWindowLongPtrA(u32 hwnd, i32 index);
u32 MEW4GAPI GetWindowLongPtrW(u32 hwnd, i32 index);
u32 MEW4GAPI GetWindowLongW(u32 hwnd, i32 index);
extern "C" BOOL MEW4GAPI GetWindowPlacement(u32 hwnd, WINDOWPLACEMENT* wp);
extern "C" BOOL MEW4GAPI GetWindowRect(u32 hwnd, RECT* r);
BOOL MEW4GAPI GetWindowRgn(u32 hwnd, u32 hrgn);
extern "C" i32 MEW4GAPI GetWindowTextA(u32 hwnd, char* buf, i32 cap);
extern "C" i32 MEW4GAPI GetWindowTextLengthA(u32 hwnd);
i32 MEW4GAPI GetWindowTextLengthW(u32 hwnd);
i32 MEW4GAPI GetWindowTextW(u32 hwnd, u16* buf, i32 cap);
u32 MEW4GAPI GetWindowThreadProcessId(u32 hwnd, u32* pid);
BOOL MEW4GAPI GrayStringA(u32 hdc, u32 hbrush, u32 output, i32 lparam, i32 count,
                         i32 x, i32 y, i32 w, i32 h);
BOOL MEW4GAPI GrayStringW(u32 hdc, u32 hbrush, u32 output, i32 lparam, i32 count,
                          i32 x, i32 y, i32 w, i32 h);
BOOL MEW4GAPI HideCaret(u32 hwnd);
BOOL MEW4GAPI InSendMessage(void);
extern "C" BOOL MEW4GAPI InflateRect(RECT* r, i32 dx, i32 dy);
BOOL MEW4GAPI InsertMenuA(u32 hmenu, u32 pos, u32 flags, u32 id, const char* item);
BOOL MEW4GAPI InsertMenuItemA(u32 hmenu, u32 item, BOOL by_position, const void* info);
BOOL MEW4GAPI InsertMenuItemW(u32 hmenu, u32 item, BOOL by_position, const void* info);
BOOL MEW4GAPI InsertMenuW(u32 hmenu, u32 pos, u32 flags, u32 id, const u16* item);
extern "C" BOOL MEW4GAPI IntersectRect(RECT* dst, const RECT* a, const RECT* b);
extern "C" BOOL MEW4GAPI InvalidateRect(u32 hwnd, const RECT* rect, BOOL erase);
BOOL MEW4GAPI InvalidateRgn(u32 hwnd, u32 hrgn, BOOL erase);
BOOL MEW4GAPI InvertRect(u32 hdc, const RECT* rect);
BOOL MEW4GAPI IsCharAlphaA(char c);
BOOL MEW4GAPI IsCharAlphaNumericA(char c);
BOOL MEW4GAPI IsCharAlphaW(u16 c);
BOOL MEW4GAPI IsCharLowerA(char c);
BOOL MEW4GAPI IsCharLowerW(u16 c);
BOOL MEW4GAPI IsChild(u32 parent, u32 child);
BOOL MEW4GAPI IsClipboardFormatAvailable(u32 format);
BOOL MEW4GAPI IsDialogMessageA(u32 hwnd, MSG* msg);
BOOL MEW4GAPI IsDialogMessageW(u32 hwnd, MSG* msg);
u32 MEW4GAPI IsDlgButtonChecked(u32 hwnd, i32 id);
BOOL MEW4GAPI IsIconic(u32 hwnd);
BOOL MEW4GAPI IsMenu(u32 hmenu);
extern "C" BOOL MEW4GAPI IsRectEmpty(const RECT* r);
extern "C" BOOL MEW4GAPI IsWindow(u32 hwnd);
BOOL MEW4GAPI IsWindowEnabled(u32 hwnd);
extern "C" BOOL MEW4GAPI IsWindowUnicode(u32 hwnd);
BOOL MEW4GAPI IsWindowVisible(u32 hwnd);
BOOL MEW4GAPI IsZoomed(u32 hwnd);
BOOL MEW4GAPI KillTimer(u32 hwnd, u32 id);
u32 MEW4GAPI LoadAcceleratorsA(u32 inst, const char* name);
u32 MEW4GAPI LoadAcceleratorsW(u32 inst, const u16* name);
u32 MEW4GAPI LoadBitmapA(u32 inst, const char* name);
u32 MEW4GAPI LoadBitmapW(u32 inst, const u16* name);
extern "C" u32 MEW4GAPI LoadCursorA(u32 inst, const char* name);
u32 MEW4GAPI LoadCursorFromFileA(const char* path);
u32 MEW4GAPI LoadCursorFromFileW(const u16* path);
extern "C" u32 MEW4GAPI LoadCursorW(u32 inst, const u16* name);
extern "C" u32 MEW4GAPI LoadIconA(u32 inst, const char* name);
extern "C" u32 MEW4GAPI LoadIconW(u32 inst, const u16* name);
extern "C" u32 MEW4GAPI LoadImageA(u32 inst, const char* name, u32 type, i32 cx, i32 cy, u32 flags);
extern "C" u32 MEW4GAPI LoadImageW(u32 inst, const u16* name, u32 type, i32 cx, i32 cy, u32 flags);
u32 MEW4GAPI LoadKeyboardLayoutA(const char* id, u32 flags);
u32 MEW4GAPI LoadKeyboardLayoutW(const u16* id, u32 flags);
u32 MEW4GAPI LoadMenuA(u32 inst, const char* name);
u32 MEW4GAPI LoadMenuW(u32 inst, const u16* name);
BOOL MEW4GAPI LockSetForegroundWindow(u32 lock);
BOOL MEW4GAPI LockWindowUpdate(u32 hwnd);
BOOL MEW4GAPI MapDialogRect(u32 hdlg, RECT* rect);
u32 MEW4GAPI MapVirtualKeyA(u32 code, u32 map_type);
u32 MEW4GAPI MapVirtualKeyExA(u32 code, u32 map_type, u32 layout);
u32 MEW4GAPI MapVirtualKeyExW(u32 code, u32 map_type, u32 layout);
u32 MEW4GAPI MapVirtualKeyW(u32 code, u32 map_type);
extern "C" i32 MEW4GAPI MapWindowPoints(u32 from, u32 to, POINT* points, u32 count);
i32 MEW4GAPI MessageBeep(u32 type);
extern "C" i32 MEW4GAPI MessageBoxA(u32 hwnd, const char* text, const char* caption, u32 type);
i32 MEW4GAPI MessageBoxExA(u32 hwnd, const char* text, const char* caption, u32 type,
                           u16 lang);
i32 MEW4GAPI MessageBoxExW(u32 hwnd, const u16* text, const u16* caption, u32 type,
                           u16 lang);
i32 MEW4GAPI MessageBoxIndirectA(const void* params);
i32 MEW4GAPI MessageBoxIndirectW(const void* params);
extern "C" i32 MEW4GAPI MessageBoxW(u32 hwnd, const u16* text, const u16* caption, u32 type);
BOOL MEW4GAPI ModifyMenuA(u32 hmenu, u32 pos, u32 flags, u32 id, const char* item);
BOOL MEW4GAPI ModifyMenuW(u32 hmenu, u32 pos, u32 flags, u32 id, const u16* item);
u32 MEW4GAPI MonitorFromPoint(i32 x, i32 y, u32 flags);
u32 MEW4GAPI MonitorFromRect(const RECT* rect, u32 flags);
u32 MEW4GAPI MonitorFromWindow(u32 hwnd, u32 flags);
BOOL MEW4GAPI MoveWindow(u32 hwnd, i32 x, i32 y, i32 w, i32 h, BOOL repaint);
u32 MEW4GAPI MsgWaitForMultipleObjects(u32 count, const u32* handles, BOOL wait_all,
                                     u32 ms, u32 wake_mask);
extern "C" u32 MEW4GAPI MsgWaitForMultipleObjectsEx(u32 count, const u32* handles, u32 ms,
                                       u32 wake_mask, u32 flags);
void MEW4GAPI NotifyWinEvent(u32 event, u32 hwnd, i32 object, i32 child);
BOOL MEW4GAPI OemToCharA(const char* src, char* dst);
BOOL MEW4GAPI OemToCharBuffA(const char* src, char* dst, u32 len);
BOOL MEW4GAPI OemToCharBuffW(const char* src, u16* dst, u32 len);
extern "C" BOOL MEW4GAPI OffsetRect(RECT* r, i32 dx, i32 dy);
BOOL MEW4GAPI OpenClipboard(u32 hwnd);
u32 MEW4GAPI OpenDesktopA(const char* name, u32 flags, BOOL inherit, u32 access);
u32 MEW4GAPI OpenDesktopW(const u16* name, u32 flags, BOOL inherit, u32 access);
extern "C" BOOL MEW4GAPI PeekMessageA(MSG* msg, u32 hwnd, u32 min, u32 max, u32 remove);
extern "C" BOOL MEW4GAPI PeekMessageW(MSG* msg, u32 hwnd, u32 min, u32 max, u32 remove);
extern "C" BOOL MEW4GAPI PostMessageA(u32 hwnd, u32 msg, u32 wp, u32 lp);
extern "C" BOOL MEW4GAPI PostMessageW(u32 hwnd, u32 msg, u32 wp, u32 lp);
extern "C" void MEW4GAPI PostQuitMessage(i32 code);
extern "C" BOOL MEW4GAPI PostThreadMessageA(u32 thread_id, u32 msg, u32 wp, u32 lp);
extern "C" BOOL MEW4GAPI PostThreadMessageW(u32 thread_id, u32 msg, u32 wp, u32 lp);
extern "C" BOOL MEW4GAPI PtInRect(const RECT* r, POINT p);
BOOL MEW4GAPI RedrawWindow(u32 hwnd, const RECT* rect, u32 hrgn, u32 flags);
extern "C" u32 MEW4GAPI RegisterClassA(const WNDCLASSA* wc);
extern "C" u32 MEW4GAPI RegisterClassExA(const WNDCLASSEXA* wc);
extern "C" u32 MEW4GAPI RegisterClassExW(const WNDCLASSEXW* wc);
extern "C" u32 MEW4GAPI RegisterClassW(const WNDCLASSW* wc);
u32 MEW4GAPI RegisterClipboardFormatA(const char* name);
u32 MEW4GAPI RegisterClipboardFormatW(const u16* name);
void* MEW4GAPI RegisterDeviceNotificationA(u32 recipient, void* filter, u32 flags);
void* MEW4GAPI RegisterDeviceNotificationW(u32 recipient, void* filter, u32 flags);
BOOL MEW4GAPI RegisterHotKey(u32 hwnd, i32 id, u32 mods, u32 vk);
BOOL MEW4GAPI RegisterRawInputDevices(const RawInputDevice32* devices, u32 count,
                                     u32 size);
u32 MEW4GAPI RegisterWindowMessageA(const char* name);
u32 MEW4GAPI RegisterWindowMessageW(const u16* name);
BOOL MEW4GAPI ReleaseCapture(void);
BOOL MEW4GAPI RemoveMenu(u32 hmenu, u32 item, u32 flags);
void* MEW4GAPI RemovePropA(u32 hwnd, const char* name);
void* MEW4GAPI RemovePropW(u32 hwnd, const u16* name);
BOOL MEW4GAPI ReplyMessage(u32 result);
u32 MEW4GAPI ReuseDDElParam(u32 lparam, u32 msg_in, u32 msg_out, u32 lo, u32 hi);
BOOL MEW4GAPI ScreenToClient(u32 hwnd, POINT* pt);
BOOL MEW4GAPI ScrollWindow(u32 hwnd, i32 dx, i32 dy, const RECT* rect, const RECT* clip);
i32 MEW4GAPI ScrollWindowEx(u32 hwnd, i32 dx, i32 dy, const RECT* scroll, const RECT* clip,
                            u32 hrgn, RECT* update, u32 flags);
u32 MEW4GAPI SendDlgItemMessageA(u32 hwnd, i32 id, u32 msg, u32 wp, u32 lp);
u32 MEW4GAPI SendDlgItemMessageW(u32 hwnd, i32 id, u32 msg, u32 wp, u32 lp);
u32 MEW4GAPI SendInput(u32 n_inputs, void* inputs, i32 cb_size);
extern "C" u32 MEW4GAPI SendMessageA(u32 hwnd, u32 msg, u32 wp, u32 lp);
BOOL MEW4GAPI SendMessageTimeoutW(u32 hwnd, u32 msg, u32 wp, u32 lp, u32 flags, u32 timeout,
                                  u32* result);
extern "C" u32 MEW4GAPI SendMessageW(u32 hwnd, u32 msg, u32 wp, u32 lp);
BOOL MEW4GAPI SendNotifyMessageA(u32 hwnd, u32 msg, u32 wp, u32 lp);
BOOL MEW4GAPI SendNotifyMessageW(u32 hwnd, u32 msg, u32 wp, u32 lp);
u32 MEW4GAPI SetActiveWindow(u32 hwnd);
u32 MEW4GAPI SetCapture(u32 hwnd);
BOOL MEW4GAPI SetCaretBlinkTime(u32 ms);
BOOL MEW4GAPI SetCaretPos(i32 x, i32 y);
u32 MEW4GAPI SetClassLongA(u32 hwnd, i32 index, u32 value);
u32 MEW4GAPI SetClassLongPtrA(u32 hwnd, i32 index, u32 value);
u32 MEW4GAPI SetClassLongPtrW(u32 hwnd, i32 index, u32 value);
u32 MEW4GAPI SetClassLongW(u32 hwnd, i32 index, u32 value);
BOOL MEW4GAPI SetClipCursor(const RECT* r);
u32 MEW4GAPI SetClipboardData(u32 format, u32 data);
u32 MEW4GAPI SetClipboardViewer(u32 hwnd);
extern "C" u32 MEW4GAPI SetCursor(u32 cursor);
BOOL MEW4GAPI SetCursorPos(i32 x, i32 y);
BOOL MEW4GAPI SetDlgItemInt(u32 hwnd, i32 id, u32 value, BOOL is_signed);
BOOL MEW4GAPI SetDlgItemTextA(u32 hwnd, i32 id, const char* text);
BOOL MEW4GAPI SetDlgItemTextW(u32 hwnd, i32 id, const u16* text);
BOOL MEW4GAPI SetDoubleClickTime(u32 ms);
u32 MEW4GAPI SetFocus(u32 hwnd);
BOOL MEW4GAPI SetForegroundWindow(u32 hwnd);
void MEW4GAPI SwitchToThisWindow(u32 hwnd, BOOL alt_tab);
BOOL MEW4GAPI SetKeyboardState(const u8* state);
void MEW4GAPI SetLastErrorEx(u32 code, u32 type);
BOOL MEW4GAPI SetLayeredWindowAttributes(u32 hwnd, u32 color_key, u8 alpha, u32 flags);
BOOL MEW4GAPI SetMenu(u32 hwnd, u32 hmenu);
BOOL MEW4GAPI SetMenuDefaultItem(u32 hmenu, u32 item, u32 by_position);
BOOL MEW4GAPI SetMenuItemBitmaps(u32 hmenu, u32 id, u32 flags, u32 checked,
                                  u32 unchecked);
BOOL MEW4GAPI SetMenuItemInfoA(u32 hmenu, u32 item, BOOL by_position, const void* info);
BOOL MEW4GAPI SetMenuItemInfoW(u32 hmenu, u32 item, BOOL by_position, const void* info);
u32 MEW4GAPI SetParent(u32 hwnd, u32 parent);
BOOL MEW4GAPI SetProcessDPIAware(void);
BOOL MEW4GAPI SetProcessDpiAwarenessContext(i32 context);
BOOL MEW4GAPI SetPropA(u32 hwnd, const char* name, void* data);
BOOL MEW4GAPI SetPropW(u32 hwnd, const u16* name, void* data);
extern "C" BOOL MEW4GAPI SetRect(RECT* r, i32 left, i32 top, i32 right, i32 bottom);
extern "C" BOOL MEW4GAPI SetRectEmpty(RECT* r);
i32 MEW4GAPI SetScrollInfo(u32 hwnd, i32 bar, const ScrollInfo_* info, BOOL redraw);
i32 MEW4GAPI SetScrollPos(u32 hwnd, i32 bar, i32 pos, BOOL redraw);
BOOL MEW4GAPI SetScrollRange(u32 hwnd, i32 bar, i32 min_pos, i32 max_pos, BOOL redraw);
BOOL MEW4GAPI SetSystemCursor(u32 cursor, u32 id);
u32 MEW4GAPI SetTimer(u32 hwnd, u32 id, u32 elapsed, u32 proc);
BOOL MEW4GAPI SetWindowContextHelpId(u32 hwnd, u32 id);
extern "C" i32 MEW4GAPI SetWindowLongA(u32 hwnd, i32 index, i32 value);
u32 MEW4GAPI SetWindowLongPtrA(u32 hwnd, i32 index, u32 value);
u32 MEW4GAPI SetWindowLongPtrW(u32 hwnd, i32 index, u32 value);
u32 MEW4GAPI SetWindowLongW(u32 hwnd, i32 index, u32 value);
extern "C" BOOL MEW4GAPI SetWindowPlacement(u32 hwnd, const WINDOWPLACEMENT* wp);
BOOL MEW4GAPI SetWindowPos(u32 hwnd, u32 after, i32 x, i32 y, i32 cx, i32 cy, u32 flags);
BOOL MEW4GAPI SetWindowRgn(u32 hwnd, u32 hrgn, BOOL redraw);
extern "C" BOOL MEW4GAPI SetWindowTextA(u32 hwnd, const char* text);
extern "C" BOOL MEW4GAPI SetWindowTextW(u32 hwnd, const u16* text);
u32 MEW4GAPI SetWindowsHookExA(i32 id, void* proc, u32 inst, u32 thread);
u32 MEW4GAPI SetWindowsHookExW(i32 id, void* proc, u32 inst, u32 thread);
BOOL MEW4GAPI ShowCaret(u32 hwnd);
i32 MEW4GAPI ShowCursor(BOOL show);
BOOL MEW4GAPI ShowOwnedPopups(u32 hwnd, BOOL show);
BOOL MEW4GAPI ShowScrollBar(u32 hwnd, i32 bar, BOOL show);
extern "C" BOOL MEW4GAPI ShowWindow(u32 hwnd, i32 cmd);
BOOL MEW4GAPI ShowWindowAsync(u32 hwnd, i32 cmd);
BOOL MEW4GAPI SubtractRect(RECT* out, const RECT* a, const RECT* b);
BOOL MEW4GAPI SwapMouseButton(BOOL swap);
BOOL MEW4GAPI SystemParametersInfoA(u32 action, u32 param, void* value, u32 winini);
BOOL MEW4GAPI SystemParametersInfoW(u32 action, u32 param, void* value, u32 winini);
BOOL MEW4GAPI TabbedTextOutA(u32 hdc, i32 x, i32 y, const char* text, i32 count,
                            i32 ntabs, const i32* tabs, i32 origin);
i32 MEW4GAPI TabbedTextOutW(u32 hdc, i32 x, i32 y, const u16* text, i32 count,
                           i32 ntabs, const i32* tabs, i32 origin);
i32 MEW4GAPI ToAscii(u32 vk, u32 scan, const u8* state, u16* out, u32 flags);
i32 MEW4GAPI ToAsciiEx(u32 vk, u32 scan, const u8* state, u16* out, u32 flags,
                       u32 layout);
i32 MEW4GAPI ToUnicode(u32 vk, u32 scan, const u8* state, u16* buf, i32 cch, u32 flags);
i32 MEW4GAPI ToUnicodeEx(u32 vk, u32 scan, const u8* state, u16* buf, i32 cch,
                        u32 flags, u32 layout);
BOOL MEW4GAPI TrackMouseEvent(void* event);
u32 MEW4GAPI TrackPopupMenu(u32 hmenu, u32 flags, i32 x, i32 y, i32 reserved,
                             u32 hwnd, const RECT* rect);
u32 MEW4GAPI TrackPopupMenuEx(u32 hmenu, u32 flags, i32 x, i32 y, u32 hwnd, const void* para);
i32 MEW4GAPI TranslateAccelerator(u32 hwnd, u32 haccel, MSG* msg);
i32 MEW4GAPI TranslateAcceleratorA(u32 hwnd, u32 haccel, MSG* msg);
i32 MEW4GAPI TranslateAcceleratorW(u32 hwnd, u32 haccel, MSG* msg);
i32 MEW4GAPI TranslateMDISysAccel(u32 hwnd, MSG* msg);
extern "C" BOOL MEW4GAPI TranslateMessage(const MSG* msg);
BOOL MEW4GAPI UnhookWindowsHookEx(u32 hook);
extern "C" BOOL MEW4GAPI UnionRect(RECT* dst, const RECT* a, const RECT* b);
BOOL MEW4GAPI UnloadKeyboardLayout(u32 hkl);
BOOL MEW4GAPI UnpackDDElParam(u32 msg, u32 lparam, u32* lo, u32* hi);
extern "C" BOOL MEW4GAPI UnregisterClassA(const char* name, u32 inst);
extern "C" BOOL MEW4GAPI UnregisterClassW(const u16* name, u32 inst);
BOOL MEW4GAPI UnregisterDeviceNotification(void* handle);
BOOL MEW4GAPI UnregisterHotKey(u32 hwnd, i32 id);
BOOL MEW4GAPI UpdateLayeredWindow(u32 hwnd, u32 dst_dc, const POINT* dst, const SIZE* size,
                                  u32 src_dc, const POINT* src, u32 color_key, const void* blend,
                                  u32 flags);
extern "C" BOOL MEW4GAPI UpdateWindow(u32 hwnd);
BOOL MEW4GAPI ValidateRect(u32 hwnd, const RECT* rect);
i32 MEW4GAPI VkKeyScanA(char ch);
i32 MEW4GAPI VkKeyScanExA(char ch, u32 layout);
i32 MEW4GAPI VkKeyScanExW(u16 ch, u32 layout);
i32 MEW4GAPI VkKeyScanW(u16 ch);
u32 MEW4GAPI WaitForInputIdle(u32 process, u32 ms);
BOOL MEW4GAPI WaitMessage(void);
BOOL MEW4GAPI WinHelpA(u32 hwnd, const char* file, u32 cmd, u32 data);
BOOL MEW4GAPI WinHelpW(u32 hwnd, const u16* file, u32 cmd, u32 data);
extern "C" u32 MEW4GAPI WindowFromDC(u32 hdc);
u32 MEW4GAPI WindowFromPoint(POINT pt);
void apply_cursor_clip(Window* w);
void apply_cursor_shape(u32 cursor);
void apply_cursor_visibility(void);
void mark_cursor_visibility_dirty(void);
void flush_cursor_visibility(void);
void apply_display_mode_client_size(bool active, i32 mode_w, i32 mode_h);
void apply_queued_key_state(const MSG& msg);
i32 client_extent(i32 outer, i32 first, i32 last);
i32 client_x(const Window* w);
i32 client_y(const Window* w);
void cursor_add_clamped(i32 dx, i32 dy, i32 min_x, i32 min_y, i32 max_x,
                               i32 max_y, i32* out_x, i32* out_y);
void cursor_get_pos(i32* x, i32* y);
bool cursor_is_visible(void);
void cursor_set_pos(i32 x, i32 y);
u8 dik_from_scancode(SDL_Scancode sc);
u8 dik_from_sdl(SDL_Keycode key);
void disable_fullscreen_all(void);
void discard_messages(u32 hwnd, u32 thread);
void dispatch_sent_messages(void);
WindowClass* find_class_locked(const char* name);
Window* find_window_by_id(u32 id);
u32 foreground_window(void);
Window* game_window(void);
bool has_message(u32 filter_hwnd, u32 filter_min, u32 filter_max);
u32 icon_create(u32 bitmap, bool cursor);
IconObj_* icon_from_handle(u32 hicon);
void MEW4GAPI keybd_event(u8 vk, u8 scan, u32 flags, u32 extra);
bool layout_char_for_dik(u32 dik, const u8* state, u32* ch);
u32 layout_dik_to_vk(u32 dik);
void layout_refresh(void);
u32 layout_vk_to_char(u32 vk);
u32 layout_vk_to_dik(u32 vk, bool extended);
extern "C" u32 load_icon_resource(u32 inst, u32 name_id, const char* name_str);
void mark_generic_modifier_pressed(u32 side);
u32 menu_create(void);
MenuObj* menu_from_handle(u32 hmenu);
i32 menu_index(MenuObj* m, u32 item, u32 flags);
bool menu_info_has_string_(u32 mask, u32 type);
bool message_matches(const QueuedMsg* qm, u32 thread_id, u32 filter_hwnd, u32 filter_min,
                            u32 filter_max);
void MEW4GAPI mouse_event(u32 flags, i32 dx, i32 dy, u32 data, u32 extra);
void mouse_host_to_guest(Window* w, float* x, float* y);
u32 mouse_message_keys(void);
void msg_init(void);
bool peek_message(MSG* out, u32 filter_hwnd, u32 filter_min, u32 filter_max);
bool pop_message(MSG* out, u32 filter_hwnd, u32 filter_min, u32 filter_max);
void post_message(u32 hwnd, u32 msg, u32 wp, u32 lp);
void purge_queued_messages(u32 hwnd, u32 msg);
void post_thread_message(u32 thread_id, u32 msg, u32 wp, u32 lp);
extern "C" void purge_window_props(u32 hwnd);
void queue_message(u32 target_thread, u32 hwnd, u32 msg, u32 wp, u32 lp);
void raw_emit_key(u32 vk, u8 dik, bool down);
void raw_emit_mouse_button(u16 flags);
void raw_emit_mouse_move(i32 dx, i32 dy);
void raw_emit_mouse_wheel(i32 delta, bool horizontal);
bool raw_legacy_suppressed(u32 type);
bool raw_registered(u32 type);
void record_input_time(u32 tick);
void register_standard_classes(void);
void register_window(Window* w);
void release_cursor_clip(Window* w);
u32 scan_from_vk(u32 vk);
u32 sdl_event_tick(u64 timestamp_ns);
extern "C" u32 send_message_impl(u32 hwnd, u32 msg, u32 wp, u32 lp,
                             bool has_timeout, u32 timeout_ms, bool* timed_out);
void set_double_click_time(u32 ms);
u32 side_vk_from_scan(u32 dik);
void sync_all_windows(void);
void sync_cursor_from_host(Window* w);
void sync_generic_modifier(u8* table, u32 side);
void unpin_raw_message(const MSG& msg);
void unregister_window(Window* w);
void update_mouse_mode(void);
void user32_push_input_event(u32 kind, u32 ofs, u32 data, u32 time);
void user32_queue_keyboard_hook(i32 id, u32 wp, u32 lp,
                                       const KBDLLHOOKSTRUCT_* ll,
                                       u32 fallback_thread);
usize utf8_encode_codepoint(u32 cp, char* out, usize cap);
u32 vk_from_sdl(SDL_Keycode key);
u32 vk_state_from_sdl(SDL_Keycode key);
void warp_cursor(i32 x, i32 y);
RECT window_frame(u32 style);
RECT window_frame(const Window* w);
Window* window_from_handle(u32 hwnd);
bool window_fullscreen_active(const Window* w);
u32 window_owner_thread(u32 hwnd);
void window_set_wined3d_fullscreen(Window* w, bool fullscreen);
extern "C" void user32_force_clear_dxvk_fullscreen(void* sdl);
void window_sync_border(void* sdl, u32 style);
void window_sync_window(Window* w);
i32 MEW4GCDECL wsprintfA(char* buf, const char* fmt, ...);
i32 MEW4GCDECL wsprintfW(u16* buf, const u16* fmt, ...);
i32 MEW4GAPI wvsprintfA(char* out, const char* fmt, void* arglist);
i32 MEW4GAPI wvsprintfW(u16* out, const u16* fmt, void* arglist);

