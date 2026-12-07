#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>

typedef HRESULT (WINAPI *DirectInput8CreateFn)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);

static const GUID kIID = {0xBF798030, 0x483A, 0x4DA2,
    {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
static const GUID kKeyboard = {0x6F1D2B61, 0xD5A0, 0x11CF,
    {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID kMouse = {0x6F1D2B60, 0xD5A0, 0x11CF,
    {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID kJoystick = {0x6F1D2B70, 0xD5A0, 0x11CF,
    {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};

static int g_devices = 0;
static int g_objects = 0;

static BOOL CALLBACK enum_devices(const DIDEVICEINSTANCEA* inst, LPVOID ref) {
    (void)inst; (void)ref;
    g_devices++;
    return DIENUM_CONTINUE;
}

static BOOL CALLBACK enum_objects(const DIDEVICEOBJECTINSTANCEA* obj, LPVOID ref) {
    (void)obj; (void)ref;
    g_objects++;
    return DIENUM_CONTINUE;
}

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static IDirectInputDevice8A* make_device(IDirectInput8A* di, const GUID* guid) {
    IDirectInputDevice8A* dev = 0;
    if (di->lpVtbl->CreateDevice(di, guid, &dev, 0) != DI_OK || !dev)
        return 0;
    if (dev->lpVtbl->SetDataFormat(dev, (const DIDATAFORMAT*)1) != DI_OK ||
        dev->lpVtbl->SetCooperativeLevel(dev, 0, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE) != DI_OK ||
        dev->lpVtbl->Acquire(dev) != DI_OK) {
        dev->lpVtbl->Release(dev);
        return 0;
    }
    return dev;
}

void entry(void) {
    HMODULE lib = LoadLibraryA("dinput8.dll");
    if (!lib) { out("dinput2 load failed\n"); ExitProcess(1); }
    DirectInput8CreateFn create = (DirectInput8CreateFn)GetProcAddress(lib, "DirectInput8Create");
    IDirectInput8A* di = 0;
    if (!create || create(0, DIRECTINPUT_VERSION, &kIID, (void**)&di, 0) != DI_OK || !di) {
        out("dinput2 create failed\n"); ExitProcess(2);
    }

    if (di->lpVtbl->EnumDevices(di, DI8DEVCLASS_ALL, enum_devices, 0, DIEDFL_ATTACHEDONLY) != DI_OK ||
        g_devices < 2) {
        out("dinput2 enum devices failed\n"); ExitProcess(3);
    }

    IDirectInputDevice8A* kb = make_device(di, &kKeyboard);
    if (!kb) { out("dinput2 keyboard failed\n"); ExitProcess(4); }
    BYTE keys[256];
    DIDEVCAPS caps;
    memset(&caps, 0, sizeof(caps));
    caps.dwSize = sizeof(caps);
    DIDEVICEINSTANCEA inst;
    memset(&inst, 0, sizeof(inst));
    inst.dwSize = sizeof(inst);
    if (kb->lpVtbl->GetDeviceState(kb, sizeof(keys), keys) != DI_OK ||
        kb->lpVtbl->GetCapabilities(kb, &caps) != DI_OK || caps.dwButtons != 256 ||
        kb->lpVtbl->GetDeviceInfo(kb, &inst) != DI_OK ||
        lstrcmpA(inst.tszInstanceName, "Keyboard") != 0) {
        out("dinput2 keyboard state failed\n"); ExitProcess(5);
    }
    g_objects = 0;
    if (kb->lpVtbl->EnumObjects(kb, enum_objects, 0, DIDFT_ALL) != DI_OK || g_objects < 1) {
        out("dinput2 keyboard objects failed\n"); ExitProcess(6);
    }
    kb->lpVtbl->Unacquire(kb);
    kb->lpVtbl->Release(kb);

    IDirectInputDevice8A* mouse = make_device(di, &kMouse);
    if (!mouse) { out("dinput2 mouse failed\n"); ExitProcess(7); }
    DIMOUSESTATE ms;
    memset(&caps, 0, sizeof(caps));
    caps.dwSize = sizeof(caps);
    if (mouse->lpVtbl->GetDeviceState(mouse, sizeof(ms), &ms) != DI_OK ||
        mouse->lpVtbl->GetCapabilities(mouse, &caps) != DI_OK ||
        caps.dwAxes != 3 || caps.dwButtons != 8) {
        out("dinput2 mouse state failed\n"); ExitProcess(8);
    }
    mouse->lpVtbl->Unacquire(mouse);
    mouse->lpVtbl->Release(mouse);

    IDirectInputDevice8A* joy = make_device(di, &kJoystick);
    if (!joy) { out("dinput2 joystick failed\n"); ExitProcess(9); }
    DIJOYSTATE js;
    memset(&caps, 0, sizeof(caps));
    caps.dwSize = sizeof(caps);
    if (joy->lpVtbl->GetDeviceState(joy, sizeof(js), &js) != DI_OK ||
        joy->lpVtbl->GetCapabilities(joy, &caps) != DI_OK ||
        caps.dwAxes != 5 || caps.dwButtons != 10 || caps.dwPOVs != 1 ||
        caps.dwDevType != DI8DEVTYPE_GAMEPAD) {
        out("dinput2 joystick state failed\n"); ExitProcess(10);
    }
    DIDEVICEINSTANCEA jinst;
    memset(&jinst, 0, sizeof(jinst));
    jinst.dwSize = sizeof(jinst);
    if (joy->lpVtbl->GetDeviceInfo(joy, &jinst) != DI_OK ||
        lstrcmpA(jinst.tszInstanceName, "Gamepad") != 0) {
        out("dinput2 gamepad info failed\n"); ExitProcess(12);
    }
    g_objects = 0;
    if (joy->lpVtbl->EnumObjects(joy, enum_objects, 0, DIDFT_ALL) != DI_OK || g_objects < 1) {
        out("dinput2 gamepad objects failed\n"); ExitProcess(13);
    }
    DIJOYSTATE2 js2;
    memset(&js2, 0xAA, sizeof(js2));
    if (joy->lpVtbl->GetDeviceState(joy, sizeof(js2), &js2) != DI_OK || js2.lX != 0 ||
        js2.lY != 0) {
        out("dinput2 gamepad state2 failed\n"); ExitProcess(14);
    }
    DIPROPRANGE range;
    memset(&range, 0, sizeof(range));
    range.diph.dwSize = sizeof(range);
    range.diph.dwHeaderSize = sizeof(DIPROPHEADER);
    range.diph.dwHow = DIPH_DEVICE;
    if (joy->lpVtbl->GetProperty(joy, &kJoystick, (DIPROPHEADER*)&range) != DI_OK ||
        range.lMin != -32768 || range.lMax != 32767) {
        out("dinput2 property failed\n"); ExitProcess(11);
    }
    joy->lpVtbl->Unacquire(joy);
    joy->lpVtbl->Release(joy);
    di->lpVtbl->Release(di);
    out("dinput2 ok\n");
    ExitProcess(0);
}
