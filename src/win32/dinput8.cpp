#include "config.h"
#include "win32/dinput8.h"
#include "win32/win32.h"
#include "core/fp_state.h"
#include "core/log.h"
#include "core/time.h"
#include "win32/user32.h"
#include "bridge/gamepad.h"
#include "core/strings.h"
#include "core/sync.h"
#include "bridge/ui_bridge.h"
#include "module/module.h"

// Provided by thread.cpp. SetEventNotification events are signalled from the
// input queue (SDL thread) as well as from guest threads.
extern "C" BOOL MEW4GAPI SetEvent(u32 handle);



static const GUID IID_IDirectInput8A_ = {0xBF798030, 0x483A, 0x4DA2,
                                         {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
static const GUID IID_IDirectInput8W_ = {0xBF798031, 0x483A, 0x4DA2,
                                         {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
// Earlier builds of this runtime (and its fixtures) used this value for the
// ANSI IID instead of the real one, and accepted any IID at all. Keep
// accepting it so existing binaries still get an interface.
static const GUID IID_IDirectInput8A_legacy = {0xBF798030, 0x483A, 0x4DA2,
                                               {0x99, 0xBD, 0x48, 0x05, 0x87, 0x06, 0x12, 0x68}};
static const GUID GUID_SysKeyboard = {0x6F1D2B61, 0xD5A0, 0x11CF,
                                      {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID GUID_SysMouse = {0x6F1D2B60, 0xD5A0, 0x11CF,
                                   {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID GUID_SysJoystick = {0x6F1D2B70, 0xD5A0, 0x11CF,
                                      {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID GUID_XAxis = {0xA36D02E0, 0xC9F3, 0x11CF,
                                {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID GUID_YAxis = {0xA36D02E1, 0xC9F3, 0x11CF,
                                {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID GUID_ZAxis = {0xA36D02E2, 0xC9F3, 0x11CF,
                                {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID GUID_RxAxis = {0xA36D02F4, 0xC9F3, 0x11CF,
                                 {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID GUID_RyAxis = {0xA36D02F5, 0xC9F3, 0x11CF,
                                 {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID GUID_RzAxis = {0xA36D02E3, 0xC9F3, 0x11CF,
                                 {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
// Force-feedback effect GUIDs mapped onto SDL rumble.
static const GUID GUID_ConstantForce = {0x13541C20, 0x8E33, 0x11D0,
                                        {0x9A, 0xD0, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56}};
static const GUID GUID_RampForce = {0x13541C21, 0x8E33, 0x11D0,
                                    {0x9A, 0xD0, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56}};
static const GUID GUID_Square = {0x13541C22, 0x8E33, 0x11D0,
                                 {0x9A, 0xD0, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56}};
static const GUID GUID_Sine = {0x13541C23, 0x8E33, 0x11D0,
                               {0x9A, 0xD0, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56}};
static const GUID GUID_Triangle = {0x13541C24, 0x8E33, 0x11D0,
                                   {0x9A, 0xD0, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56}};
static const GUID GUID_SawtoothUp = {0x13541C25, 0x8E33, 0x11D0,
                                     {0x9A, 0xD0, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56}};
static const GUID GUID_SawtoothDown = {0x13541C26, 0x8E33, 0x11D0,
                                       {0x9A, 0xD0, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56}};
static const GUID CLSID_DirectInput8_ = {0x25E609E4, 0xB259, 0x11CF,
                                         {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID IID_IClassFactory_ = {0x00000001, 0x0000, 0x0000,
                                        {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

constexpr u32 DIENUM_STOP_ = 0;
constexpr u32 DIENUM_CONTINUE_ = 1;

// Windows WCHAR is 16-bit even when the host wchar_t is not.
template<typename Char> struct DIDEVICEINSTANCE_ {
    u32 dwSize;
    GUID guidInstance;
    GUID guidProduct;
    u32 dwDevType;
    Char tszInstanceName[260];
    Char tszProductName[260];
    GUID guidFFDriver;
    u16 wUsagePage;
    u16 wUsage;
};

using DIDEVICEINSTANCEA = DIDEVICEINSTANCE_<char>;
using DIDEVICEINSTANCEW = DIDEVICEINSTANCE_<u16>;

struct DIDEVCAPS {
    u32 dwSize;
    u32 dwFlags;
    u32 dwDevType;
    u32 dwAxes;
    u32 dwButtons;
    u32 dwPOVs;
    u32 dwFFSamplePeriod;
    u32 dwFFMinTimeResolution;
    u32 dwFirmwareRevision;
    u32 dwHardwareRevision;
    u32 dwFFDriverVersion;
};

template<typename Char> struct DIDEVICEOBJECTINSTANCE_ {
    u32 dwSize;
    GUID guidType;
    u32 dwOfs;
    u32 dwType;
    u32 dwFlags;
    Char tszName[260];
    u32 dwFFMaxForce;
    u32 dwFFForceResolution;
    u16 wCollectionNumber;
    u16 wDesignatorIndex;
    u16 wUsagePage;
    u16 wUsage;
    u32 dwDimension;
    u16 wExponent;
    u16 wReportId;
};

using DIDEVICEOBJECTINSTANCEA = DIDEVICEOBJECTINSTANCE_<char>;
using DIDEVICEOBJECTINSTANCEW = DIDEVICEOBJECTINSTANCE_<u16>;
static_assert(sizeof(DIDEVICEINSTANCEA) == 580 && sizeof(DIDEVICEINSTANCEW) == 1100,
              "DirectInput device instance layout");
static_assert(sizeof(DIDEVICEOBJECTINSTANCEA) == 316 && sizeof(DIDEVICEOBJECTINSTANCEW) == 576,
              "DirectInput object instance layout");

struct DIPROPHEADER {
    u32 dwSize;
    u32 dwHeaderSize;
    u32 dwObj;
    u32 dwHow;
};

struct DIPROPRANGE {
    DIPROPHEADER diph;
    i32 lMin;
    i32 lMax;
};

struct DIPROPDWORD {
    DIPROPHEADER diph;
    u32 dwData;
};

// DIDATAFORMAT as the 32-bit headers declare it. The guest installs one with
// SetDataFormat; dwDataSize is the size of the buffer it will hand to
// GetDeviceState, and rgodf is a guest pointer to the object table.
struct DIDATAFORMAT_ {
    u32 dwSize;
    u32 dwObjSize;
    u32 dwFlags;
    u32 dwDataSize;
    u32 dwNumObjs;
    u32 rgodf;
};

// One entry of a DIDATAFORMAT's object table, with the axis identity resolved
// so GetDeviceState can map every object by type instead of by fixed offsets.
struct FormatObject {
    u32 ofs;   // offset of the object inside the guest's state buffer
    u32 type;  // DIDFT_* with the instance number in the high byte
    u32 flags;
    u32 axis;  // 0..5 for DIDFT_AXIS (X,Y,Z,Rx,Ry,Rz), 0xffff otherwise
    u32 instance; // resolved button instance, including DIDFT_ANYINSTANCE
};

// A keyboard format describes every DIK slot, so the table has to hold 256
// objects (DIOBJECTDATAFORMAT is 16 bytes on 32-bit Windows).
constexpr u32 kMaxFormatObjects = 256;

// One buffered DirectInput transition. `ofs` is the standard device offset
// (DIK for a keyboard, DIMOFS_* for a mouse); the guest's own format offset is
// resolved when the event is reported.
struct DIBufferedEvent {
    u32 ofs;
    u32 data;
    u32 time;
    u32 sequence;
    // SendDeviceData supplies offsets that are already in the guest's format;
    // hardware input carries a standard offset that still has to be mapped.
    bool raw_ofs;
};
// Per-device queue depth. DIPROP_BUFFERSIZE caps a read, not the queue depth,
// so this only bounds how much input survives a guest that stops reading.
constexpr u32 kDeviceEventCap = 256;

struct DIJOYSTATE {
    i32 lX, lY, lZ, lRx, lRy, lRz;
    i32 rglSlider[2];
    u32 rgdwPOV[4];
    u8 rgbButtons[32];
};

constexpr u32 DI8DEVCLASS_ALL_ = 0;
constexpr u32 DI8DEVCLASS_DEVICE_ = 1;
constexpr u32 DI8DEVCLASS_POINTER_ = 2;
constexpr u32 DI8DEVCLASS_KEYBOARD_ = 3;
constexpr u32 DI8DEVCLASS_GAMECTRL_ = 4;
constexpr u32 DI8DEVTYPE_DEVICE_ = 0x11;
constexpr u32 DI8DEVTYPE_MOUSE_ = 0x12;
constexpr u32 DI8DEVTYPE_KEYBOARD_ = 0x13;
constexpr u32 DI8DEVTYPE_JOYSTICK_ = 0x14;
constexpr u32 DI8DEVTYPE_GAMEPAD_ = 0x15;
constexpr u32 DI8DEVTYPE_DRIVING_ = 0x16;
constexpr u32 DI8DEVTYPE_FLIGHT_ = 0x17;
constexpr u32 DI8DEVTYPE_1STPERSON_ = 0x18;
constexpr u32 DI8DEVTYPE_DEVICECTRL_ = 0x19;
constexpr u32 DI8DEVTYPE_SUPPLEMENTAL_ = 0x1C;

// DirectInput status codes (values from dinput.h).
constexpr u32 DI_NOTATTACHED_ = 1;             // S_FALSE
constexpr u32 DI_BUFFEROVERFLOW_ = 1;          // S_FALSE: events were dropped
constexpr u32 DIERR_DEVICENOTREG_ = 0x80040154; // REGDB_E_CLASSNOTREG
constexpr u32 DIERR_UNPLUGGED_ = 0x80040209;

static u32 device_type_for(u32 kind);
static GUID gamepad_guid_for_slot(u32 slot);
static bool gamepad_slot_from_guid(const GUID* guid, u32* out_slot);
static GUID device_guid_for(u32 kind, u32 slot = 0);
template<typename Char>
static void fill_device_instance(DIDEVICEINSTANCE_<Char>* inst, u32 kind, const char* product,
                                 u32 slot = 0);

constexpr i32 DI_OK_ = 0;
constexpr i32 DIERR_OBJECTNOTFOUND_ = (i32)0x80070002u; // ERROR_FILE_NOT_FOUND
constexpr i32 DIERR_INVALIDPARAM_ = (i32)0x80070057u;
constexpr i32 DIERR_ACQUIRED_ = (i32)0x8007000Du;
constexpr i32 DIERR_NOTACQUIRED_ = (i32)0x8007000Cu;
constexpr i32 DIERR_UNSUPPORTED_ = (i32)0x80004001u; // E_NOTIMPL
constexpr i32 E_NOINTERFACE_ = (i32)0x80004002u;
constexpr i32 CLASS_E_CLASSNOTAVAILABLE_ = (i32)0x80040111u;

// Guest buffered-event queue capacity (the per-device kDeviceEventCap): a
// DIPROP_BUFFERSIZE larger than this cannot be honoured.
constexpr u32 kInputBufferCap = 256;

// Byte layout of DIJOYSTATE: 6 LONG axes (24 bytes) + 2 LONG sliders (8 bytes)
// put the first POV at 32, and the 4 DWORD POVs (16 bytes) put rgbButtons at 48.
// Object offsets reported through EnumObjects/GetObjectInfo and buffered
// DIDEVICEOBJECTDATA.dwOfs must use these same byte offsets, otherwise a game
// reading the POV from the offset we report ends up reading slider data.
constexpr u32 kJoyPovOffset = 32;
constexpr u32 kJoyButtonBase = 48;

struct DInput8Object;
struct DIDeviceObject;
struct DIEffectObject;

using QueryInterfaceFn = i32(MEW4GAPI*)(void*, const GUID*, void**);
using RefFn = u32(MEW4GAPI*)(void*);
using ReleaseFn = u32(MEW4GAPI*)(void*);

struct DInput8Vtbl {
    QueryInterfaceFn QueryInterface;
    RefFn AddRef;
    ReleaseFn Release;
    i32(MEW4GAPI* CreateDevice)(void*, const GUID*, void**, void*);
    i32(MEW4GAPI* EnumDevices)(void*, u32, void*, void*, u32);
    i32(MEW4GAPI* GetDeviceStatus)(void*, const GUID*);
    i32(MEW4GAPI* RunControlPanel)(void*, u32, u32);
    i32(MEW4GAPI* Initialize)(void*, u32, u32);
    i32(MEW4GAPI* FindDevice)(void*, const GUID*, const u16*, GUID*);
    i32(MEW4GAPI* EnumDevicesBySemantics)(void*, const u16*, void*, void*, void*, u32);
    i32(MEW4GAPI* ConfigureDevices)(void*, void*, void*, u32, void*);
};

struct DIDeviceVtbl {
    QueryInterfaceFn QueryInterface;
    RefFn AddRef;
    ReleaseFn Release;
    i32(MEW4GAPI* GetCapabilities)(void*, void*);
    i32(MEW4GAPI* EnumObjects)(void*, void*, void*, u32);
    i32(MEW4GAPI* GetProperty)(void*, const GUID*, void*);
    i32(MEW4GAPI* SetProperty)(void*, const GUID*, const void*);
    i32(MEW4GAPI* Acquire)(void*);
    i32(MEW4GAPI* Unacquire)(void*);
    i32(MEW4GAPI* GetDeviceState)(void*, u32, void*);
    i32(MEW4GAPI* GetDeviceData)(void*, u32, void*, u32*, u32);
    i32(MEW4GAPI* SetDataFormat)(void*, const void*);
    i32(MEW4GAPI* SetEventNotification)(void*, u32);
    i32(MEW4GAPI* SetCooperativeLevel)(void*, u32, u32);
    i32(MEW4GAPI* GetObjectInfo)(void*, void*, u32, u32);
    i32(MEW4GAPI* GetDeviceInfo)(void*, void*);
    i32(MEW4GAPI* RunControlPanel)(void*, u32, u32);
    i32(MEW4GAPI* Initialize)(void*, u32, u32, const GUID*);
    i32(MEW4GAPI* CreateEffect)(void*, const GUID*, const void*, void**, void*);
    i32(MEW4GAPI* EnumEffects)(void*, void*, void*, u32);
    i32(MEW4GAPI* GetEffectInfo)(void*, void*, const GUID*);
    i32(MEW4GAPI* GetForceFeedbackState)(void*, u32*);
    i32(MEW4GAPI* SendForceFeedbackCommand)(void*, u32);
    i32(MEW4GAPI* EnumCreatedEffectObjects)(void*, void*, void*, u32);
    i32(MEW4GAPI* Escape)(void*, void*);
    i32(MEW4GAPI* Poll)(void*);
    i32(MEW4GAPI* SendDeviceData)(void*, u32, const void*, u32*, u32);
    i32(MEW4GAPI* EnumEffectsInFile)(void*, const u16*, void*, void*, u32);
    i32(MEW4GAPI* WriteEffectToFile)(void*, const u16*, u32, void*, u32);
    i32(MEW4GAPI* BuildActionMap)(void*, void*, const u16*, u32);
    i32(MEW4GAPI* SetActionMap)(void*, void*, const u16*, u32);
    i32(MEW4GAPI* GetImageInfo)(void*, void*);
};

struct DInput8View {
    const DInput8Vtbl* vtbl;
    DInput8Object* owner;
    bool wide;
};
struct DIDeviceView {
    const DIDeviceVtbl* vtbl;
    DIDeviceObject* owner;
    bool wide;
};
struct DInput8Object {
    DInput8View ansi, unicode;
    u32 refcount;
};

struct DIDeviceObject {
    DIDeviceView ansi, unicode;
    u32 refcount;
    u32 kind;     // 1 keyboard, 2 mouse, 3 gamepad
    u32 joy_slot; // 0..kGamepadMaxSlots-1 when kind == 3
    bool acquired;
    bool input_begun; // the first Acquire installed the input path
    i32 last_x;
    i32 last_y;
    u32 coop_hwnd;
    u32 coop_flags;
    u32 buffer_size;
    u32 event_handle; // SetEventNotification handle (0 = notifications off)
    // Axis mode and range selected by the guest. Defaults are DirectInput's:
    // a mouse is relative, every other device absolute, and axes are reported
    // over the hardware -32768..32767 span.
    // Axis mode and per-axis properties selected by the guest. Defaults are
    // DirectInput's: mouse relative, everything else absolute, -32768..32767.
    u32 axis_mode;          // DIPROPAXISMODE_ABS (0) / DIPROPAXISMODE_REL (1)
    bool axis_range_set[6]; // per-axis DIPROP_RANGE
    i32 axis_range_min[6];
    i32 axis_range_max[6];
    u32 axis_deadzone[6];   // 0..10000
    u32 axis_saturation[6]; // 0..10000
    u32 ff_gain;            // DIPROP_FFGAIN, 0..10000
    u32 autocenter;         // DIPROP_AUTOCENTER, 0 or 1
    u32 app_data_default;   // DIPROP_APPDATA for DIPH_DEVICE or ofs >= 256
    u32 app_data_by_ofs[256];
    bool abs_mouse_init;
    i32 abs_mouse_axes[3];  // accumulated X, Y, Z for buffered ABS mouse mode
    // Force feedback: effect objects created from this device and the actuator
    // state commanded through SendForceFeedbackCommand.
    DIEffectObject* effects;
    bool ff_actuators;
    bool ff_paused;
    bool have_last_axes;
    i32 last_axes[6]; // previous joystick axes, for relative mode
    bool have_js_buffered;
    u16 js_last_buttons;
    u32 js_last_pov;
    i32 js_last_axes[6];
    // Copy of the object table the guest's format describes, so a custom
    // layout is filled per object rather than as the standard c_dfDI* struct.
    FormatObject format_objects[kMaxFormatObjects];
    u32 format_object_count;
    // The descriptor the guest installed with SetDataFormat (all-zero until it
    // calls it). dwDataSize is what GetDeviceState has to be given: the state
    // is filled in the standard c_dfDI* layout, clipped to that size.
    DIDATAFORMAT_ data_format;
    // Buffered input for this device. Windows buffers per device, not per
    // device class: two keyboards (or two mice) each have their own queue, so
    // one reading must not consume the other's events, and unacquiring or
    // acquiring one must not flush the other. Offsets are the standard
    // device offsets; dwOfs is translated through data_format on read.
    DIBufferedEvent events[kDeviceEventCap];
    u32 event_head;
    u32 event_tail;
    u32 event_count;
    // Set when an event was dropped because the queue was full. Reported as
    // DI_BUFFEROVERFLOW on the next consuming read, like real DirectInput.
    bool event_overflow;
};

// Live devices, so the input queue can signal an IDirectInputDevice8
// SetEventNotification event as soon as buffered data exists. Devices are
// created and released on guest threads while the queue is filled from the SDL
// thread, hence the lock; handles are collected under it and signalled outside
// it, because SetEvent wakes guest threads that call back into this module.
constexpr u32 kMaxLiveDevices = 64;
static DIDeviceObject* g_live_devices[kMaxLiveDevices];
static mew4g_mutex_t g_live_devices_lock = MEW4G_MUTEX_INITIALIZER;

static void register_live_device(DIDeviceObject* dev) {
    mew4g_mutex_lock(&g_live_devices_lock);
    for (u32 i = 0; i < kMaxLiveDevices; i++) {
        if (!g_live_devices[i]) {
            g_live_devices[i] = dev;
            break;
        }
    }
    if (dev->kind == 2)
        user32_set_dinput_mouse(true);
    mew4g_mutex_unlock(&g_live_devices_lock);
}

static void sync_dinput_mouse_exclusive(void) {
    bool exclusive = false;
    mew4g_mutex_lock(&g_live_devices_lock);
    for (u32 i = 0; i < kMaxLiveDevices; i++) {
        DIDeviceObject* d = g_live_devices[i];
        if (d && d->kind == 2 && d->acquired && (d->coop_flags & 1u)) {
            exclusive = true;
            break;
        }
    }
    mew4g_mutex_unlock(&g_live_devices_lock);
    user32_set_dinput_mouse_exclusive(exclusive);
}

static void unregister_live_device(DIDeviceObject* dev) {
    bool was_mouse = dev->kind == 2;
    mew4g_mutex_lock(&g_live_devices_lock);
    for (u32 i = 0; i < kMaxLiveDevices; i++) {
        if (g_live_devices[i] == dev) {
            g_live_devices[i] = nullptr;
            break;
        }
    }
    if (was_mouse) {
        bool still_have_mouse = false;
        for (u32 i = 0; i < kMaxLiveDevices; i++) {
            if (g_live_devices[i] && g_live_devices[i]->kind == 2) {
                still_have_mouse = true;
                break;
            }
        }
        if (!still_have_mouse)
            user32_set_dinput_mouse(false);
    }
    mew4g_mutex_unlock(&g_live_devices_lock);
    if (was_mouse)
        sync_dinput_mouse_exclusive();
}

static u32 g_event_sequence = 1;

// dwSequence values increase with each event handed to a device.
static u32 next_event_sequence(void) {
    mew4g_mutex_lock(&g_live_devices_lock);
    u32 seq = g_event_sequence++;
    if (g_event_sequence == 0)
        g_event_sequence = 1;
    mew4g_mutex_unlock(&g_live_devices_lock);
    return seq;
}

// Caller holds g_live_devices_lock. Returns true if coalesced into an existing
// buffered event (no new entry added).
static bool device_push_event(DIDeviceObject* dev, u32 ofs, u32 data, u32 time,
                              bool raw_ofs = false) {
    // Coalesce consecutive relative mouse X/Y deltas so high-polling-rate mice
    // (1kHz-8kHz) do not overflow small DirectInput buffers (often 16-64 slots)
    // within a single frame. Never merge across button/wheel/injected events.
    if (dev->kind == 2 && dev->axis_mode == 1 && !raw_ofs && (ofs == 0 || ofs == 4) &&
        dev->event_count > 0) {
        u32 scan = dev->event_count < 2 ? dev->event_count : 2;
        for (u32 k = 1; k <= scan; k++) {
            u32 idx = (dev->event_tail + kDeviceEventCap - k) % kDeviceEventCap;
            DIBufferedEvent* prev = &dev->events[idx];
            if (prev->raw_ofs || (prev->ofs != 0 && prev->ofs != 4))
                break;
            if (prev->ofs == ofs) {
                i64 sum = (i64)(i32)prev->data + (i64)(i32)data;
                if (sum >= -2147483647ll - 1 && sum <= 2147483647ll) {
                    prev->data = (u32)(i32)sum;
                    prev->time = time;
                    return true;
                }
                break;
            }
        }
    }
    // DIPROP_BUFFERSIZE caps the device's hardware queue, not just one read.
    // Zero keeps the runtime's historical unbounded default.
    u32 cap = dev->buffer_size ? dev->buffer_size : kDeviceEventCap;
    if (cap > kDeviceEventCap)
        cap = kDeviceEventCap;
    if (dev->event_count >= cap) {
        // Drop the oldest event, as the hardware buffer does, and remember that
        // data was lost so GetDeviceData can answer DI_BUFFEROVERFLOW.
        dev->event_head = (dev->event_head + 1) % kDeviceEventCap;
        dev->event_count--;
        dev->event_overflow = true;
    }
    DIBufferedEvent* e = &dev->events[dev->event_tail];
    e->ofs = ofs;
    e->data = data;
    e->time = time;
    e->raw_ofs = raw_ofs;
    e->sequence = g_event_sequence++;
    if (g_event_sequence == 0)
        g_event_sequence = 1;
    dev->event_tail = (dev->event_tail + 1) % kDeviceEventCap;
    dev->event_count++;
    return false;
}

void dinput8_queue_event(u32 kind, u32 ofs, u32 data, u32 time) {
    if (kind != 1 && kind != 2)
        return; // gamepads use poll-diff buffering, not this queue
    u32 handles[kMaxLiveDevices];
    u32 count = 0;
    mew4g_mutex_lock(&g_live_devices_lock);
    for (u32 i = 0; i < kMaxLiveDevices; i++) {
        DIDeviceObject* dev = g_live_devices[i];
        // Only acquired devices receive input, as on Windows. A device that is
        // acquired later starts with an empty buffer instead of replaying
        // everything the guest did before it acquired.
        if (!dev || !dev->acquired || dev->kind != kind)
            continue;
        bool coalesced = device_push_event(dev, ofs, data, time);
        if (!coalesced && dev->event_handle)
            handles[count++] = dev->event_handle;
    }
    mew4g_mutex_unlock(&g_live_devices_lock);
    // Signalled outside the lock: SetEvent wakes guest threads that call
    // straight back into this module.
    for (u32 i = 0; i < count; i++)
        SetEvent(handles[i]);
}

static u32 g_next_object_id = 0;

template<usize N> static void set_di_name(char (&dst)[N], const char* name) {
    strncpy(dst, name ? name : "", N - 1);
    dst[N - 1] = 0;
}
template<usize N> static void set_di_name(u16 (&dst)[N], const char* name) {
    utf8_to_utf16(name ? name : "", -1, dst, (i32)N);
}

static DInput8Object* input_owner(void* self) { return ((DInput8View*)self)->owner; }
static DIDeviceObject* device_owner(void* self) { return ((DIDeviceView*)self)->owner; }
static const GUID IID_IUnknown_ = {0, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
static const GUID IID_Device8A = {0x54d41080, 0xdc15, 0x4833,
                                  {0xa4, 0x1b, 0x74, 0x8f, 0x73, 0xa3, 0x81, 0x79}};
static const GUID IID_Device8W = {0x54d41081, 0xdc15, 0x4833,
                                  {0xa4, 0x1b, 0x74, 0x8f, 0x73, 0xa3, 0x81, 0x79}};
static const GUID IID_DirectInputEffect = {0xe7e1f7c0, 0x88d2, 0x11d0,
                                           {0x9a, 0xd0, 0x00, 0xa0, 0xc9, 0xa0, 0x6e, 0x35}};
static bool guid_is(const GUID* a, const GUID& b) {
    return a && !memcmp(a, &b, sizeof(GUID));
}

static i32 MEW4GAPI di8_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out || !iid)
        return DIERR_INVALIDPARAM_;
    DInput8Object* obj = input_owner(self);
    *out = nullptr;
    if (guid_is(iid, IID_IUnknown_) || guid_is(iid, IID_IDirectInput8A_) ||
        guid_is(iid, IID_IDirectInput8A_legacy))
        *out = &obj->ansi;
    else if (guid_is(iid, IID_IDirectInput8W_))
        *out = &obj->unicode;
    else
        return E_NOINTERFACE_;
    __atomic_add_fetch(&obj->refcount, 1, __ATOMIC_RELAXED);
    return DI_OK_;
}

static u32 MEW4GAPI di8_AddRef(void* self) {
    return __atomic_add_fetch(&input_owner(self)->refcount, 1, __ATOMIC_RELAXED);
}

static u32 MEW4GAPI di8_Release(void* self) {
    DInput8Object* obj = input_owner(self);
    u32 rc = __atomic_sub_fetch(&obj->refcount, 1, __ATOMIC_ACQ_REL);
    if (rc == 0) {
        free(obj);
        return 0; // the count lives in the freed object: report a literal
    }
    return rc;
}

static i32 MEW4GAPI di8_CreateDevice(void* self, const GUID* guid, void** out, void* outer) {
    (void)outer;
    if (!out || !guid)
        return DIERR_INVALIDPARAM_;
    DIDeviceObject* dev = (DIDeviceObject*)calloc(1, sizeof(DIDeviceObject));
    extern const DIDeviceVtbl g_di_device_vtbl;
    if (!dev)
        return DIERR_UNSUPPORTED_;
    dev->ansi = {&g_di_device_vtbl, dev, false};
    dev->unicode = {&g_di_device_vtbl, dev, true};
    dev->refcount = 1;
    u32 joy_slot = 0;
    if (!memcmp(guid, &GUID_SysKeyboard, sizeof(GUID))) {
        dev->kind = 1;
    } else if (!memcmp(guid, &GUID_SysMouse, sizeof(GUID))) {
        dev->kind = 2;
    } else if (gamepad_slot_from_guid(guid, &joy_slot)) {
        GamepadSnapshot gp;
        if (!gamepad_get_snapshot(joy_slot, &gp)) {
            free(dev);
            return DIERR_DEVICENOTREG_;
        }
        dev->kind = 3;
        dev->joy_slot = joy_slot;
    } else {
        free(dev);
        return DIERR_DEVICENOTREG_;
    }
    // DirectInput defaults: mouse relative, everything else absolute.
    dev->axis_mode = dev->kind == 2 ? 1u : 0u;
    for (u32 i = 0; i < 6; i++) {
        dev->axis_range_min[i] = -32768;
        dev->axis_range_max[i] = 32767;
        dev->axis_deadzone[i] = 0;
        dev->axis_saturation[i] = 10000;
    }
    dev->ff_gain = 10000;
    dev->autocenter = 1;
    dev->ff_actuators = true;
    LOG_DEBUG("dinput8: CreateDevice guid=%08x kind=%d", guid->Data1, dev->kind);
    register_live_device(dev);
    if (dev->kind == 2)
        user32_begin_relative_mouse();
    *out = ((DInput8View*)self)->wide ? (void*)&dev->unicode : (void*)&dev->ansi;
    g_next_object_id++;
    return DI_OK_;
}

template<typename Char>
static i32 enum_devices(u32 type, void* callback, void* ref, u32 flags) {
    if (!callback)
        return DIERR_INVALIDPARAM_;
    typedef i32(MEW4GAPI *EnumDevicesCb)(const DIDEVICEINSTANCE_<Char>*, void*);
    EnumDevicesCb cb = (EnumDevicesCb)(uptr)callback;
    GuestCallFp fp;
    // DIEDFL_ATTACHEDONLY is implied (everything reported here is attached)
    // and there are no aliases, phantoms or hidden devices, so the rest of the
    // dwFlags bits need no filtering. DIEDFL_FORCEFEEDBACK (0x100) does: only
    // the gamepad has actuators.
    bool ff_only = (flags & 0x00000100u) != 0; // DIEDFL_FORCEFEEDBACK
    bool want_kb = false, want_mouse = false, want_pad = false;
    switch (type) {
    case DI8DEVCLASS_ALL_:
        want_kb = want_mouse = want_pad = true;
        break;
    case DI8DEVCLASS_KEYBOARD_:
    case DI8DEVTYPE_KEYBOARD_:
        want_kb = true;
        break;
    case DI8DEVCLASS_POINTER_:
    case DI8DEVTYPE_MOUSE_:
        want_mouse = true;
        break;
    case DI8DEVCLASS_GAMECTRL_:
    case DI8DEVTYPE_JOYSTICK_:
    case DI8DEVTYPE_GAMEPAD_:
        want_pad = true;
        break;
    case DI8DEVCLASS_DEVICE_:
    case DI8DEVTYPE_DEVICE_:
    case DI8DEVTYPE_SUPPLEMENTAL_:
        // Supplemental devices are not reported by DirectInput at all.
        break;
    case DI8DEVTYPE_DRIVING_:
    case DI8DEVTYPE_FLIGHT_:
    case DI8DEVTYPE_1STPERSON_:
    case DI8DEVTYPE_DEVICECTRL_:
        // A game controller subtype: the pad reports DI8DEVTYPE_GAMEPAD, so no
        // device of this subtype exists and nothing matches.
        break;
    default:
        return DIERR_INVALIDPARAM_;
    }
    if (ff_only) {
        want_kb = false;
        want_mouse = false;
    }
    if (want_kb) {
        DIDEVICEINSTANCE_<Char> inst;
        fill_device_instance(&inst, 1, nullptr);
        if (cb(&inst, ref) == DIENUM_STOP_)
            return DI_OK_;
    }
    if (want_mouse) {
        DIDEVICEINSTANCE_<Char> inst;
        fill_device_instance(&inst, 2, nullptr);
        if (cb(&inst, ref) == DIENUM_STOP_)
            return DI_OK_;
    }
    if (want_pad) {
        // SDL gamepads are exposed to guests through XInput. Enumerating them
        // through DirectInput as well makes UE3 take its DirectInput joystick
        // path, which then never receives axes from this runtime; XInput is
        // the path the game actually uses for controller input. DirectInput
        // gamepad enumeration stays available for titles that need it.
        u32 found = 0;
        if (MEW4G_DINPUT_GAMEPAD) {
            for (u32 slot = 0; slot < kGamepadMaxSlots; slot++) {
                GamepadSnapshot gp;
                if (!gamepad_get_snapshot(slot, &gp))
                    continue;
                found++;
                DIDEVICEINSTANCE_<Char> inst;
                fill_device_instance(&inst, 3, gp.name, slot);
                if (cb(&inst, ref) == DIENUM_STOP_)
                    return DI_OK_;
            }
        }
        LOG_DEBUG("dinput8: EnumDevices type=%u gamepads=%u", type, found);
    }
    return DI_OK_;
}

static i32 MEW4GAPI di8_EnumDevices(void* self, u32 type, void* callback, void* ref,
                                    u32 flags) {
    return ((DInput8View*)self)->wide ? enum_devices<u16>(type, callback, ref, flags)
                                     : enum_devices<char>(type, callback, ref, flags);
}

static i32 MEW4GAPI di8_GetDeviceStatus(void* self, const GUID* guid) {
    (void)self;
    if (!guid)
        return DIERR_INVALIDPARAM_;
    LOG_DEBUG("dinput8: GetDeviceStatus(%08x)", guid->Data1);
    if (memcmp(guid, &GUID_SysKeyboard, sizeof(GUID)) == 0 ||
        memcmp(guid, &GUID_SysMouse, sizeof(GUID)) == 0)
        return DI_OK_;
    u32 joy_slot = 0;
    if (gamepad_slot_from_guid(guid, &joy_slot)) {
        GamepadSnapshot gp;
        return gamepad_get_snapshot(joy_slot, &gp) ? DI_OK_ : (i32)DI_NOTATTACHED_;
    }
    return (i32)DI_NOTATTACHED_;
}

static i32 MEW4GAPI di8_RunControlPanel(void* self, u32 hwnd, u32 flags) {
    (void)self; (void)hwnd; (void)flags;
    return DI_OK_;
}

static i32 MEW4GAPI di8_Initialize(void* self, u32 hinst, u32 version) {
    (void)self; (void)hinst; (void)version;
    return DI_OK_;
}

static i32 MEW4GAPI di8_FindDevice(void* self, const GUID* guid, const u16* name, GUID* out) {
    (void)self; (void)guid; (void)name; (void)out;
    return DIERR_UNSUPPORTED_;
}

static i32 MEW4GAPI di8_EnumDevicesBySemantics(void* self, const u16* user, void* action,
                                            void* callback, void* ref, u32 flags) {
    (void)self; (void)user; (void)action; (void)callback; (void)ref; (void)flags;
    return DI_OK_;
}

static i32 MEW4GAPI di8_ConfigureDevices(void* self, void* callback, void* ref, u32 flags,
                                       void* params) {
    (void)self; (void)callback; (void)ref; (void)flags; (void)params;
    return DI_OK_;
}

static const DInput8Vtbl g_di8_vtbl = {
    di8_QueryInterface, di8_AddRef, di8_Release, di8_CreateDevice, di8_EnumDevices,
    di8_GetDeviceStatus, di8_RunControlPanel, di8_Initialize, di8_FindDevice,
    di8_EnumDevicesBySemantics, di8_ConfigureDevices,
};

static i32 MEW4GAPI dev_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out || !iid)
        return DIERR_INVALIDPARAM_;
    DIDeviceObject* obj = device_owner(self);
    *out = nullptr;
    if (guid_is(iid, IID_IUnknown_) || guid_is(iid, IID_Device8A))
        *out = &obj->ansi;
    else if (guid_is(iid, IID_Device8W))
        *out = &obj->unicode;
    else
        return E_NOINTERFACE_;
    __atomic_add_fetch(&obj->refcount, 1, __ATOMIC_RELAXED);
    return DI_OK_;
}

static u32 MEW4GAPI dev_AddRef(void* self) {
    return __atomic_add_fetch(&device_owner(self)->refcount, 1, __ATOMIC_RELAXED);
}

static u32 MEW4GAPI dev_Release(void* self) {
    DIDeviceObject* obj = device_owner(self);
    u32 rc = __atomic_sub_fetch(&obj->refcount, 1, __ATOMIC_ACQ_REL);
    if (obj->kind == 3)
        LOG_DEBUG("dinput8: release joystick refcount=%d", (int)rc);
    if (rc == 0) {
        // Stop the input queue from signalling an event whose device is gone
        // and clear the DirectInput mouse flag atomically with the list update.
        unregister_live_device(obj);
        free(obj);
        return 0; // the count lives in the freed object: report a literal
    }
    return rc;
}

static u32 device_type_for(u32 kind) {
    if (kind == 1)
        return DI8DEVTYPE_KEYBOARD_;
    if (kind == 2)
        return DI8DEVTYPE_MOUSE_;
    return DI8DEVTYPE_GAMEPAD_;
}

static GUID gamepad_guid_for_slot(u32 slot) {
    GUID g = GUID_SysJoystick;
    g.Data1 += slot;
    return g;
}

static bool gamepad_slot_from_guid(const GUID* guid, u32* out_slot) {
    if (!guid)
        return false;
    for (u32 i = 0; i < kGamepadMaxSlots; i++) {
        GUID g = gamepad_guid_for_slot(i);
        if (!memcmp(guid, &g, sizeof(GUID))) {
            if (out_slot)
                *out_slot = i;
            return true;
        }
    }
    return false;
}

static GUID device_guid_for(u32 kind, u32 slot) {
    if (kind == 1)
        return GUID_SysKeyboard;
    if (kind == 2)
        return GUID_SysMouse;
    return gamepad_guid_for_slot(slot);
}

// The product GUID identifies what the device is, unlike the instance GUID that
// identifies this particular device. Leaving it GUID_NULL made every device
// look like the same product to callers that key on it.
static const GUID& product_guid_for(u32 kind) {
    static const GUID keyboard = {0x6F1D2B60, 0xDA0E, 0x11CF,
                                 {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
    static const GUID mouse = {0x6F1D2B61, 0xDA0E, 0x11CF,
                              {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
    // Standard DirectInput USB PIDVID GUID for Xbox 360 Controller (045E:028E).
    // Matches DIPROP_VIDPID and WMI Win32_PNPEntity so MSDN IsXInputDevice()
    // identifies the controller as XInput.
    static const GUID gamepad = {0x028E045E, 0x0000, 0x0000,
                                {0x00, 0x00, 0x50, 0x49, 0x44, 0x56, 0x49, 0x44}};
    return kind == 1 ? keyboard : kind == 2 ? mouse : gamepad;
}

template<typename Char>
static void fill_device_instance(DIDEVICEINSTANCE_<Char>* inst, u32 kind, const char* product,
                                 u32 slot) {
    if (!inst)
        return;
    memset(inst, 0, sizeof(*inst));
    inst->dwSize = sizeof(*inst);
    inst->guidInstance = device_guid_for(kind, slot);
    inst->guidProduct = product_guid_for(kind);
    inst->dwDevType = device_type_for(kind);
    const char* name = kind == 1 ? "Keyboard" : kind == 2 ? "Mouse" : "Gamepad";
    set_di_name(inst->tszInstanceName, name);
    const char* prod = (kind == 3 && product && *product) ? product : name;
    set_di_name(inst->tszProductName, prod);
    inst->wUsagePage = 1;
    inst->wUsage = kind == 1 ? 6 : kind == 2 ? 2 : 5;
}

static i32 MEW4GAPI dev_GetCapabilities(void* self, void* caps) {
    DIDeviceObject* dev = device_owner(self);
    LOG_DEBUG("dinput8: GetCapabilities kind=%u caller=%08x", dev->kind,
              (u32)(uptr)__builtin_return_address(0));
    if (!caps)
        return DIERR_INVALIDPARAM_;
    DIDEVCAPS* c = (DIDEVCAPS*)caps;
    u32 out_size = c->dwSize;
    // Build the full structure locally and copy only what the guest's buffer
    // can hold: older headers declare a shorter DIDEVCAPS, and writing ours
    // past their dwSize would overrun the caller's stack.
    DIDEVCAPS caps_out;
    memset(&caps_out, 0, sizeof(caps_out));
    caps_out.dwSize = out_size ? out_size : sizeof(caps_out);
    caps_out.dwDevType = device_type_for(dev->kind);
    // Real DirectInput devices report DIDC_ATTACHED; engines check it before
    // they are willing to use a device.
    caps_out.dwFlags = 0x00000001; // DIDC_ATTACHED
    if (dev->kind == 3) {
        // SDL rumble drives a constant-force effect on the gamepad.
        caps_out.dwFlags |= 0x00000100;        // DIDC_FORCEFEEDBACK
        caps_out.dwFFSamplePeriod = 1000;      // 1 ms
        caps_out.dwFFMinTimeResolution = 1000; // 1 ms
    }
    if (dev->kind == 1) {
        caps_out.dwButtons = 256;
    } else if (dev->kind == 2) {
        caps_out.dwAxes = 3;
        caps_out.dwButtons = 8;
    } else {
        // Match the DirectInput description of an Xbox 360 controller, which
        // is what SDL presents to us and what UE3 expects: 5 axes (X, Y, Z,
        // Rx, Ry), 10 buttons and one POV. Extra axes make engines that
        // match known layouts reject the device entirely.
        caps_out.dwAxes = 5;
        caps_out.dwButtons = 10;
        caps_out.dwPOVs = 1;
    }
    u32 copy = out_size ? (out_size < sizeof(caps_out) ? out_size : sizeof(caps_out))
                        : sizeof(caps_out);
    memcpy(caps, &caps_out, copy);
    LOG_DEBUG("dinput8: caps kind=%u size=%u flags=%08x type=%08x axes=%u buttons=%u povs=%u",
              dev->kind, caps_out.dwSize, caps_out.dwFlags, caps_out.dwDevType,
              caps_out.dwAxes, caps_out.dwButtons, caps_out.dwPOVs);
    return DI_OK_;
}

static const GUID GUID_Button_ = {0xA36D02F0, 0xC9F3, 0x11CF,
                                  {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
// DirectInput's GUID_Key; keyboard objects use GUID_Key rather than GUID_Button
// so callers that distinguish mouse buttons (dwOfs >= 12) from keys by guidType
// do not apply mouse-button offset math to keyboard scan codes.
static const GUID GUID_Key_ = {0x55728220, 0xD33C, 0x11CF,
                               {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
// DirectInput's GUID_POV; a hat switch is neither an axis nor a button, and
// games that identify objects by guidType look for this exact value.
static const GUID GUID_POV_ = {0xA36D02F2, 0xC9F3, 0x11CF,
                               {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};

// DirectInput property identifiers arrive as GUIDs, but this build of the
// engine passes the MAKEDIPROP() value itself; diprop_id() handles both.
constexpr u32 kDipropInstanceName_ = 13;
constexpr u32 kDipropProductName_ = 14;
constexpr u32 kDipropKeyName_ = 20;
constexpr u32 kDipropScanCode_ = 23;
constexpr u32 kDipHowOffset_ = 1; // DIPH_BYOFFSET
constexpr u32 kDipHowId_ = 2;     // DIPH_BYID

// Resolve a DIPROPHEADER/DIDEVICEOBJECTINSTANCE object selector to the device
// offset used by GetDeviceData and the object enumerations.
static u32 object_offset(u32 kind, u32 obj, u32 how) {
    if (how != kDipHowId_)
        return obj & 0xffff;
    u32 type = obj & 0xff;
    u32 instance = (obj >> 8) & 0xffff;
    if (type & 0x03) // DIDFT_AXIS / DIDFT_RELAXIS / DIDFT_ABSAXIS
        return instance * 4;
    if (type & 0x0c) // DIDFT_BUTTON / DIDFT_PSHBUTTON / DIDFT_TGLBUTTON
        return kind == 3 ? kJoyButtonBase + instance : (kind == 2 ? 12 + instance : instance);
    if (type & 0x10) // DIDFT_POV
        return kJoyPovOffset;
    return obj & 0xff;
}

// Resolve a DIPROPHEADER selector to an axis index (0..5), or 0xffffffffu for
// DIPH_DEVICE (apply to all axes) / invalid.
static u32 prop_axis_index(u32 kind, const DIPROPHEADER* h) {
    if (h->dwHow == 0) // DIPH_DEVICE
        return 0xffffffffu;
    u32 ofs = object_offset(kind, h->dwObj, h->dwHow);
    if ((ofs & 3u) == 0 && ofs < 24)
        return ofs / 4;
    return 6; // not an axis
}

static u32 device_app_data_for(const DIDeviceObject* dev, u32 std_ofs) {
    if (std_ofs < 256 && dev->app_data_by_ofs[std_ofs])
        return dev->app_data_by_ofs[std_ofs];
    return dev->app_data_default;
}

// Object instance number for a device offset, used to fill the INSTANCE part
// of DIDEVICEOBJECTINSTANCE.dwType. Engines that remember dwType from
// EnumObjects and later resolve the name with DIPH_BYID get instance 0 for
// every key without it, so every binding came back as the name of DIK 0.
static u32 object_instance(u32 kind, u32 ofs) {
    if (kind == 2) {
        if (ofs % 4 == 0 && ofs < 12)
            return ofs / 4; // X/Y/Z axes
        return ofs >= 12 ? ofs - 12 : 0;
    }
    if (kind == 3) {
        if (ofs % 4 == 0 && ofs < 24)
            return ofs / 4; // X/Y/Z/Rx/Ry/Rz axes
        if (ofs == kJoyPovOffset)
            return 0; // POV
        return ofs >= kJoyButtonBase ? ofs - kJoyButtonBase : 0;
    }
    return ofs & 0xff; // keyboard: the instance is the DIK scan code
}

static void device_object_name(u32 kind, u32 ofs, char* out, usize cap) {
    out[0] = 0;
    static const char* axes[6] = {"X Axis", "Y Axis", "Z Axis", "X Rotation",
                                  "Y Rotation", "Z Rotation"};
    if (kind == 1) {
        char tmp[32];
        const char* name = user32_key_name_from_scan(ofs & 0xff, tmp, sizeof(tmp));
        if (name && name[0])
            snprintf(out, cap, "%s", name);
        else
            snprintf(out, cap, "Key %u", (unsigned)(ofs & 0xff));
        return;
    }
    if (kind == 2) {
        // Mouse buttons start at the DIMOUSESTATE base offset 12: the left
        // button is offset 12 and DirectInput calls it "Button 0", so naming
        // the raw offset reported "Button 12" in the controls screen.
        // Offsets below 12 are the axes, named exactly as EnumObjects names
        // them.
        if (ofs % 4 == 0 && ofs < 12)
            snprintf(out, cap, "%s", axes[ofs / 4]);
        else if (ofs >= 12)
            snprintf(out, cap, "Button %u", (unsigned)(ofs - 12));
        else
            snprintf(out, cap, "Object %u", (unsigned)ofs);
        return;
    }
    if (ofs % 4 == 0 && ofs < 24)
        snprintf(out, cap, "%s", axes[ofs / 4]);
    else if (ofs == kJoyPovOffset)
        snprintf(out, cap, "POV");
    else if (ofs >= kJoyButtonBase)
        snprintf(out, cap, "Button %u", (unsigned)(ofs - kJoyButtonBase));
    else
        snprintf(out, cap, "Object %u", (unsigned)ofs);
}

// DIPROPSTRING: DIPROPHEADER followed by a WCHAR buffer.
static bool set_string_property(void* data, const char* text) {
    DIPROPHEADER* h = (DIPROPHEADER*)data;
    if (h->dwSize < sizeof(DIPROPHEADER) + 2)
        return false;
    u32 chars = (h->dwSize - sizeof(DIPROPHEADER)) / 2;
    utf8_to_utf16(text ? text : "", -1, (u16*)((u8*)data + sizeof(DIPROPHEADER)), chars);
    return true;
}

template<typename Char>
static i32 enum_objects(DIDeviceObject* dev, void* cb, void* ref, u32 flags) {
    if (!cb)
        return DIERR_INVALIDPARAM_;
    typedef i32(MEW4GAPI *EnumObjectsCb)(const DIDEVICEOBJECTINSTANCE_<Char>*, void*);
    EnumObjectsCb callback = (EnumObjectsCb)(uptr)cb;
    GuestCallFp fp;
    u32 type_mask = flags & 0xff; // DIDFT_ALL == 0 -> match everything
    bool want_axes = type_mask == 0 || (type_mask & 0x03) != 0;
    bool want_buttons = type_mask == 0 || (type_mask & 0x0c) != 0;
    bool want_pov = type_mask == 0 || (type_mask & 0x10) != 0;
    struct AxisDesc { const GUID* guid; u32 ofs; const char* name; };
    AxisDesc axes[6] = {
        {&GUID_XAxis, 0, "X Axis"},  {&GUID_YAxis, 4, "Y Axis"},
        {&GUID_ZAxis, 8, "Z Axis"},  {&GUID_RxAxis, 12, "X Rotation"},
        {&GUID_RyAxis, 16, "Y Rotation"}, {&GUID_RzAxis, 20, "Z Rotation"},
    };
    u32 axis_count = want_axes ? (dev->kind == 3 ? 5 : (dev->kind == 2 ? 3 : 0)) : 0;
    for (u32 i = 0; i < axis_count; i++) {
        DIDEVICEOBJECTINSTANCE_<Char> obj;
        memset(&obj, 0, sizeof(obj));
        obj.dwSize = sizeof(obj);
        obj.guidType = *axes[i].guid;
        obj.dwOfs = axes[i].ofs;
        obj.dwType = 3u | (i << 8); // DIDFT_AXIS | DIDFT_MAKEINSTANCE(i)
        set_di_name(obj.tszName, axes[i].name);
        if (callback(&obj, ref) == DIENUM_STOP_)
            return DI_OK_;
    }
    u32 buttons = want_buttons ? (dev->kind == 1 ? 256 : dev->kind == 2 ? 8 : 10) : 0;
    for (u32 i = 0; i < buttons; i++) {
        DIDEVICEOBJECTINSTANCE_<Char> obj;
        memset(&obj, 0, sizeof(obj));
        obj.dwSize = sizeof(obj);
        obj.guidType = dev->kind == 1 ? GUID_Key_ : GUID_Button_;
        if (dev->kind == 1) {
            // A keyboard enumerates one object per key on the layout, with
            // dwOfs set to the DIK scan code. Scancodes with no key behind
            // them are not objects at all.
            char tmp[32];
            const char* name = user32_key_name_from_scan(i, tmp, sizeof(tmp));
            if (!name || !name[0])
                continue;
            obj.dwOfs = i;
            set_di_name(obj.tszName, name);
        } else {
            char name[32];
            snprintf(name, sizeof(name), "Button %u", i);
            obj.dwOfs = dev->kind == 3 ? kJoyButtonBase + i : 12 + i;
            set_di_name(obj.tszName, name);
        }
        obj.dwType = 0x0cu | (i << 8); // DIDFT_BUTTON | DIDFT_MAKEINSTANCE(i)
        if (callback(&obj, ref) == DIENUM_STOP_)
            return DI_OK_;
    }
    if (dev->kind == 3 && want_pov) {
        DIDEVICEOBJECTINSTANCE_<Char> obj;
        memset(&obj, 0, sizeof(obj));
        obj.dwSize = sizeof(obj);
        obj.dwOfs = kJoyPovOffset;
        obj.dwType = 0x10; // DIDFT_POV
        obj.guidType = GUID_POV_;
        set_di_name(obj.tszName, "POV");
        if (callback(&obj, ref) == DIENUM_STOP_)
            return DI_OK_;
    }
    return DI_OK_;
}

static i32 MEW4GAPI dev_EnumObjects(void* self, void* cb, void* ref, u32 flags) {
    DIDeviceObject* dev = device_owner(self);
    return ((DIDeviceView*)self)->wide ? enum_objects<u16>(dev, cb, ref, flags)
                                      : enum_objects<char>(dev, cb, ref, flags);
}

// Property identifiers may arrive either as a GUID pointer or, as this
// build of the engine does for DIPROP_BUFFERSIZE, as the property id itself
// (DIPROP_BUFFERSIZE.Data1 == 1) cast to REFGUID. Never dereference a small
// value.
static u32 diprop_id(const GUID* guid) {
    uptr v = (uptr)guid;
    if (v < 0x10000)
        return (u32)v;
    if (!is_guest_range(guid, sizeof(GUID)))
        return 0;
    return guid->Data1;
}

static i32 MEW4GAPI dev_GetProperty(void* self, const GUID* guid, void* data) {
    DIDeviceObject* dev = device_owner(self);
    u32 id = diprop_id(guid);
    if (!data)
        return DIERR_INVALIDPARAM_;
    DIPROPHEADER* h = (DIPROPHEADER*)data;
    if (h->dwSize < sizeof(DIPROPHEADER))
        return DIERR_INVALIDPARAM_;

    switch (id) {
    case 1: { // DIPROP_BUFFERSIZE
        DIPROPDWORD* p = (DIPROPDWORD*)data;
        if (p->diph.dwSize >= sizeof(DIPROPDWORD))
            p->dwData = dev->buffer_size; // 0 until the game enables buffering
        return DI_OK_;
    }
    case 2: { // DIPROP_AXISMODE
        // The mode the guest selected (or the per-device default). Reporting a
        // fixed value while SetProperty silently ignored the request made the
        // property lie about the data GetDeviceState returns.
        DIPROPDWORD* p = (DIPROPDWORD*)data;
        if (p->diph.dwSize >= sizeof(DIPROPDWORD))
            p->dwData = dev->axis_mode;
        return DI_OK_;
    }
    case 3: { // DIPROP_GRANULARITY
        DIPROPDWORD* p = (DIPROPDWORD*)data;
        if (p->diph.dwSize >= sizeof(DIPROPDWORD))
            p->dwData = 1;
        return DI_OK_;
    }
    case 4: { // DIPROP_RANGE: the span the axes are reported in
        u32 ax = prop_axis_index(dev->kind, h);
        if (ax == 6)
            return DIERR_OBJECTNOTFOUND_;
        u32 idx = ax < 6 ? ax : 0;
        if (h->dwSize >= sizeof(DIPROPRANGE)) {
            DIPROPRANGE* r = (DIPROPRANGE*)data;
            r->lMin = dev->axis_range_min[idx];
            r->lMax = dev->axis_range_max[idx];
        } else if (h->dwSize >= sizeof(DIPROPDWORD)) {
            ((DIPROPDWORD*)data)->dwData = 0;
        }
        return DI_OK_;
    }
    case 18:  // DIPROP_PHYSICALRANGE
    case 19: { // DIPROP_LOGICALRANGE
        // Hardware limits of the axis; these do not follow DIPROP_RANGE.
        if (h->dwSize >= sizeof(DIPROPRANGE)) {
            DIPROPRANGE* r = (DIPROPRANGE*)data;
            r->lMin = -32768;
            r->lMax = 32767;
        } else if (h->dwSize >= sizeof(DIPROPDWORD)) {
            ((DIPROPDWORD*)data)->dwData = 0;
        }
        return DI_OK_;
    }
    case 5: { // DIPROP_DEADZONE
        u32 ax = prop_axis_index(dev->kind, h);
        if (ax == 6)
            return DIERR_OBJECTNOTFOUND_;
        u32 idx = ax < 6 ? ax : 0;
        DIPROPDWORD* p = (DIPROPDWORD*)data;
        if (p->diph.dwSize >= sizeof(DIPROPDWORD))
            p->dwData = dev->axis_deadzone[idx];
        return DI_OK_;
    }
    case 6: { // DIPROP_SATURATION
        u32 ax = prop_axis_index(dev->kind, h);
        if (ax == 6)
            return DIERR_OBJECTNOTFOUND_;
        u32 idx = ax < 6 ? ax : 0;
        DIPROPDWORD* p = (DIPROPDWORD*)data;
        if (p->diph.dwSize >= sizeof(DIPROPDWORD))
            p->dwData = dev->axis_saturation[idx];
        return DI_OK_;
    }
    case 7: { // DIPROP_FFGAIN
        DIPROPDWORD* p = (DIPROPDWORD*)data;
        if (p->diph.dwSize >= sizeof(DIPROPDWORD))
            p->dwData = dev->ff_gain;
        return DI_OK_;
    }
    case 8:   // DIPROP_FFLOAD
    case 10: { // DIPROP_CALIBRATIONMODE
        DIPROPDWORD* p = (DIPROPDWORD*)data;
        if (p->diph.dwSize >= sizeof(DIPROPDWORD))
            p->dwData = 0;
        return DI_OK_;
    }
    case 9: { // DIPROP_AUTOCENTER
        DIPROPDWORD* p = (DIPROPDWORD*)data;
        if (p->diph.dwSize >= sizeof(DIPROPDWORD))
            p->dwData = dev->autocenter;
        return DI_OK_;
    }
    case 13: // DIPROP_INSTANCENAME
    case 14: // DIPROP_PRODUCTNAME
    case 16: { // DIPROP_GETPORTDISPLAYNAME
        const char* name = dev->kind == 1 ? "Keyboard"
                         : dev->kind == 2 ? "Mouse" : "Gamepad";
        GamepadSnapshot gp;
        if (dev->kind == 3 && gamepad_get_snapshot(dev->joy_slot, &gp))
            name = gp.name;
        if (set_string_property(data, name))
            return DI_OK_;
        return DIERR_INVALIDPARAM_;
    }
    case 15: { // DIPROP_JOYSTICKID
        DIPROPDWORD* p = (DIPROPDWORD*)data;
        if (p->diph.dwSize >= sizeof(DIPROPDWORD))
            p->dwData = dev->kind == 3 ? dev->joy_slot : 0;
        return DI_OK_;
    }
    case 20: { // DIPROP_KEYNAME
        // Chrome Engine resolves every binding through this property with
        // DIPH_BYOFFSET; the wide string is what the controls screen shows.
        u32 ofs = object_offset(dev->kind, h->dwObj, h->dwHow);
        char name[64];
        device_object_name(dev->kind, ofs, name, sizeof(name));
        if (set_string_property(data, name))
            return DI_OK_;
        return DIERR_INVALIDPARAM_;
    }
    case 23: { // DIPROP_SCANCODE
        DIPROPDWORD* p = (DIPROPDWORD*)data;
        if (p->diph.dwSize >= sizeof(DIPROPDWORD))
            p->dwData = object_offset(dev->kind, h->dwObj, h->dwHow);
        return DI_OK_;
    }
    case 12: { // DIPROP_GUIDANDPATH (DIPROPGUIDANDPATH: header + GUID + WCHAR[MAX_PATH])
        if (h->dwSize < sizeof(DIPROPHEADER) + sizeof(GUID) + 2)
            return DIERR_INVALIDPARAM_;
        char path_buf[96];
        const char* path = dev->kind == 1 ? "\\\\?\\mew4g-keyboard"
                         : dev->kind == 2 ? "\\\\?\\mew4g-mouse"
                                          : (snprintf(path_buf, sizeof(path_buf),
                                                      "\\\\?\\HID#VID_045E&PID_028E&IG_%02u#{4d1e55b2-f16f-11cf-88cb-001111000030}",
                                                      dev->joy_slot),
                                             path_buf);
        GUID g = device_guid_for(dev->kind, dev->joy_slot);
        u8* dst = (u8*)data;
        memcpy(dst + sizeof(DIPROPHEADER), &g, sizeof(GUID));
        u32 chars = (h->dwSize - sizeof(DIPROPHEADER) - sizeof(GUID)) / 2;
        utf8_to_utf16(path, -1, (u16*)(dst + sizeof(DIPROPHEADER) + sizeof(GUID)), chars);
        return DI_OK_;
    }
    case 22: { // DIPROP_APPDATA (DIPROPPOINTER)
        if (h->dwSize >= sizeof(DIPROPHEADER) + sizeof(u32)) {
            u32 val = dev->app_data_default;
            if (h->dwHow != 0) {
                u32 ofs = object_offset(dev->kind, h->dwObj, h->dwHow);
                if (ofs < 256)
                    val = dev->app_data_by_ofs[ofs];
            }
            *(u32*)((u8*)data + sizeof(DIPROPHEADER)) = val;
        }
        return DI_OK_;
    }
    case 24: { // DIPROP_VIDPID (LOWORD = VID, HIWORD = PID)
        DIPROPDWORD* p = (DIPROPDWORD*)data;
        if (p->diph.dwSize >= sizeof(DIPROPDWORD)) {
            // Report Xbox 360 Controller VID/PID (045E:028E) for the gamepad.
            p->dwData = dev->kind == 3 ? 0x028E045Eu
                      : dev->kind == 2 ? 0x0002045Eu
                                       : 0x0001045Eu;
        }
        return DI_OK_;
    }
    case 25: // DIPROP_USERNAME
    case 26: { // DIPROP_TYPENAME
        const char* name = id == 25 ? "" : (dev->kind == 1 ? "Keyboard"
                         : dev->kind == 2 ? "Mouse" : "Joystick");
        if (set_string_property(data, name))
            return DI_OK_;
        return DIERR_INVALIDPARAM_;
    }
    default:
        return DIERR_UNSUPPORTED_;
    }
}

static i32 MEW4GAPI dev_SetProperty(void* self, const GUID* guid, const void* data) {
    DIDeviceObject* dev = device_owner(self);
    if (!dev || !data)
        return DIERR_INVALIDPARAM_;
    if (dev->acquired)
        return DIERR_ACQUIRED_;
    const DIPROPHEADER* h = (const DIPROPHEADER*)data;
    if (h->dwSize < sizeof(DIPROPHEADER) || h->dwHeaderSize < sizeof(DIPROPHEADER))
        return DIERR_INVALIDPARAM_;

    switch (diprop_id(guid)) {
    case 1: { // DIPROP_BUFFERSIZE: how many events one GetDeviceData may return (0 disables)
        const DIPROPDWORD* p = (const DIPROPDWORD*)data;
        if (p->diph.dwSize < sizeof(DIPROPDWORD))
            return DIERR_INVALIDPARAM_;
        // The events live in the shared guest queue; a larger buffer cannot be
        // honoured, so store the size we can actually deliver. Update and trim
        // under g_live_devices_lock so dinput8_queue_event sees a consistent cap.
        u32 new_size = p->dwData > kInputBufferCap ? kInputBufferCap : p->dwData;
        mew4g_mutex_lock(&g_live_devices_lock);
        dev->buffer_size = new_size;
        if (new_size && dev->event_count > new_size) {
            while (dev->event_count > new_size) {
                dev->event_head = (dev->event_head + 1) % kDeviceEventCap;
                dev->event_count--;
                dev->event_overflow = true;
            }
        }
        mew4g_mutex_unlock(&g_live_devices_lock);
        return DI_OK_;
    }
    case 2: { // DIPROP_AXISMODE
        const DIPROPDWORD* p = (const DIPROPDWORD*)data;
        if (p->diph.dwSize < sizeof(DIPROPDWORD) || p->dwData > 1)
            return DIERR_INVALIDPARAM_;
        mew4g_mutex_lock(&g_live_devices_lock);
        dev->axis_mode = p->dwData;
        mew4g_mutex_unlock(&g_live_devices_lock);
        LOG_DEBUG("dinput8: axis mode kind=%u -> %u", dev->kind, p->dwData);
        return DI_OK_;
    }
    case 4: { // DIPROP_RANGE
        const DIPROPRANGE* r = (const DIPROPRANGE*)data;
        if (r->diph.dwSize < sizeof(DIPROPRANGE) || r->lMin >= r->lMax)
            return DIERR_INVALIDPARAM_;
        u32 ax = prop_axis_index(dev->kind, h);
        if (ax == 6)
            return DIERR_OBJECTNOTFOUND_;
        u32 first = ax < 6 ? ax : 0;
        u32 last = ax < 6 ? ax + 1 : 6;
        for (u32 i = first; i < last; i++) {
            dev->axis_range_min[i] = r->lMin;
            dev->axis_range_max[i] = r->lMax;
            dev->axis_range_set[i] = true;
        }
        return DI_OK_;
    }
    case 5: { // DIPROP_DEADZONE
        const DIPROPDWORD* p = (const DIPROPDWORD*)data;
        if (p->diph.dwSize < sizeof(DIPROPDWORD) || p->dwData > 10000)
            return DIERR_INVALIDPARAM_;
        u32 ax = prop_axis_index(dev->kind, h);
        if (ax == 6)
            return DIERR_OBJECTNOTFOUND_;
        u32 first = ax < 6 ? ax : 0;
        u32 last = ax < 6 ? ax + 1 : 6;
        for (u32 i = first; i < last; i++)
            dev->axis_deadzone[i] = p->dwData;
        return DI_OK_;
    }
    case 6: { // DIPROP_SATURATION
        const DIPROPDWORD* p = (const DIPROPDWORD*)data;
        if (p->diph.dwSize < sizeof(DIPROPDWORD) || p->dwData > 10000)
            return DIERR_INVALIDPARAM_;
        u32 ax = prop_axis_index(dev->kind, h);
        if (ax == 6)
            return DIERR_OBJECTNOTFOUND_;
        u32 first = ax < 6 ? ax : 0;
        u32 last = ax < 6 ? ax + 1 : 6;
        for (u32 i = first; i < last; i++)
            dev->axis_saturation[i] = p->dwData;
        return DI_OK_;
    }
    case 7: { // DIPROP_FFGAIN
        const DIPROPDWORD* p = (const DIPROPDWORD*)data;
        if (p->diph.dwSize < sizeof(DIPROPDWORD) || p->dwData > 10000)
            return DIERR_INVALIDPARAM_;
        dev->ff_gain = p->dwData;
        return DI_OK_;
    }
    case 9: { // DIPROP_AUTOCENTER
        const DIPROPDWORD* p = (const DIPROPDWORD*)data;
        if (p->diph.dwSize < sizeof(DIPROPDWORD) || p->dwData > 1)
            return DIERR_INVALIDPARAM_;
        dev->autocenter = p->dwData;
        return DI_OK_;
    }
    case 22: { // DIPROP_APPDATA (DIPROPPOINTER)
        if (h->dwSize >= sizeof(DIPROPHEADER) + sizeof(u32)) {
            u32 val = *(const u32*)((const u8*)data + sizeof(DIPROPHEADER));
            if (h->dwHow == 0) {
                dev->app_data_default = val;
                for (u32 i = 0; i < 256; i++)
                    dev->app_data_by_ofs[i] = val;
            } else {
                u32 ofs = object_offset(dev->kind, h->dwObj, h->dwHow);
                if (ofs < 256)
                    dev->app_data_by_ofs[ofs] = val;
                else
                    dev->app_data_default = val;
            }
        }
        return DI_OK_;
    }
    default:
        return DI_OK_;
    }
}

static i32 MEW4GAPI dev_Acquire(void* self) {
    DIDeviceObject* dev = device_owner(self);
    if (dev->kind == 3) {
        GamepadSnapshot gp;
        if (!gamepad_get_snapshot(dev->joy_slot, &gp))
            return DIERR_UNPLUGGED_;
    }
    // dinput8_queue_event reads this from the SDL thread under the live-device
    // lock, so check and publish the change under the same lock. Buffered input
    // is left alone: acquiring decides what is stored from now on, it does not
    // throw away what was already reported. UE3 pumps
    // Unacquire -> SetCooperativeLevel -> Acquire at the top of every
    // FViewport::UpdateInput, so flushing here would empty the buffer again on
    // every frame and the mouse would never deliver motion or buttons at all.
    bool already_acquired = false;
    bool begin_relative = false;
    mew4g_mutex_lock(&g_live_devices_lock);
    if (dev->acquired) {
        already_acquired = true;
    } else {
        dev->acquired = true;
        // Only the first acquisition sets up the mouse path. Doing it on every
        // acquire would drop the motion accumulated for GetDeviceState each time.
        if (dev->kind == 2 && !dev->input_begun) {
            dev->input_begun = true;
            begin_relative = true;
        }
    }
    mew4g_mutex_unlock(&g_live_devices_lock);
    // DirectInput answers S_FALSE (DI_NOEFFECT) when the device is already
    // acquired.
    if (already_acquired)
        return 1; // DI_NOEFFECT
    LOG_DEBUG("dinput8: acquired device kind=%u", dev->kind);
    if (begin_relative)
        user32_begin_relative_mouse();
    if (dev->kind == 2)
        sync_dinput_mouse_exclusive();
    return DI_OK_;
}

static i32 MEW4GAPI dev_Unacquire(void* self) {
    DIDeviceObject* dev = device_owner(self);
    // Unacquiring stops new events from being stored (dinput8_queue_event skips
    // unacquired devices) but keeps the ones already buffered, like the real
    // device: UE3 unacquires and reacquires within the same frame, so clearing
    // here would discard the whole frame's mouse input as well.
    bool was_acquired = false;
    mew4g_mutex_lock(&g_live_devices_lock);
    was_acquired = dev->acquired;
    dev->acquired = false;
    mew4g_mutex_unlock(&g_live_devices_lock);
    // Same DI_NOEFFECT answer as Acquire: unacquiring twice is a no-op, not an
    // error, and must not touch the input state a freshly acquired device owns.
    if (!was_acquired)
        return 1; // DI_NOEFFECT
    LOG_DEBUG("dinput8: unacquired device kind=%u", dev->kind);
    if (dev->kind == 2)
        sync_dinput_mouse_exclusive();
    return DI_OK_;
}

// Resolve which axis an object GUID names, so a custom format may order the
// axes however it likes. Falls back to the object's instance number.
static u32 format_axis_index(u32 guid_ptr, u32 instance) {
    if (guid_ptr && is_guest_range((const void*)(uptr)guid_ptr, sizeof(GUID))) {
        const GUID* g = (const GUID*)(uptr)guid_ptr;
        struct { u32 id; u32 index; } known[6] = {
            {GUID_XAxis.Data1, 0}, {GUID_YAxis.Data1, 1}, {GUID_ZAxis.Data1, 2},
            {GUID_RxAxis.Data1, 3}, {GUID_RyAxis.Data1, 4}, {GUID_RzAxis.Data1, 5},
        };
        for (u32 i = 0; i < 6; i++)
            if (g->Data1 == known[i].id)
                return known[i].index;
    }
    return instance < 6 ? instance : 0xffff;
}

// Map one object of the guest's DIDATAFORMAT onto the synthetic device state.
// `dik` is the 256-byte keyboard state, `buttons` the mouse/joystick buttons and
// `axes` the mouse/joystick axes already in the requested mode and range.
static void fill_custom_state(const DIDeviceObject* dev, u8* out, u32 size,
                              const u8* dik, const u8* buttons, const i32* axes,
                              u32 pov) {
    u32 pov_slot = 0;
    for (u32 i = 0; i < dev->format_object_count; i++) {
        const FormatObject& obj = dev->format_objects[i];
        u32 type = obj.type & 0xff;
        u32 instance = obj.instance;
        if (type & 0x03) { // DIDFT_AXIS: a LONG in the guest's buffer
            if (obj.ofs > size || size - obj.ofs < 4)
                continue;
            i32 value = (axes && obj.axis < 6) ? axes[obj.axis] : 0;
            memcpy(out + obj.ofs, &value, 4);
        } else if (type == 0x10) { // DIDFT_POV
            if (obj.ofs > size || size - obj.ofs < 4)
                continue;
            u32 val = (pov_slot == 0) ? pov : 0xffffffffu;
            pov_slot++;
            memcpy(out + obj.ofs, &val, 4);
        } else if (type & 0x0c) { // DIDFT_BUTTON: one BYTE
            if (obj.ofs >= size)
                continue;
            u8 pressed = 0;
            if (dev->kind == 1) {
                // Keyboard instances are DIK codes, including instance zero.
                pressed = dik && instance < 256 ? dik[instance] : 0;
            } else if (buttons) {
                u32 limit = dev->kind == 2 ? 5 : 32;
                pressed = instance < limit ? buttons[instance] : 0;
            }
            out[obj.ofs] = pressed ? 0x80 : 0;
        }
        // Sliders and types we have no source for stay zero.
    }
}

// Translate a standard device event offset (DIK scan code, or DIMOFS_* for a
// mouse) into the offset the guest's installed format assigns to that object.
// Buffered DIDEVICEOBJECTDATA.dwOfs has to describe the same bytes as the state
// buffer GetDeviceState fills, otherwise a game with a custom format reads the
// event at an offset its own structure does not have. Returns 0xffffffff when
// the format has no such object, in which case the transition is not part of
// the device's data and is skipped.
static u32 format_event_offset(const DIDeviceObject* dev, u32 std_ofs) {
    if (!dev->format_object_count)
        return std_ofs; // standard c_dfDI* layout: offsets already match
    if (dev->kind == 3) {
        if (std_ofs == kJoyPovOffset) {
            for (u32 i = 0; i < dev->format_object_count; i++) {
                if ((dev->format_objects[i].type & 0xff) & 0x10)
                    return dev->format_objects[i].ofs;
            }
            return 0xffffffffu;
        }
        bool is_axis = (std_ofs & 3) == 0 && std_ofs < 24;
        if (!is_axis && std_ofs < kJoyButtonBase)
            return 0xffffffffu;
        u32 wanted = is_axis ? std_ofs / 4 : std_ofs - kJoyButtonBase;
        for (u32 i = 0; i < dev->format_object_count; i++) {
            const FormatObject& obj = dev->format_objects[i];
            u32 type = obj.type & 0xff;
            if (is_axis ? ((type & 0x03) && obj.axis == wanted)
                        : ((type & 0x0c) && obj.instance == wanted))
                return obj.ofs;
        }
        return 0xffffffffu;
    }
    bool is_axis = dev->kind == 2 && std_ofs < 12;
    u32 wanted = dev->kind == 1 ? (std_ofs & 0xff)
                              : is_axis ? std_ofs / 4 : std_ofs - 12;
    for (u32 i = 0; i < dev->format_object_count; i++) {
        const FormatObject& obj = dev->format_objects[i];
        u32 type = obj.type & 0xff;
        if (is_axis ? ((type & 0x03) && obj.axis == wanted)
                    : ((type & 0x0c) && obj.instance == wanted))
            return obj.ofs;
    }
    return 0xffffffffu;
}

static i32 negate_axis16(i16 v) {
    return v == -32768 ? 32767 : -(i32)v;
}

// Map a hardware axis value (-32768..32767) through per-axis deadzone,
// saturation, and DIPROP_RANGE.
static i32 scale_axis(i32 value, i32 lo, i32 hi) {
    if (value < -32768)
        value = -32768;
    if (value > 32767)
        value = 32767;
    i64 span = (i64)hi - (i64)lo;
    return (i32)((i64)lo + ((i64)(value + 32768) * span) / 65535);
}

static i32 apply_axis_props(const DIDeviceObject* dev, u32 axis, i32 raw) {
    if (raw < -32768)
        raw = -32768;
    if (raw > 32767)
        raw = 32767;
    u32 dz = dev->axis_deadzone[axis];
    u32 sat = dev->axis_saturation[axis];
    i32 v = raw;
    if (dz > 0 || sat < 10000) {
        i64 mag = v < 0 ? -(i64)v : (i64)v;
        i64 dz_lim = (32767ll * (i64)dz) / 10000ll;
        i64 sat_lim = (32767ll * (i64)sat) / 10000ll;
        if (mag <= dz_lim) {
            v = 0;
        } else if (sat_lim <= dz_lim || mag >= sat_lim) {
            v = v < 0 ? -32768 : 32767;
        } else {
            i64 max_out = v < 0 ? 32768ll : 32767ll;
            i64 scaled = ((mag - dz_lim) * max_out) / (sat_lim - dz_lim);
            v = v < 0 ? -(i32)scaled : (i32)scaled;
        }
    }
    if (dev->axis_range_set[axis])
        return scale_axis(v, dev->axis_range_min[axis], dev->axis_range_max[axis]);
    return v;
}

// The gamepad snapshot carries XInput's d-pad bits (up 1, down 2, left 4,
// right 8). A DirectInput POV is hundredths of a degree clockwise from up, or
// 0xffffffff when centred. Deriving it from the bit values directly rotated
// right and down onto each other (right came back as left).
static u32 pov_from_dpad(u16 buttons) {
    switch (buttons & 0x000f) {
    case 0x0001: return 0;        // up
    case 0x0009: return 4500;     // up + right
    case 0x0008: return 9000;     // right
    case 0x000a: return 13500;    // down + right
    case 0x0002: return 18000;    // down
    case 0x0006: return 22500;    // down + left
    case 0x0004: return 27000;    // left
    case 0x0005: return 31500;    // up + left
    default: return 0xffffffffu;  // centred (or opposing directions)
    }
}

static i32 MEW4GAPI dev_GetDeviceState(void* self, u32 size, void* data) {
    DIDeviceObject* dev = device_owner(self);
    if (dev->kind == 3) {
        static int n = 0;
        if (n < 20) {
            LOG_DEBUG("dinput8: js GetDeviceState size=%u acquired=%d", size,
                      dev->acquired ? 1 : 0);
            n++;
        }
    }
    if (!dev->acquired)
        return DIERR_NOTACQUIRED_;
    if (!data)
        return DIERR_INVALIDPARAM_;
    // The buffer has to hold the format the guest installed, or the standard
    // c_dfDI* size for the device class when it never called SetDataFormat.
    // Writing the full layout regardless of `size` used to run past the end of
    // a custom (smaller) format buffer.
    if (dev->kind == 1) {
        u32 needed = dev->data_format.dwDataSize ? dev->data_format.dwDataSize : 256u;
        if (size < needed)
            return DIERR_INVALIDPARAM_;
        u8 state[256] = {};
        user32_snapshot_dik(state);
        if (dev->format_object_count) {
            // The guest's own object table decides where each key lands.
            memset(data, 0, size);
            fill_custom_state(dev, (u8*)data, size, state, nullptr, nullptr, 0);
        } else {
            memcpy(data, state, size < sizeof(state) ? size : sizeof(state));
        }
        return DI_OK_;
    }
    if (dev->kind == 2) {
        u32 needed = dev->data_format.dwDataSize ? dev->data_format.dwDataSize : 16u;
        if (size < needed)
            return DIERR_INVALIDPARAM_;
        i32 dx = 0, dy = 0, dz = 0;
        u8 buttons[5] = {};
        user32_take_mouse_delta(&dx, &dy, &dz, buttons);
        if (dev->axis_mode == 0) { // DIPROPAXISMODE_ABS
            // Absolute mode reports where the pointer is, not how far it
            // moved. The deltas are still consumed so switching back to
            // relative does not replay motion accumulated in the meantime.
            user32_get_mouse(&dx, &dy, nullptr);
        }
        // DIMOUSESTATE is 16 bytes (three axes, four buttons) and
        // DIMOUSESTATE2 is 20 (eight buttons): build the fuller layout and
        // copy only what the guest's buffer can hold.
        if (dev->format_object_count) {
            i32 axes[6] = {dx, dy, dz, 0, 0, 0};
            memset(data, 0, size);
            fill_custom_state(dev, (u8*)data, size, nullptr, buttons, axes, 0);
            return DI_OK_;
        }
        u8 state[20] = {};
        memcpy(state + 0, &dx, 4);
        memcpy(state + 4, &dy, 4);
        memcpy(state + 8, &dz, 4);
        for (u32 i = 0; i < 5; i++)
            state[12 + i] = buttons[i] ? 0x80 : 0;
        memcpy(data, state, size < sizeof(state) ? size : sizeof(state));
        return DI_OK_;
    }
    if (dev->kind == 3) {
        u32 needed = dev->data_format.dwDataSize ? dev->data_format.dwDataSize
                                                 : (u32)sizeof(DIJOYSTATE);
        if (size < needed)
            return DIERR_INVALIDPARAM_;
        GamepadSnapshot gp;
        if (!gamepad_get_snapshot(dev->joy_slot, &gp))
            return DIERR_UNPLUGGED_;
        // Fill a local state so a format shorter than DIJOYSTATE (a custom
        // axis-only descriptor) cannot be written past the end of its buffer.
        DIJOYSTATE state;
        memset(&state, 0, sizeof(state));
        DIJOYSTATE* js = &state;
        // Map the SDL gamepad snapshot onto the DirectInput joystick layout.
        {
            u16 buttons = gp.buttons;
            js->lX = gp.lx;
            js->lY = negate_axis16(gp.ly);
            // Match Windows Xbox 360 DirectInput 5-axis convention: left
            // trigger drives +Z and right trigger drives -Z.
            js->lZ = ((i32)gp.left_trigger - (i32)gp.right_trigger) * 128;
            js->lRx = gp.rx;
            js->lRy = negate_axis16(gp.ry);
            js->lRz = 0;
            js->rgbButtons[0] = (buttons & 0x1000) ? 0x80 : 0;
            js->rgbButtons[1] = (buttons & 0x2000) ? 0x80 : 0;
            js->rgbButtons[2] = (buttons & 0x4000) ? 0x80 : 0;
            js->rgbButtons[3] = (buttons & 0x8000) ? 0x80 : 0;
            js->rgbButtons[4] = (buttons & 0x0100) ? 0x80 : 0;
            js->rgbButtons[5] = (buttons & 0x0200) ? 0x80 : 0;
            js->rgbButtons[6] = (buttons & 0x0020) ? 0x80 : 0;
            js->rgbButtons[7] = (buttons & 0x0010) ? 0x80 : 0;
            js->rgbButtons[8] = (buttons & 0x0040) ? 0x80 : 0;
            js->rgbButtons[9] = (buttons & 0x0080) ? 0x80 : 0;
            u32 pov = pov_from_dpad(buttons);
            js->rgdwPOV[0] = pov;
            js->rgdwPOV[1] = 0xffffffffu;
            js->rgdwPOV[2] = 0xffffffffu;
            js->rgdwPOV[3] = 0xffffffffu;
        }
        // Honour the axis mode and range the guest selected: a relative device
        // reports the change since the previous call, and DIPROP_RANGE maps
        // the hardware -32768..32767 span onto the requested one.
        i32 axes[6] = {js->lX, js->lY, js->lZ, js->lRx, js->lRy, js->lRz};
        for (u32 i = 0; i < 6; i++) {
            i32 raw = axes[i];
            if (dev->axis_mode == 1) // DIPROPAXISMODE_REL
                axes[i] = dev->have_last_axes ? raw - dev->last_axes[i] : 0;
            else
                axes[i] = apply_axis_props(dev, i, raw);
            dev->last_axes[i] = raw;
        }
        dev->have_last_axes = true;
        js->lX = axes[0];
        js->lY = axes[1];
        js->lZ = axes[2];
        js->lRx = axes[3];
        js->lRy = axes[4];
        js->lRz = axes[5];
        if (dev->format_object_count) {
            memset(data, 0, size);
            fill_custom_state(dev, (u8*)data, size, nullptr, js->rgbButtons, axes,
                              js->rgdwPOV[0]);
        } else {
            memset(data, 0, size);
            memcpy(data, js, size < sizeof(*js) ? size : sizeof(*js));
        }
        return DI_OK_;
    }
    return DIERR_INVALIDPARAM_;
}

// DIDEVICEOBJECTDATA as the 32-bit Windows headers declare it.
struct DIDEVICEOBJECTDATA_ {
    u32 dwOfs;
    u32 dwData;
    u32 dwTime;
    u32 dwSequence;
    u32 uAppData;
};

static i32 MEW4GAPI dev_GetDeviceData(void* self, u32 size, void* data, u32* count,
                                    u32 flags) {
    DIDeviceObject* dev = device_owner(self);
    if (dev->kind == 3) {
        static int n = 0;
        if (n < 10) {
            LOG_DEBUG("dinput8: js GetDeviceData size=%u acquired=%d", size,
                      dev->acquired ? 1 : 0);
            n++;
        }
    }
    if (!dev->acquired)
        return DIERR_NOTACQUIRED_;
    if (!count || (flags & ~1u))
        return DIERR_INVALIDPARAM_;
    if (size == 0)
        size = sizeof(DIDEVICEOBJECTDATA_);
    else if (size != 16 && size != sizeof(DIDEVICEOBJECTDATA_))
        return DIERR_INVALIDPARAM_;
    bool peek = (flags & 1) != 0; // DIGDD_PEEK
    if (dev->kind == 3) {
        // First drain any events injected via SendDeviceData; if none are
        // queued, synthesize DIDEVICEOBJECTDATA from gamepad snapshot diffs.
        mew4g_mutex_lock(&g_live_devices_lock);
        bool have_injected = dev->event_count > 0;
        mew4g_mutex_unlock(&g_live_devices_lock);
        if (!have_injected) {
            GamepadSnapshot gp;
            if (!gamepad_get_snapshot(dev->joy_slot, &gp))
                return DIERR_UNPLUGGED_;
            i32 raw_axes[6] = {
                gp.lx, negate_axis16(gp.ly),
                ((i32)gp.left_trigger - (i32)gp.right_trigger) * 128,
                gp.rx, negate_axis16(gp.ry), 0,
            };
            u16 b = gp.buttons;
            u32 pov = pov_from_dpad(b);
            // Capture the initial baseline on the first read without emitting
            // bogus transitions for idle buttons/axes.
            if (!dev->have_js_buffered) {
                if (!peek) {
                    dev->have_js_buffered = true;
                    dev->js_last_buttons = b;
                    dev->js_last_pov = pov;
                    for (u32 i = 0; i < 6; i++)
                        dev->js_last_axes[i] = raw_axes[i];
                }
                *count = 0;
                return DI_OK_;
            }
            i32 axes[6];
            for (u32 i = 0; i < 6; i++) {
                if (dev->axis_mode == 1)
                    axes[i] = raw_axes[i] - dev->js_last_axes[i];
                else
                    axes[i] = apply_axis_props(dev, i, raw_axes[i]);
            }
            struct Ev { u32 std_ofs; u32 fmt_ofs; u32 val; } evs[24];
            u32 nev = 0;
            // btn_bit[i] is the same XInput bit that GetDeviceState maps to
            // rgbButtons[i], so the matching buffered event offset is 48 + i.
            static const u16 btn_bit[10] = {0x1000, 0x2000, 0x4000, 0x8000, 0x0100,
                                            0x0200, 0x0020, 0x0010, 0x0040, 0x0080};
            for (u32 i = 0; i < 10 && nev < 24; i++) {
                bool was = (dev->js_last_buttons & btn_bit[i]) != 0;
                bool is = (b & btn_bit[i]) != 0;
                if (was != is) {
                    u32 std_ofs = kJoyButtonBase + i;
                    u32 fmt_ofs = format_event_offset(dev, std_ofs);
                    if (fmt_ofs != 0xffffffffu) {
                        evs[nev].std_ofs = std_ofs;
                        evs[nev].fmt_ofs = fmt_ofs;
                        evs[nev].val = is ? 0x80 : 0;
                        nev++;
                    }
                }
            }
            if (pov != dev->js_last_pov) {
                u32 fmt_ofs = format_event_offset(dev, kJoyPovOffset);
                if (nev < 24 && fmt_ofs != 0xffffffffu) {
                    evs[nev].std_ofs = kJoyPovOffset;
                    evs[nev].fmt_ofs = fmt_ofs;
                    evs[nev].val = pov;
                    nev++;
                }
            }
            for (u32 i = 0; i < 5 && nev < 24; i++) {
                if (raw_axes[i] != dev->js_last_axes[i] &&
                    (dev->axis_mode == 1 ? axes[i] != 0 : true)) {
                    u32 std_ofs = i * 4;
                    u32 fmt_ofs = format_event_offset(dev, std_ofs);
                    if (fmt_ofs != 0xffffffffu) {
                        evs[nev].std_ofs = std_ofs;
                        evs[nev].fmt_ofs = fmt_ofs;
                        evs[nev].val = (u32)axes[i];
                        nev++;
                    }
                }
            }
            u32 max = *count;
            if (max == 0)
                return DI_OK_;
            if (data && dev->buffer_size && max > dev->buffer_size)
                max = dev->buffer_size;
            u32 n = nev < max ? nev : max;
            if (!peek) {
                for (u32 i = 0; i < n; i++) {
                    u32 ofs = evs[i].std_ofs;
                    if (ofs >= kJoyButtonBase && ofs < kJoyButtonBase + 10) {
                        u16 bit = btn_bit[ofs - kJoyButtonBase];
                        if (evs[i].val)
                            dev->js_last_buttons |= bit;
                        else
                            dev->js_last_buttons = (u16)(dev->js_last_buttons & ~bit);
                    } else if (ofs == kJoyPovOffset) {
                        dev->js_last_pov = evs[i].val;
                    } else if ((ofs & 3) == 0 && ofs < 24) {
                        dev->js_last_axes[ofs / 4] = raw_axes[ofs / 4];
                    }
                }
            }
            if (data) {
                u8* out = (u8*)data;
                u32 now = (u32)time_get_tick_count64();
                u32 peek_seq = 0;
                if (peek) {
                    mew4g_mutex_lock(&g_live_devices_lock);
                    peek_seq = g_event_sequence;
                    mew4g_mutex_unlock(&g_live_devices_lock);
                }
                for (u32 i = 0; i < n; i++) {
                    DIDEVICEOBJECTDATA_ e = {};
                    e.dwOfs = evs[i].fmt_ofs;
                    e.dwData = evs[i].val;
                    e.dwTime = now;
                    e.uAppData = device_app_data_for(dev, evs[i].std_ofs);
                    if (peek) {
                        e.dwSequence = peek_seq++;
                        if (peek_seq == 0)
                            peek_seq = 1;
                    } else {
                        e.dwSequence = next_event_sequence();
                    }
                    u32 copy = size < sizeof(e) ? size : sizeof(e);
                    memcpy(out + (usize)i * size, &e, copy);
                }
            }
            *count = n;
            return DI_OK_;
        }
    }
    u32 max = *count;
    if (max == 0)
        return DI_OK_;
    // DIPROP_BUFFERSIZE caps how many events a single read returns when
    // copying into a guest buffer; flushing with data == nullptr honours *count.
    if (data && dev->buffer_size && max > dev->buffer_size)
        max = dev->buffer_size;
    u32 n = 0;
    u32 first_ofs = 0;
    bool overflow = false;
    u8* out = (u8*)data;
    // Read this device's own buffer. Two devices of the same class never share
    // a queue, so draining one leaves the other's events intact.
    i32 abs_axes[3] = {};
    bool mouse_abs = (dev->kind == 2 && dev->axis_mode == 0);
    if (mouse_abs && !dev->abs_mouse_init) {
        i32 mx = 0, my = 0;
        user32_get_mouse(&mx, &my, nullptr);
        mew4g_mutex_lock(&g_live_devices_lock);
        if (!dev->abs_mouse_init) {
            dev->abs_mouse_axes[0] = mx;
            dev->abs_mouse_axes[1] = my;
            dev->abs_mouse_axes[2] = 0;
            dev->abs_mouse_init = true;
        }
        mew4g_mutex_unlock(&g_live_devices_lock);
    }
    mew4g_mutex_lock(&g_live_devices_lock);
    if (mouse_abs)
        memcpy(abs_axes, dev->abs_mouse_axes, sizeof(abs_axes));
    u32 consumed = 0;
    u32 pos = dev->event_head;
    while (consumed < dev->event_count && n < max) {
        const DIBufferedEvent& src = dev->events[pos];
        pos = (pos + 1) % kDeviceEventCap;
        consumed++;
        u32 ofs = src.raw_ofs ? src.ofs : format_event_offset(dev, src.ofs);
        if (ofs == 0xffffffffu)
            continue; // the guest's format does not describe this object
        if (!n)
            first_ofs = ofs;
        u32 ev_data = src.data;
        if (mouse_abs && !src.raw_ofs && (src.ofs == 0 || src.ofs == 4 || src.ofs == 8)) {
            u32 ax = src.ofs / 4;
            abs_axes[ax] += (i32)src.data;
            ev_data = (u32)abs_axes[ax];
        }
        if (out) {
            DIDEVICEOBJECTDATA_ e = {};
            e.dwOfs = ofs;
            e.dwData = ev_data;
            // The tick at which the input happened, not the tick at which the guest
            // happened to drain the queue.
            e.dwTime = src.time;
            e.dwSequence = src.sequence;
            e.uAppData = device_app_data_for(dev, src.ofs);
            u32 copy = size < sizeof(e) ? size : sizeof(e);
            memcpy(out + (usize)n * size, &e, copy);
        }
        n++;
    }
    if (!peek) {
        // A peek must leave the device buffer untouched, including its overflow
        // state, so the following consuming read still sees everything.
        dev->event_head = pos;
        dev->event_count -= consumed;
        overflow = dev->event_overflow;
        dev->event_overflow = false;
        if (mouse_abs)
            memcpy(dev->abs_mouse_axes, abs_axes, sizeof(abs_axes));
    }
    mew4g_mutex_unlock(&g_live_devices_lock);
    if (n && dev->kind == 2) {
        static u32 logged = 0;
        if (logged < 200) {
            LOG_DEBUG("dinput8: mouse events n=%u ofs=%u", n, first_ofs);
            logged++;
        }
    }
    *count = n;
    // Events were dropped before the guest read them, so tell it the buffer
    // overflowed rather than silently losing input (DI_BUFFEROVERFLOW, S_FALSE).
    return overflow ? (i32)DI_BUFFEROVERFLOW_ : DI_OK_;
}

static i32 MEW4GAPI dev_SetDataFormat(void* self, const void* format) {
    DIDeviceObject* dev = device_owner(self);
    if (!dev || !format)
        return DIERR_INVALIDPARAM_;
    // Several titles adjust the format between reads while the device stays
    // acquired; the runtime applies the new descriptor immediately.
    // Some titles hand DirectInput a placeholder (not a real descriptor). The
    // format itself is unusable, but the call still succeeds: the device keeps
    // the standard c_dfDI* layout that GetDeviceState falls back to when the
    // descriptor holds no per-object table.
    if (!is_guest_range(format, sizeof(DIDATAFORMAT_))) {
        LOG_DEBUG("dinput8: SetDataFormat unreadable descriptor %p", format);
        mew4g_mutex_lock(&g_live_devices_lock);
        memset(&dev->data_format, 0, sizeof(dev->data_format));
        dev->format_object_count = 0;
        mew4g_mutex_unlock(&g_live_devices_lock);
        return DI_OK_;
    }
    const DIDATAFORMAT_* f = (const DIDATAFORMAT_*)format;
    // A descriptor too small to be a DIDATAFORMAT, or one that asks for no
    // state at all, is not usable by GetDeviceState.
    if (f->dwSize < sizeof(DIDATAFORMAT_) || f->dwDataSize == 0 ||
        f->dwDataSize > 4096)
        return DIERR_INVALIDPARAM_;
    FormatObject parsed[kMaxFormatObjects];
    u32 parsed_count = 0;
    if (f->dwNumObjs && f->rgodf) {
        u32 obj_size = f->dwObjSize ? f->dwObjSize : 16;
        u32 count = f->dwNumObjs;
        if (count > kMaxFormatObjects)
            count = kMaxFormatObjects;
        if (obj_size < 16 ||
            !is_guest_range((const void*)(uptr)f->rgodf, (usize)count * obj_size)) {
            // The buffer size is still usable; only the per-object layout is
            // lost, so GetDeviceState falls back to the standard c_dfDI* fill.
            LOG_DEBUG("dinput8: SetDataFormat unreadable object table objs=%u",
                      f->dwNumObjs);
        } else {
            const u8* p = (const u8*)(uptr)f->rgodf;
            // Reserve explicit button and axis instances before assigning
            // wildcard objects, so a mixed format cannot collide.
            bool used_buttons[256] = {};
            bool used_axes[6] = {};
            for (u32 i = 0; i < count; i++) {
                u32 guid_ptr = 0, type = 0;
                memcpy(&guid_ptr, p + (usize)i * obj_size + 0, 4);
                memcpy(&type, p + (usize)i * obj_size + 8, 4);
                u32 instance = (type >> 8) & 0xffff;
                // Exclude both DX8 (0xffff) and DX7 (0x00ff) DIDFT_ANYINSTANCE.
                if ((type & 0x0c) && instance < 256 && instance != 0x00ff)
                    used_buttons[instance] = true;
                if (type & 0x03) {
                    u32 ax = format_axis_index(guid_ptr, instance);
                    if (ax < 6)
                        used_axes[ax] = true;
                }
            }
            u32 next_button = 0;
            u32 next_axis = 0;
            for (u32 i = 0; i < count; i++) {
                const u8* e = p + (usize)i * obj_size;
                u32 guid_ptr = 0, ofs = 0, type = 0, flags = 0;
                memcpy(&guid_ptr, e + 0, 4);
                memcpy(&ofs, e + 4, 4);
                memcpy(&type, e + 8, 4);
                memcpy(&flags, e + 12, 4);
                FormatObject& o = parsed[i];
                o.ofs = ofs;
                o.type = type;
                o.flags = flags;
                o.instance = (type >> 8) & 0xffff;
                if ((type & 0x0c) && (o.instance == 0xffff || o.instance == 0x00ff)) {
                    while (next_button < 256 && used_buttons[next_button])
                        next_button++;
                    o.instance = next_button;
                    if (next_button < 256)
                        used_buttons[next_button++] = true;
                }
                if (type & 0x03) {
                    u32 ax = format_axis_index(guid_ptr, (type >> 8) & 0xffff);
                    if (ax == 0xffff && (o.instance == 0xffff || o.instance == 0x00ff)) {
                        while (next_axis < 6 && used_axes[next_axis])
                            next_axis++;
                        if (next_axis < 6) {
                            ax = next_axis;
                            used_axes[next_axis++] = true;
                        }
                    }
                    o.axis = ax;
                } else {
                    o.axis = 0xffff;
                }
            }
            parsed_count = count;
        }
    }
    mew4g_mutex_lock(&g_live_devices_lock);
    dev->data_format = *f;
    if (parsed_count)
        memcpy(dev->format_objects, parsed, parsed_count * sizeof(FormatObject));
    dev->format_object_count = parsed_count;
    mew4g_mutex_unlock(&g_live_devices_lock);
    LOG_DEBUG("dinput8: SetDataFormat kind=%u dataSize=%u objs=%u flags=%08x",
              dev->kind, f->dwDataSize, f->dwNumObjs, f->dwFlags);
    return DI_OK_;
}

static i32 MEW4GAPI dev_SetEventNotification(void* self, u32 event) {
    DIDeviceObject* dev = device_owner(self);
    if (!dev)
        return DIERR_INVALIDPARAM_;
    // The handle is signalled from dinput8_queue_event every time a buffered
    // event for this device is stored, which is what the API is for: games wait
    // on it instead of polling GetDeviceData. Published under the lock the SDL
    // thread uses when it collects handles, so it cannot observe a stale (or
    // zero) handle.
    mew4g_mutex_lock(&g_live_devices_lock);
    dev->event_handle = event;
    u32 pending = dev->event_count;
    mew4g_mutex_unlock(&g_live_devices_lock);
    // Events may have been queued before the device was armed, or while no
    // handle was installed; signal immediately so the next wait returns at once.
    if (event && pending)
        SetEvent(event);
    LOG_DEBUG("dinput8: SetEventNotification kind=%u event=%08x pending=%u",
              dev->kind, event, pending);
    return DI_OK_;
}

static i32 MEW4GAPI dev_SetCooperativeLevel(void* self, u32 hwnd, u32 flags) {
    DIDeviceObject* dev = device_owner(self);
    if (!dev)
        return DIERR_INVALIDPARAM_;
    // DISCL_EXCLUSIVE (1) vs DISCL_NONEXCLUSIVE (2), and
    // DISCL_FOREGROUND (4) vs DISCL_BACKGROUND (8) are mutually exclusive.
    if ((flags & 3u) == 3u || (flags & 12u) == 12u)
        return DIERR_INVALIDPARAM_;
    LOG_DEBUG("dinput8: SetCooperativeLevel kind=%u flags=0x%x", dev->kind, flags);
    mew4g_mutex_lock(&g_live_devices_lock);
    dev->coop_hwnd = hwnd;
    dev->coop_flags = flags;
    mew4g_mutex_unlock(&g_live_devices_lock);
    if (dev->kind == 2)
        sync_dinput_mouse_exclusive();
    return DI_OK_;
}

static bool device_has_object(u32 kind, u32 ofs) {
    if (kind == 1) {
        if (ofs >= 256)
            return false;
        char tmp[32];
        const char* name = user32_key_name_from_scan(ofs, tmp, sizeof(tmp));
        return name && name[0];
    }
    if (kind == 2)
        return (ofs == 0 || ofs == 4 || ofs == 8) || (ofs >= 12 && ofs < 20);
    return ((ofs & 3u) == 0 && ofs < 20) || ofs == kJoyPovOffset ||
           (ofs >= kJoyButtonBase && ofs < kJoyButtonBase + 10);
}

template<typename Char>
static i32 get_object_info(DIDeviceObject* dev, void* info, u32 obj, u32 how) {
    if (!info)
        return DIERR_INVALIDPARAM_;
    DIDEVICEOBJECTINSTANCE_<Char>* out = (DIDEVICEOBJECTINSTANCE_<Char>*)info;
    if (out->dwSize < 0x1c) // dwSize + guidType + dwOfs + dwType
        return DIERR_INVALIDPARAM_;
    u32 ofs = object_offset(dev->kind, obj, how);
    if (!device_has_object(dev->kind, ofs))
        return DIERR_OBJECTNOTFOUND_;
    DIDEVICEOBJECTINSTANCE_<Char> tmp;
    memset(&tmp, 0, sizeof(tmp));
    u32 out_size = out->dwSize;
    u32 size = out_size < sizeof(tmp) ? out_size : sizeof(tmp);
    tmp.dwSize = out_size;
    char name[64];
    device_object_name(dev->kind, ofs, name, sizeof(name));
    tmp.dwOfs = ofs;
    u32 inst = object_instance(dev->kind, ofs) << 8; // DIDFT_MAKEINSTANCE
    if (dev->kind == 3 && ofs % 4 == 0 && ofs < 24) {
        static const GUID axis_guids[6] = {GUID_XAxis, GUID_YAxis, GUID_ZAxis,
                                           GUID_RxAxis, GUID_RyAxis, GUID_RzAxis};
        tmp.dwType = 3u | inst; // DIDFT_AXIS
        tmp.guidType = axis_guids[ofs / 4];
    } else if (dev->kind == 3 && ofs == kJoyPovOffset) {
        tmp.dwType = 0x10; // DIDFT_POV
        tmp.guidType = GUID_POV_;
    } else if (dev->kind == 2 && ofs % 4 == 0 && ofs < 12) {
        // Mouse axes are X/Y/Z; the keyboard has none. (A keyboard DIK such as
        // 0x10 for Q is divisible by four and must stay a button.)
        tmp.dwType = 3u | inst; // DIDFT_AXIS
        static const GUID axis_guids[6] = {GUID_XAxis, GUID_YAxis, GUID_ZAxis,
                                           GUID_RxAxis, GUID_RyAxis, GUID_RzAxis};
        tmp.guidType = axis_guids[ofs / 4];
    } else {
        tmp.dwType = 0x0cu | inst; // DIDFT_BUTTON
        tmp.guidType = dev->kind == 1 ? GUID_Key_ : GUID_Button_;
    }
    set_di_name(tmp.tszName, name);
    memcpy(out, &tmp, size);
    return DI_OK_;
}

static i32 MEW4GAPI dev_GetObjectInfo(void* self, void* info, u32 obj, u32 how) {
    DIDeviceObject* dev = device_owner(self);
    return ((DIDeviceView*)self)->wide ? get_object_info<u16>(dev, info, obj, how)
                                      : get_object_info<char>(dev, info, obj, how);
}

template<typename Char>
static i32 get_device_info(DIDeviceObject* dev, void* info) {
    if (!info)
        return DIERR_INVALIDPARAM_;
    const char* product = nullptr;
    GamepadSnapshot gp;
    if (dev->kind == 3 && gamepad_get_snapshot(dev->joy_slot, &gp))
        product = gp.name;
    // Honour the caller's dwSize rather than always writing the full DX8
    // structure: a title built against the DX3 header passes a shorter one.
    DIDEVICEINSTANCE_<Char> inst;
    fill_device_instance(&inst, dev->kind, product, dev->joy_slot);
    u32 out_size = *(const u32*)info;
    inst.dwSize = out_size ? out_size : sizeof(inst);
    u32 copy = out_size ? (out_size < sizeof(inst) ? out_size : sizeof(inst))
                        : sizeof(inst);
    memcpy(info, &inst, copy);
    return DI_OK_;
}

static i32 MEW4GAPI dev_GetDeviceInfo(void* self, void* info) {
    DIDeviceObject* dev = device_owner(self);
    return ((DIDeviceView*)self)->wide ? get_device_info<u16>(dev, info)
                                      : get_device_info<char>(dev, info);
}

static i32 MEW4GAPI dev_RunControlPanel(void* self, u32 hwnd, u32 flags) {
    (void)self; (void)hwnd; (void)flags;
    return DI_OK_;
}

static i32 MEW4GAPI dev_Initialize(void* self, u32 inst, u32 version, const GUID* guid) {
    (void)self; (void)inst; (void)version; (void)guid;
    return DI_OK_;
}

// --- Force feedback -------------------------------------------------------
//
// SDL rumble is the actuator behind DirectInput's constant-force effect: the
// guest creates an effect, gives it a magnitude through DIEFFECT and starts it.
// Every start/stop/parameter change recomputes the strongest active effect and
// applies it once, marshalled to the SDL thread like XInput vibration.

// DIEFFECT/DIEFFECTINFO as the 32-bit headers declare them.
struct DIEFFECT32 {
    u32 dwSize;
    u32 dwFlags;
    u32 dwDuration;
    u32 dwSamplePeriod;
    u32 dwGain;
    u32 dwTriggerButton;
    u32 dwTriggerRepeatInterval;
    u32 cAxes;
    u32 rgdwAxes;
    u32 rglDirection;
    u32 lpEnvelope;
    u32 cbTypeSpecificParams;
    u32 lpvTypeSpecificParams;
    u32 dwStartDelay;
};

template<typename Char> struct DIEFFECTINFO_ {
    u32 dwSize;
    GUID guid;
    u32 dwEffType;
    u32 dwStaticParams;
    u32 dwDynamicParams;
    Char tszName[260];
};
static_assert(sizeof(DIEFFECTINFO_<char>) == 292 && sizeof(DIEFFECTINFO_<u16>) == 552,
              "DirectInput effect info layout");

constexpr u32 kInfEffectDuration = 0xffffffffu;
// SDL needs a finite duration: an "infinite" effect runs until the game stops
// it (or asks again) and otherwise stops by itself after this long.
constexpr u32 kRumbleMaxMs = 60000;

struct DIEffectVtbl {
    QueryInterfaceFn QueryInterface;
    RefFn AddRef;
    ReleaseFn Release;
    i32(MEW4GAPI* Initialize)(void*, u32, u32, const GUID*);
    i32(MEW4GAPI* GetEffectGuid)(void*, GUID*);
    i32(MEW4GAPI* GetParameters)(void*, void*, u32);
    i32(MEW4GAPI* SetParameters)(void*, const void*, u32);
    i32(MEW4GAPI* Start)(void*, u32, u32);
    i32(MEW4GAPI* Stop)(void*);
    i32(MEW4GAPI* GetEffectStatus)(void*, u32*);
    i32(MEW4GAPI* Download)(void*);
    i32(MEW4GAPI* Unload)(void*);
    i32(MEW4GAPI* Escape)(void*, void*);
};

struct EffectDesc {
    const GUID* guid;
    u32 eff_type; // DIEFT_CONSTANTFORCE (1), DIEFT_RAMPFORCE (2), DIEFT_PERIODIC (3)
    const char* name;
};

static const EffectDesc kSupportedEffects[] = {
    {&GUID_ConstantForce, 1, "Constant Force"},
    {&GUID_RampForce, 2, "Ramp Force"},
    {&GUID_Square, 3, "Square"},
    {&GUID_Sine, 3, "Sine"},
    {&GUID_Triangle, 3, "Triangle"},
    {&GUID_SawtoothUp, 3, "Sawtooth Up"},
    {&GUID_SawtoothDown, 3, "Sawtooth Down"},
};

static const EffectDesc* find_effect_desc(const GUID* guid) {
    if (!guid)
        return &kSupportedEffects[0];
    for (u32 i = 0; i < ARRAY_SIZE(kSupportedEffects); i++)
        if (memcmp(guid, kSupportedEffects[i].guid, sizeof(GUID)) == 0)
            return &kSupportedEffects[i];
    return nullptr;
}

struct DIEffectObject {
    const DIEffectVtbl* vtbl;
    u32 refcount;
    DIDeviceObject* device; // holds a reference on the device
    GUID effect_guid;
    u32 eff_type;           // 1 constant, 2 ramp, 3 periodic
    i32 magnitude;          // -10000..10000
    u32 gain;               // 0..10000
    u32 duration_us;        // kInfEffectDuration == infinite (microseconds)
    u32 duration_ms;        // single-iteration duration (ms)
    u32 play_duration_ms;   // total active duration with iterations (ms)
    bool active;
    u32 started_ms;
    DIEffectObject* next; // device effect list
};

struct RumbleCall {
    u32 slot;
    u16 left;
    u16 right;
    u32 duration_ms;
    bool continuous;
};

static void* rumble_on_main(void* p) {
    RumbleCall* a = (RumbleCall*)p;
    if (a->continuous)
        return (void*)(uptr)(gamepad_rumble_continuous(a->slot, a->left, a->right) ? 1 : 0);
    return (void*)(uptr)(gamepad_rumble_for(a->slot, a->left, a->right, a->duration_ms) ? 1 : 0);
}

static void apply_rumble(u32 slot, u16 left, u16 right, u32 duration_ms, bool continuous) {
    RumbleCall args = {slot, left, right, duration_ms, continuous};
    if (ui_bridge_is_main_thread())
        rumble_on_main(&args);
    else
        ui_bridge_call(rumble_on_main, &args);
}

// DirectInput force is -10000..10000 with a 0..10000 gain; SDL wants 0..65535
// per motor.
static u16 rumble_from_force(i32 magnitude, u32 gain) {
    i64 m = magnitude < 0 ? -(i64)magnitude : (i64)magnitude;
    if (m > 10000)
        m = 10000;
    i64 g = gain > 10000 ? 10000 : gain;
    return (u16)((m * g / 10000) * 65535 / 10000);
}

// The effects list is walked while guest threads create, release, start and
// stop effects, so the list and the per-effect state are only touched under
// this lock. The rumble command itself is issued after unlocking: it can block
// on the UI thread and must not stall another guest thread's DirectInput call.
static mew4g_mutex_t g_ff_lock = MEW4G_MUTEX_INITIALIZER;

// Recompute what the pad should be doing: the strongest active effect wins, and
// paused or switched-off actuators silence everything.
static void apply_device_effects(DIDeviceObject* dev) {
    if (!dev || dev->kind != 3)
        return;
    u32 now = (u32)time_get_tick_count64();
    u16 amp = 0;
    u32 duration = 0;
    bool continuous = false;
    bool silent;
    mew4g_mutex_lock(&g_ff_lock);
    for (DIEffectObject* e = dev->effects; e; e = e->next) {
        if (!e->active)
            continue;
        if (e->play_duration_ms != kInfEffectDuration &&
            now - e->started_ms >= e->play_duration_ms) {
            e->active = false;
            continue;
        }
        u32 eff_gain = (u32)(((u64)e->gain * dev->ff_gain) / 10000ull);
        u16 a = rumble_from_force(e->magnitude, eff_gain);
        if (a > amp) {
            amp = a;
            continuous = e->play_duration_ms == kInfEffectDuration;
            duration = continuous ? 0 : e->play_duration_ms - (now - e->started_ms);
        }
    }
    silent = !dev->ff_actuators || dev->ff_paused || amp == 0;
    mew4g_mutex_unlock(&g_ff_lock);
    if (silent) {
        apply_rumble(dev->joy_slot, 0, 0, 0, false);
        return;
    }
    apply_rumble(dev->joy_slot, amp, amp, duration, continuous);
}

static i32 MEW4GAPI effect_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out || !iid)
        return DIERR_INVALIDPARAM_;
    *out = nullptr;
    if (!guid_is(iid, IID_IUnknown_) && !guid_is(iid, IID_DirectInputEffect))
        return E_NOINTERFACE_;
    *out = self;
    __atomic_add_fetch(&((DIEffectObject*)self)->refcount, 1, __ATOMIC_RELAXED);
    return DI_OK_;
}

static u32 MEW4GAPI effect_AddRef(void* self) {
    return __atomic_add_fetch(&((DIEffectObject*)self)->refcount, 1, __ATOMIC_RELAXED);
}

static u32 MEW4GAPI effect_Release(void* self) {
    DIEffectObject* e = (DIEffectObject*)self;
    if (!e)
        return 0;
    u32 rc = __atomic_sub_fetch(&e->refcount, 1, __ATOMIC_ACQ_REL);
    if (rc)
        return rc;
    DIDeviceObject* dev = e->device;
    if (dev) {
        mew4g_mutex_lock(&g_ff_lock);
        for (DIEffectObject** pp = &dev->effects; *pp; pp = &(*pp)->next) {
            if (*pp == e) {
                *pp = e->next;
                break;
            }
        }
        mew4g_mutex_unlock(&g_ff_lock);
        // The effect that was driving the motors may have been the loudest one.
        apply_device_effects(dev);
        dev_Release(&dev->ansi); // may free the device
    }
    free(e);
    return 0;
}

static i32 MEW4GAPI effect_Initialize(void* self, u32 hinst, u32 version, const GUID* guid) {
    (void)self; (void)hinst; (void)version; (void)guid;
    return DI_OK_;
}

static i32 MEW4GAPI effect_GetEffectGuid(void* self, GUID* guid) {
    DIEffectObject* e = (DIEffectObject*)self;
    if (!e || !guid || !is_guest_range(guid, sizeof(GUID)))
        return DIERR_INVALIDPARAM_;
    *guid = e->effect_guid;
    return DI_OK_;
}

static i32 MEW4GAPI effect_GetParameters(void* self, void* params, u32 flags) {
    DIEffectObject* e = (DIEffectObject*)self;
    (void)flags;
    if (!e || !params || !is_guest_range(params, 32))
        return DIERR_INVALIDPARAM_;
    DIEFFECT32* d = (DIEFFECT32*)params;
    if (d->dwSize < 32)
        return DIERR_INVALIDPARAM_;
    mew4g_mutex_lock(&g_ff_lock);
    d->dwFlags = 1; // DIEFF_CARTESIAN
    d->dwDuration = e->duration_us;
    d->dwSamplePeriod = 0;
    d->dwGain = e->gain;
    d->dwTriggerButton = 0xffffffffu; // DIEB_NOTRIGGER
    d->dwTriggerRepeatInterval = 0;
    d->cAxes = 1;
    if (d->dwSize >= 52) { // DIEFFECT_DX5 (52 bytes) has cbTypeSpecificParams & lpvTypeSpecificParams
        if (d->dwSize >= sizeof(DIEFFECT32))
            d->dwStartDelay = 0;
        d->cbTypeSpecificParams = 4;
        if (d->lpvTypeSpecificParams &&
            is_guest_range((const void*)(uptr)d->lpvTypeSpecificParams, 4))
            *(i32*)(uptr)d->lpvTypeSpecificParams = e->magnitude;
    }
    mew4g_mutex_unlock(&g_ff_lock);
    return DI_OK_;
}

constexpr u32 DIEP_DURATION_ = 0x00000001u;
constexpr u32 DIEP_GAIN_ = 0x00000004u;
constexpr u32 DIEP_TYPESPECIFICPARAMS_ = 0x00000100u;
constexpr u32 DIEP_SUPPORTED_ = DIEP_DURATION_ | DIEP_GAIN_ | DIEP_TYPESPECIFICPARAMS_;

static i32 MEW4GAPI effect_SetParameters(void* self, const void* params, u32 flags) {
    DIEffectObject* e = (DIEffectObject*)self;
    if (!e || !params || !is_guest_range(params, 32))
        return DIERR_INVALIDPARAM_;
    const DIEFFECT32* d = (const DIEFFECT32*)params;
    if (d->dwSize < 32)
        return DIERR_INVALIDPARAM_;
    mew4g_mutex_lock(&g_ff_lock);
    if (flags & DIEP_GAIN_)
        e->gain = d->dwGain > 10000 ? 10000 : d->dwGain;
    if (flags & DIEP_DURATION_) {
        e->duration_us = d->dwDuration;
        if (d->dwDuration == kInfEffectDuration)
            e->duration_ms = kInfEffectDuration;
        else
            e->duration_ms = (u32)(((u64)d->dwDuration + 999u) / 1000u);
    }
    if ((flags & DIEP_TYPESPECIFICPARAMS_) &&
        d->dwSize >= 52 && d->cbTypeSpecificParams >= 4 &&
        d->lpvTypeSpecificParams &&
        is_guest_range((const void*)(uptr)d->lpvTypeSpecificParams, 4)) {
        i32 m = 0;
        if (e->eff_type == 2 && d->cbTypeSpecificParams >= 8 &&
            is_guest_range((const void*)(uptr)d->lpvTypeSpecificParams, 8)) {
            // DIRAMPFORCE: LONG lStart, LONG lEnd.
            const i32* ramp = (const i32*)(uptr)d->lpvTypeSpecificParams;
            i32 a = ramp[0] < 0 ? -ramp[0] : ramp[0];
            i32 b = ramp[1] < 0 ? -ramp[1] : ramp[1];
            m = a > b ? a : b;
        } else {
            // DICONSTANTFORCE::lMagnitude and DIPERIODIC::dwMagnitude both sit at offset 0.
            m = *(const i32*)(uptr)d->lpvTypeSpecificParams;
        }
        if (m > 10000)
            m = 10000;
        if (m < -10000)
            m = -10000;
        e->magnitude = m;
    }
    if (flags & 0x20000000u) { // DIEP_START
        e->active = true;
        e->play_duration_ms = e->duration_ms;
        e->started_ms = (u32)time_get_tick_count64();
    }
    bool active = e->active;
    mew4g_mutex_unlock(&g_ff_lock);
    if (active)
        apply_device_effects(e->device);
    return DI_OK_;
}

static i32 MEW4GAPI effect_Start(void* self, u32 iterations, u32 flags) {
    DIEffectObject* e = (DIEffectObject*)self;
    if (!e)
        return DIERR_INVALIDPARAM_;
    mew4g_mutex_lock(&g_ff_lock);
    if ((flags & 1u) && e->device) { // DIES_SOLO: stop all other effects
        for (DIEffectObject* o = e->device->effects; o; o = o->next)
            if (o != e)
                o->active = false;
    }
    if (iterations == kInfEffectDuration || e->duration_ms == kInfEffectDuration) {
        e->play_duration_ms = kInfEffectDuration;
    } else {
        u32 iters = iterations ? iterations : 1u;
        u64 total = (u64)e->duration_ms * (u64)iters;
        e->play_duration_ms = total >= kInfEffectDuration ? (kInfEffectDuration - 1u) : (u32)total;
    }
    e->active = true;
    e->started_ms = (u32)time_get_tick_count64();
    mew4g_mutex_unlock(&g_ff_lock);
    apply_device_effects(e->device);
    return DI_OK_;
}

static i32 MEW4GAPI effect_Stop(void* self) {
    DIEffectObject* e = (DIEffectObject*)self;
    if (!e)
        return DIERR_INVALIDPARAM_;
    mew4g_mutex_lock(&g_ff_lock);
    e->active = false;
    mew4g_mutex_unlock(&g_ff_lock);
    apply_device_effects(e->device);
    return DI_OK_;
}

static i32 MEW4GAPI effect_GetEffectStatus(void* self, u32* status) {
    DIEffectObject* e = (DIEffectObject*)self;
    if (!e || !status)
        return DIERR_INVALIDPARAM_;
    u32 now = (u32)time_get_tick_count64();
    mew4g_mutex_lock(&g_ff_lock);
    bool playing = e->active && (e->play_duration_ms == kInfEffectDuration ||
                                 now - e->started_ms < e->play_duration_ms);
    mew4g_mutex_unlock(&g_ff_lock);
    *status = playing ? 1 : 0; // DIEGES_PLAYING
    return DI_OK_;
}

static i32 MEW4GAPI effect_Download(void* self) {
    (void)self;
    return DI_OK_;
}

static i32 MEW4GAPI effect_Unload(void* self) {
    (void)self;
    return DI_OK_;
}

static i32 MEW4GAPI effect_Escape(void* self, void* escape) {
    (void)self; (void)escape;
    return DIERR_UNSUPPORTED_;
}

static const DIEffectVtbl g_effect_vtbl = {
    effect_QueryInterface, effect_AddRef, effect_Release,
    effect_Initialize, effect_GetEffectGuid, effect_GetParameters,
    effect_SetParameters, effect_Start, effect_Stop, effect_GetEffectStatus,
    effect_Download, effect_Unload, effect_Escape,
};

static i32 MEW4GAPI dev_CreateEffect(void* self, const GUID* guid, const void* params,
                                   void** out, void* outer) {
    DIDeviceObject* dev = device_owner(self);
    (void)outer;
    if (!out)
        return DIERR_INVALIDPARAM_;
    *out = nullptr;
    if (!dev)
        return DIERR_INVALIDPARAM_;
    if (dev->kind != 3)
        return DIERR_UNSUPPORTED_; // only the gamepad has actuators
    if (guid && !is_guest_range(guid, sizeof(GUID)))
        return DIERR_INVALIDPARAM_;
    const EffectDesc* desc = find_effect_desc(guid);
    if (!desc)
        return DIERR_UNSUPPORTED_;
    DIEffectObject* eff = (DIEffectObject*)calloc(1, sizeof(DIEffectObject));
    if (!eff)
        return DIERR_UNSUPPORTED_;
    eff->vtbl = &g_effect_vtbl;
    eff->refcount = 1;
    eff->device = dev;
    eff->effect_guid = *desc->guid;
    eff->eff_type = desc->eff_type;
    eff->gain = 10000;
    eff->duration_us = kInfEffectDuration;
    eff->duration_ms = kInfEffectDuration;
    eff->play_duration_ms = kInfEffectDuration;
    dev_AddRef(&dev->ansi); // the effect outlives the guest's device reference
    mew4g_mutex_lock(&g_ff_lock);
    eff->next = dev->effects;
    dev->effects = eff;
    mew4g_mutex_unlock(&g_ff_lock);
    if (params) {
        i32 result = effect_SetParameters(eff, params, DIEP_SUPPORTED_);
        if (result < 0) {
            effect_Release(eff);
            return result;
        }
    }
    *out = eff;
    LOG_DEBUG("dinput8: CreateEffect constant force magnitude=%d", eff->magnitude);
    return DI_OK_;
}

template<typename Char>
static i32 enum_effects(DIDeviceObject* dev, void* cb, void* ref, u32 flags) {
    if (!cb)
        return DIERR_INVALIDPARAM_;
    if (!dev || dev->kind != 3)
        return DI_OK_; // no actuators: nothing to enumerate
    u32 wanted = flags & 0xff; // DIEFT_GETTYPE
    typedef i32(MEW4GAPI *EnumEffectsCb)(const DIEFFECTINFO_<Char>*, void*);
    EnumEffectsCb callback = (EnumEffectsCb)(uptr)cb;
    GuestCallFp fp;
    for (u32 i = 0; i < ARRAY_SIZE(kSupportedEffects); i++) {
        const EffectDesc& d = kSupportedEffects[i];
        if (wanted && wanted != d.eff_type)
            continue;
        DIEFFECTINFO_<Char> info;
        memset(&info, 0, sizeof(info));
        info.dwSize = sizeof(info);
        info.guid = *d.guid;
        info.dwEffType = d.eff_type;
        info.dwStaticParams = DIEP_SUPPORTED_;
        info.dwDynamicParams = DIEP_SUPPORTED_;
        set_di_name(info.tszName, d.name);
        if (callback(&info, ref) == DIENUM_STOP_)
            return DI_OK_;
    }
    return DI_OK_;
}

static i32 MEW4GAPI dev_EnumEffects(void* self, void* cb, void* ref, u32 flags) {
    DIDeviceObject* dev = device_owner(self);
    return ((DIDeviceView*)self)->wide ? enum_effects<u16>(dev, cb, ref, flags)
                                      : enum_effects<char>(dev, cb, ref, flags);
}

template<typename Char>
static i32 get_effect_info(DIDeviceObject* dev, void* info, const GUID* guid) {
    if (!dev || dev->kind != 3)
        return DIERR_UNSUPPORTED_;
    if (!info || !guid || !is_guest_range(info, sizeof(u32)) ||
        !is_guest_range(guid, sizeof(GUID)))
        return DIERR_INVALIDPARAM_;
    const EffectDesc* desc = find_effect_desc(guid);
    if (!desc)
        return DIERR_UNSUPPORTED_;
    u32 size = *(const u32*)info;
    if (size < sizeof(DIEFFECTINFO_<Char>))
        return DIERR_INVALIDPARAM_;
    DIEFFECTINFO_<Char> out;
    memset(&out, 0, sizeof(out));
    out.dwSize = sizeof(out);
    out.guid = *desc->guid;
    out.dwEffType = desc->eff_type;
    out.dwStaticParams = DIEP_SUPPORTED_;
    out.dwDynamicParams = DIEP_SUPPORTED_;
    set_di_name(out.tszName, desc->name);
    memcpy(info, &out, size < sizeof(out) ? size : sizeof(out));
    return DI_OK_;
}

static i32 MEW4GAPI dev_GetEffectInfo(void* self, void* info, const GUID* guid) {
    DIDeviceObject* dev = device_owner(self);
    return ((DIDeviceView*)self)->wide ? get_effect_info<u16>(dev, info, guid)
                                      : get_effect_info<char>(dev, info, guid);
}

static i32 MEW4GAPI dev_GetForceFeedbackState(void* self, u32* state) {
    DIDeviceObject* dev = device_owner(self);
    if (!dev || dev->kind != 3)
        return DIERR_UNSUPPORTED_; // keyboard/mouse have no actuators
    if (state) {
        u32 now = (u32)time_get_tick_count64();
        mew4g_mutex_lock(&g_ff_lock);
        u32 s = dev->ff_actuators ? 0x00000010u : 0x00000020u; // ACTUATORSON/OFF
        if (!dev->effects)
            s |= 0x00000001u; // DIGFFS_EMPTY
        bool any_playing = false;
        for (DIEffectObject* e = dev->effects; e; e = e->next) {
            if (e->active && (e->play_duration_ms == kInfEffectDuration ||
                              now - e->started_ms < e->play_duration_ms)) {
                any_playing = true;
                break;
            }
        }
        if (!any_playing)
            s |= 0x00000002u; // DIGFFS_STOPPED
        if (dev->ff_paused)
            s |= 0x00000004u; // DIGFFS_PAUSED
        mew4g_mutex_unlock(&g_ff_lock);
        *state = s;
    }
    return DI_OK_;
}

static i32 MEW4GAPI dev_SendForceFeedbackCommand(void* self, u32 cmd) {
    DIDeviceObject* dev = device_owner(self);
    if (!dev || dev->kind != 3)
        return DIERR_UNSUPPORTED_;
    mew4g_mutex_lock(&g_ff_lock);
    switch (cmd) {
    case 0x00000001: // DISFFC_RESET
    case 0x00000002: // DISFFC_STOPALL
        for (DIEffectObject* e = dev->effects; e; e = e->next)
            e->active = false;
        dev->ff_paused = false;
        break;
    case 0x00000004: // DISFFC_PAUSE
        dev->ff_paused = true;
        break;
    case 0x00000008: // DISFFC_CONTINUE
        dev->ff_paused = false;
        break;
    case 0x00000010: // DISFFC_SETACTUATORSON
        dev->ff_actuators = true;
        break;
    case 0x00000020: // DISFFC_SETACTUATORSOFF
        dev->ff_actuators = false;
        break;
    default:
        mew4g_mutex_unlock(&g_ff_lock);
        return DIERR_INVALIDPARAM_;
    }
    mew4g_mutex_unlock(&g_ff_lock);
    apply_device_effects(dev);
    return DI_OK_;
}

static i32 MEW4GAPI dev_EnumCreatedEffectObjects(void* self, void* cb, void* ref, u32 flags) {
    DIDeviceObject* dev = device_owner(self);
    (void)flags;
    if (!cb || !dev)
        return DIERR_INVALIDPARAM_;
    typedef i32(MEW4GAPI *EnumCreatedCb)(void*, void*);
    EnumCreatedCb callback = (EnumCreatedCb)(uptr)cb;
    GuestCallFp fp;
    // The callback may release an effect, which unlinks and frees it, so take a
    // snapshot with a reference on each entry instead of walking the live list.
    constexpr u32 kMaxSnapshot = 64;
    DIEffectObject* list[kMaxSnapshot];
    u32 count = 0;
    mew4g_mutex_lock(&g_ff_lock);
    for (DIEffectObject* e = dev->effects; e && count < kMaxSnapshot; e = e->next) {
        // Never resurrect an effect whose refcount already reached 0 in
        // effect_Release() and is waiting to unlink under g_ff_lock.
        u32 cur = __atomic_load_n(&e->refcount, __ATOMIC_RELAXED);
        while (cur != 0 && !__atomic_compare_exchange_n(&e->refcount, &cur, cur + 1,
                                                        false, __ATOMIC_ACQ_REL,
                                                        __ATOMIC_RELAXED)) {
        }
        if (cur != 0)
            list[count++] = e;
    }
    mew4g_mutex_unlock(&g_ff_lock);
    bool stopped = false;
    for (u32 i = 0; i < count; i++) {
        if (!stopped) {
            i32 result = callback(list[i], ref);
            if (result == DIENUM_STOP_)
                stopped = true;
        }
        effect_Release(list[i]);
    }
    return DI_OK_;
}

static i32 MEW4GAPI dev_Escape(void* self, void* effect) {
    (void)self; (void)effect;
    // Driver-specific escape commands (DIES_SOLO, DIES_CLIPCHANGED,
    // DIES_POWEROFF, ...): none are implemented, so the call must fail instead
    // of pretending the command was carried out.
    return DIERR_UNSUPPORTED_;
}

static i32 MEW4GAPI dev_Poll(void* self) {
    DIDeviceObject* dev = device_owner(self);
    if (dev->kind == 3) {
        static int n = 0;
        if (n < 20) {
            LOG_DEBUG("dinput8: js Poll acquired=%d", dev->acquired ? 1 : 0);
            n++;
        }
    }
    // Poll fails with DIERR_NOTACQUIRED on real DirectInput until the device
    // is acquired. UE3 relies on that: its viewport only calls
    // SetCooperativeLevel/Acquire from the failure path after Poll, so
    // reporting success unconditionally leaves the mouse unacquired and no
    // buffered input ever reaches the game.
    if (!dev || !dev->acquired)
        return DIERR_NOTACQUIRED_;
    if (dev->kind == 3) {
        GamepadSnapshot gp;
        if (!gamepad_get_snapshot(dev->joy_slot, &gp))
            return DIERR_UNPLUGGED_;
    }
    return DI_OK_;
}

static i32 MEW4GAPI dev_SendDeviceData(void* self, u32 size, const void* data, u32* count,
                                     u32 flags) {
    DIDeviceObject* dev = device_owner(self);
    (void)flags;
    if (!dev || !count)
        return DIERR_INVALIDPARAM_;
    if (!data || *count == 0) {
        if (count)
            *count = 0;
        return DI_OK_;
    }
    if (size == 0)
        size = sizeof(DIDEVICEOBJECTDATA_);
    if (size < sizeof(DIDEVICEOBJECTDATA_))
        return DIERR_INVALIDPARAM_;
    if (!dev->acquired)
        return DIERR_NOTACQUIRED_;
    // Device data injected by the guest is delivered exactly like buffered
    // input from the device: it lands in this device's buffer (not every device
    // of the class), keeps the guest's dwTime when it supplied one, and signals
    // the notification event. Offsets are already expressed in the guest's
    // format, so they are stored verbatim instead of being translated again.
    // Only the entries that fit are accepted, and *count is updated to the
    // number taken, as the API requires.
    const u8* p = (const u8*)data;
    u32 now = (u32)time_get_tick_count64();
    u32 n = *count;
    u32 handle = 0;
    mew4g_mutex_lock(&g_live_devices_lock);
    u32 space = kDeviceEventCap - dev->event_count;
    if (n > space)
        n = space;
    for (u32 i = 0; i < n; i++) {
        const DIDEVICEOBJECTDATA_* e =
            (const DIDEVICEOBJECTDATA_*)(const void*)(p + (usize)i * size);
        device_push_event(dev, e->dwOfs, e->dwData, e->dwTime ? e->dwTime : now, true);
    }
    handle = dev->event_handle;
    mew4g_mutex_unlock(&g_live_devices_lock);
    if (n && handle)
        SetEvent(handle);
    *count = n;
    return DI_OK_;
}

static i32 MEW4GAPI dev_EnumEffectsInFile(void* self, const u16* file, void* cb, void* ref,
                                        u32 flags) {
    (void)self; (void)file; (void)cb; (void)ref; (void)flags;
    return DI_OK_;
}

static i32 MEW4GAPI dev_WriteEffectToFile(void* self, const u16* file, u32 count, void* data,
                                        u32 flags) {
    (void)self; (void)file; (void)count; (void)data; (void)flags;
    return DIERR_UNSUPPORTED_;
}

static i32 MEW4GAPI dev_BuildActionMap(void* self, void* format, const u16* user, u32 flags) {
    (void)self; (void)format; (void)user; (void)flags;
    return DI_OK_;
}

static i32 MEW4GAPI dev_SetActionMap(void* self, void* format, const u16* user, u32 flags) {
    (void)self; (void)format; (void)user; (void)flags;
    return DI_OK_;
}

static i32 MEW4GAPI dev_GetImageInfo(void* self, void* info) {
    (void)self;
    // Answering DI_OK left DIDEVIICEIMAGEINFO untouched, so a game could use
    // an uninitialised dwDataSize/hBitmap and dereference a bogus bitmap. No
    // synthetic device has an image.
    if (info) {
        u32* p = (u32*)info; // DIDEVIICEIMAGEINFO: dwSize, dwDataSize, hBitmap
        if (p[0] >= 12) {
            p[1] = 0;
            p[2] = 0;
        }
    }
    return DIERR_UNSUPPORTED_;
}

extern const DIDeviceVtbl g_di_device_vtbl = {
    dev_QueryInterface, dev_AddRef, dev_Release, dev_GetCapabilities, dev_EnumObjects,
    dev_GetProperty, dev_SetProperty, dev_Acquire, dev_Unacquire, dev_GetDeviceState,
    dev_GetDeviceData, dev_SetDataFormat, dev_SetEventNotification, dev_SetCooperativeLevel,
    dev_GetObjectInfo, dev_GetDeviceInfo, dev_RunControlPanel, dev_Initialize,
    dev_CreateEffect, dev_EnumEffects, dev_GetEffectInfo, dev_GetForceFeedbackState,
    dev_SendForceFeedbackCommand, dev_EnumCreatedEffectObjects, dev_Escape, dev_Poll,
    dev_SendDeviceData, dev_EnumEffectsInFile, dev_WriteEffectToFile, dev_BuildActionMap,
    dev_SetActionMap, dev_GetImageInfo,
};

extern "C" {

i32 dinput8_create_object(const GUID* iid, void** out) {
    if (!out || !iid)
        return DIERR_INVALIDPARAM_;
    *out = nullptr;
    bool wide = guid_is(iid, IID_IDirectInput8W_);
    if (!wide && !guid_is(iid, IID_IDirectInput8A_) &&
        !guid_is(iid, IID_IDirectInput8A_legacy) && !guid_is(iid, IID_IUnknown_))
        return E_NOINTERFACE_;
    DInput8Object* obj = (DInput8Object*)calloc(1, sizeof(DInput8Object));
    if (!obj)
        return DIERR_UNSUPPORTED_;
    obj->ansi = {&g_di8_vtbl, obj, false};
    obj->unicode = {&g_di8_vtbl, obj, true};
    obj->refcount = 1;
    *out = wide ? (void*)&obj->unicode : (void*)&obj->ansi;
    LOG_DEBUG("dinput8: created object %p", obj);
    return DI_OK_;
}

i32 MEW4GAPI DirectInput8Create(u32 hinst, u32 version, const GUID* iid, void** out,
                              void* outer) {
    (void)hinst;
    (void)version;
    (void)outer;
    if (!iid || !is_guest_range(iid, sizeof(GUID)))
        return DIERR_INVALIDPARAM_;
    return dinput8_create_object(iid, out);
}

struct DIClassFactoryVtbl {
    QueryInterfaceFn QueryInterface;
    RefFn AddRef;
    ReleaseFn Release;
    i32(MEW4GAPI* CreateInstance)(void*, void*, const GUID*, void**);
    i32(MEW4GAPI* LockServer)(void*, BOOL);
};

struct DIClassFactory {
    const DIClassFactoryVtbl* vtbl;
};

static i32 MEW4GAPI di_cf_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out || !iid)
        return DIERR_INVALIDPARAM_;
    *out = nullptr;
    if (!guid_is(iid, IID_IUnknown_) && !guid_is(iid, IID_IClassFactory_))
        return E_NOINTERFACE_;
    *out = self;
    return DI_OK_;
}

static u32 MEW4GAPI di_cf_AddRef(void* self) {
    (void)self;
    return 1;
}

static u32 MEW4GAPI di_cf_Release(void* self) {
    (void)self;
    return 1;
}

static i32 MEW4GAPI di_cf_CreateInstance(void* self, void* outer, const GUID* iid, void** out) {
    (void)self;
    if (outer)
        return (i32)0x80040110u; // CLASS_E_NOAGGREGATION
    if (!iid || !is_guest_range(iid, sizeof(GUID)))
        return DIERR_INVALIDPARAM_;
    return dinput8_create_object(iid, out);
}

static i32 MEW4GAPI di_cf_LockServer(void* self, BOOL lock) {
    (void)self;
    (void)lock;
    return DI_OK_;
}

static const DIClassFactoryVtbl g_di_cf_vtbl = {
    di_cf_QueryInterface, di_cf_AddRef, di_cf_Release,
    di_cf_CreateInstance, di_cf_LockServer,
};
static DIClassFactory g_di_cf = {&g_di_cf_vtbl};

i32 MEW4GAPI DllGetClassObject(const GUID* clsid, const GUID* iid, void** out) {
    if (!out)
        return DIERR_INVALIDPARAM_;
    *out = nullptr;
    if (!clsid || !iid || !is_guest_range(clsid, sizeof(GUID)) ||
        !is_guest_range(iid, sizeof(GUID)))
        return DIERR_INVALIDPARAM_;
    if (!guid_is(clsid, CLSID_DirectInput8_))
        return CLASS_E_CLASSNOTAVAILABLE_;
    return di_cf_QueryInterface(&g_di_cf, iid, out);
}

} // extern "C"

static const ModuleExport g_dinput_exports[] = {
    {"DirectInput8Create", 0, (void*)(uptr)&DirectInput8Create, nullptr},
    {"DllGetClassObject", 0, (void*)(uptr)&DllGetClassObject, nullptr},
};

void dinput8_init(void) {
    Module* m = module_find("dinput8.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_dinput_exports); i++)
        installed += module_set_export_fn(m, g_dinput_exports[i].name,
                                          g_dinput_exports[i].fn);
    // dinput8 keeps these ordinals in every Windows version checked.
    static const ModuleOrdinal ordinals[] = {
        {1, "DirectInput8Create"},
        {3, "DllGetClassObject"},
    };
    module_install_ordinals(m, ordinals, (u32)ARRAY_SIZE(ordinals));
    LOG_DEBUG("dinput8: installed %u exports", installed);
}
