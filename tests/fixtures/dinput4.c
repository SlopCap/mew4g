#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>

typedef HRESULT (WINAPI *DirectInput8CreateFn)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
typedef DWORD (WINAPI *XInputGetStateFn)(DWORD, void*);

static const GUID kIID = {0xBF798030, 0x483A, 0x4DA2,
    {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
static const GUID kKeyboard = {0x6F1D2B61, 0xD5A0, 0x11CF,
    {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID kJoystick = {0x6F1D2B70, 0xD5A0, 0x11CF,
    {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};

static int g_devices = 0;

static BOOL CALLBACK enum_devices(const DIDEVICEINSTANCEA* inst, LPVOID ref) {
    (void)inst; (void)ref;
    g_devices++;
    return DIENUM_CONTINUE;
}

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    HMODULE lib = LoadLibraryA("dinput8.dll");
    if (!lib) { out("dinput4 load failed\n"); ExitProcess(1); }
    DirectInput8CreateFn create = (DirectInput8CreateFn)GetProcAddress(lib, "DirectInput8Create");
    IDirectInput8A* di = 0;
    if (!create || create(0, DIRECTINPUT_VERSION, &kIID, (void**)&di, 0) != DI_OK || !di) {
        out("dinput4 create failed\n"); ExitProcess(2);
    }

    // With no gamepad attached only the keyboard and the mouse exist.
    if (di->lpVtbl->EnumDevices(di, DI8DEVCLASS_ALL, enum_devices, 0, DIEDFL_ATTACHEDONLY) != DI_OK ||
        g_devices != 2) {
        out("dinput4 enum devices failed\n");
        ExitProcess(3);
    }
    g_devices = 0;
    if (di->lpVtbl->EnumDevices(di, DI8DEVCLASS_GAMECTRL, enum_devices, 0,
                                DIEDFL_ATTACHEDONLY) != DI_OK || g_devices != 0) {
        out("dinput4 phantom gamepad enumerated\n");
        ExitProcess(4);
    }

    // A missing joystick must not create a working phantom device.
    IDirectInputDevice8A* joy = 0;
    HRESULT hr = di->lpVtbl->CreateDevice(di, &kJoystick, &joy, 0);
    if (hr == DI_OK || joy) {
        out("dinput4 phantom gamepad created\n");
        ExitProcess(5);
    }
    if (di->lpVtbl->GetDeviceStatus(di, &kJoystick) != DI_NOTATTACHED) {
        out("dinput4 joystick status failed\n");
        ExitProcess(6);
    }
    if (di->lpVtbl->GetDeviceStatus(di, &kKeyboard) != DI_OK) {
        out("dinput4 keyboard status failed\n");
        ExitProcess(7);
    }

    // XInput slots must report ERROR_DEVICE_NOT_CONNECTED, by ordinal, which
    // is how Mirror's Edge imports XInputGetState.
    HMODULE xi = LoadLibraryA("xinput1_3.dll");
    if (xi) {
        XInputGetStateFn get_state = (XInputGetStateFn)GetProcAddress(xi, (const char*)2);
        char state[16];
        memset(state, 0, sizeof(state));
        if (get_state && get_state(0, state) != 1167) {
            out("dinput4 phantom xinput gamepad\n");
            ExitProcess(8);
        }
        typedef DWORD (WINAPI *XInputGetKeystrokeFn)(DWORD, DWORD, void*);
        XInputGetKeystrokeFn get_key =
            (XInputGetKeystrokeFn)GetProcAddress(xi, "XInputGetKeystroke");
        char stroke[16];
        memset(stroke, 0, sizeof(stroke));
        // XUSER_INDEX_ANY reports ERROR_EMPTY, not DEVICE_NOT_CONNECTED.
        if (get_key && get_key(0xff, 0, stroke) != 1168) {
            out("dinput4 xinput any keystroke\n");
            ExitProcess(9);
        }
    }

    di->lpVtbl->Release(di);
    out("dinput4 ok\n");
    ExitProcess(0);
}
