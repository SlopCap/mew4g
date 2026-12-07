#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>

typedef HRESULT (WINAPI *DirectInput8CreateFn)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);

static const GUID kIID = {0xBF798030, 0x483A, 0x4DA2,
    {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
static const GUID kJoystick = {0x6F1D2B70, 0xD5A0, 0x11CF,
    {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};

static const GUID kConstantForce = {0x13541C20, 0x8E33, 0x11D0,
    {0x9A, 0xD0, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56}};
static const GUID kEffect = {0xE7E1F7C0, 0x88D2, 0x11D0,
    {0x9A, 0xD0, 0x00, 0xA0, 0xC9, 0xA0, 0x6E, 0x35}};
static const GUID kUnknown = {0x12345678, 1, 2, {3,4,5,6,7,8,9,10}};

static int g_pads = 0;
static char g_name[260];
static DWORD g_type = 0;

static BOOL CALLBACK enum_devices(const DIDEVICEINSTANCEA* inst, LPVOID ref) {
    (void)ref;
    g_pads++;
    g_type = inst->dwDevType;
    lstrcpyA(g_name, inst->tszInstanceName);
    return DIENUM_STOP;
}

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    HMODULE lib = LoadLibraryA("dinput8.dll");
    DirectInput8CreateFn create =
        lib ? (DirectInput8CreateFn)GetProcAddress(lib, "DirectInput8Create") : 0;
    IDirectInput8A* di = 0;
    if (!create || create(0, DIRECTINPUT_VERSION, &kIID, (void**)&di, 0) != DI_OK || !di) {
        out("dinput3 create failed\n"); ExitProcess(1);
    }
    if (di->lpVtbl->EnumDevices(di, DI8DEVCLASS_GAMECTRL, enum_devices, 0,
                                DIEDFL_ATTACHEDONLY) != DI_OK ||
        g_pads != 1 || g_type != DI8DEVTYPE_GAMEPAD ||
        lstrcmpA(g_name, "Gamepad") != 0) {
        out("dinput3 enum failed\n"); ExitProcess(2);
    }
    IDirectInputDevice8A* joy = 0;
    if (di->lpVtbl->CreateDevice(di, &kJoystick, &joy, 0) != DI_OK || !joy) {
        out("dinput3 device failed\n"); ExitProcess(3);
    }
    DIDEVCAPS caps;
    memset(&caps, 0, sizeof(caps));
    caps.dwSize = sizeof(caps);
    if (joy->lpVtbl->GetCapabilities(joy, &caps) != DI_OK ||
        caps.dwDevType != DI8DEVTYPE_GAMEPAD || caps.dwAxes != 5 ||
        caps.dwButtons != 10 || caps.dwPOVs != 1) {
        out("dinput3 caps failed\n"); ExitProcess(4);
    }
    IDirectInputEffect* effect = 0;
    DIEFFECT invalid;
    memset(&invalid, 0, sizeof(invalid));
    invalid.dwSize = 4;
    if (joy->lpVtbl->CreateEffect(joy, &kConstantForce, &invalid, &effect, 0) != DIERR_INVALIDPARAM || effect) {
        out("dinput3 invalid effect accepted\n"); ExitProcess(5);
    }
    if (joy->lpVtbl->CreateEffect(joy, &kConstantForce, 0, &effect, 0) != DI_OK || !effect) {
        out("dinput3 effect creation failed\n"); ExitProcess(6);
    }
    void* queried = (void*)1;
    if (effect->lpVtbl->QueryInterface(effect, &kUnknown, &queried) != E_NOINTERFACE || queried ||
        effect->lpVtbl->QueryInterface(effect, &kEffect, &queried) != DI_OK || queried != effect) {
        out("dinput3 effect interface failed\n"); ExitProcess(7);
    }
    effect->lpVtbl->Release(effect); // QueryInterface reference
    effect->lpVtbl->Release(effect);
    joy->lpVtbl->Release(joy);
    di->lpVtbl->Release(di);
    out("dinput3 ok\n");
    ExitProcess(0);
}
