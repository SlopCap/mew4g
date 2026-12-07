#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>

typedef HRESULT (WINAPI *DirectInput8CreateFn)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);

static const GUID kIID_IDirectInput8A = {0xBF798030, 0x483A, 0x4DA2,
    {0x99, 0xBD, 0x48, 0x05, 0x87, 0x06, 0x12, 0x68}};
static const GUID kIID_IDirectInput8W = {0xBF798031, 0x483A, 0x4DA2,
    {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
static const GUID kIID_IDirectInputDevice8W = {0x54D41081, 0xDC15, 0x4833,
    {0xA4, 0x1B, 0x74, 0x8F, 0x73, 0xA3, 0x81, 0x79}};
static const GUID kGUID_SysKeyboard = {0x6F1D2B61, 0xD5A0, 0x11CF,
    {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static BOOL CALLBACK enum_device_a(const DIDEVICEINSTANCEA* inst, void* ref) {
    int* ok = (int*)ref;
    *ok = inst->dwSize == sizeof(*inst) &&
          lstrcmpA(inst->tszInstanceName, "Keyboard") == 0 &&
          lstrcmpA(inst->tszProductName, "Keyboard") == 0 &&
          inst->wUsagePage == 1 && inst->wUsage == 6;
    return DIENUM_STOP;
}

static BOOL CALLBACK enum_device_w(const DIDEVICEINSTANCEW* inst, void* ref) {
    static const WCHAR name[] = {'K','e','y','b','o','a','r','d',0};
    int* ok = (int*)ref;
    *ok = inst->dwSize == sizeof(*inst) &&
          lstrcmpW(inst->tszInstanceName, name) == 0 &&
          lstrcmpW(inst->tszProductName, name) == 0 &&
          inst->wUsagePage == 1 && inst->wUsage == 6;
    return DIENUM_STOP;
}

static BOOL CALLBACK enum_object_a(const DIDEVICEOBJECTINSTANCEA* obj, void* ref) {
    int* ok = (int*)ref;
    *ok = obj->dwSize == sizeof(*obj) && obj->tszName[0] &&
          obj->dwFFMaxForce == 0 && obj->dwDimension == 0;
    return DIENUM_STOP;
}

static BOOL CALLBACK enum_object_w(const DIDEVICEOBJECTINSTANCEW* obj, void* ref) {
    int* ok = (int*)ref;
    *ok = obj->dwSize == sizeof(*obj) && obj->tszName[0] &&
          obj->dwFFMaxForce == 0 && obj->dwDimension == 0;
    return DIENUM_STOP;
}

static int interface_layout_test(DirectInput8CreateFn create, IDirectInput8A* ansi,
                                 IDirectInputDevice8A* device) {
    IDirectInput8W* wide = 0;
    IDirectInput8W* separate = 0;
    IDirectInputDevice8W* wide_device = 0;
    int ok_a = 0, ok_w = 0;
    if (ansi->lpVtbl->QueryInterface(ansi, &kIID_IDirectInput8W, (void**)&wide) != DI_OK ||
        create(0, DIRECTINPUT_VERSION, &kIID_IDirectInput8W, (void**)&separate, 0) != DI_OK ||
        device->lpVtbl->QueryInterface(device, &kIID_IDirectInputDevice8W,
                                       (void**)&wide_device) != DI_OK)
        return 0;
    if (wide->lpVtbl->EnumDevices(wide, DI8DEVCLASS_KEYBOARD, enum_device_w, &ok_w, 0) != DI_OK ||
        ansi->lpVtbl->EnumDevices(ansi, DI8DEVCLASS_KEYBOARD, enum_device_a, &ok_a, 0) != DI_OK ||
        !ok_a || !ok_w)
        return 0;
    DIDEVICEINSTANCEA ia;
    DIDEVICEINSTANCEW iw;
    memset(&ia, 0xA5, sizeof(ia));
    memset(&iw, 0xA5, sizeof(iw));
    ia.dwSize = sizeof(ia);
    iw.dwSize = sizeof(iw);
    if (device->lpVtbl->GetDeviceInfo(device, &ia) != DI_OK ||
        wide_device->lpVtbl->GetDeviceInfo(wide_device, &iw) != DI_OK ||
        ia.dwSize != sizeof(ia) || iw.dwSize != sizeof(iw) ||
        lstrcmpA(ia.tszProductName, "Keyboard") != 0 ||
        iw.tszProductName[0] != 'K' || iw.tszProductName[8] != 0 ||
        ia.wUsage != 6 || iw.wUsage != 6)
        return 0;
    ok_a = ok_w = 0;
    if (wide_device->lpVtbl->EnumObjects(wide_device, enum_object_w, &ok_w, DIDFT_ALL) != DI_OK ||
        device->lpVtbl->EnumObjects(device, enum_object_a, &ok_a, DIDFT_ALL) != DI_OK ||
        !ok_a || !ok_w)
        return 0;
    DIDEVICEOBJECTINSTANCEA oa;
    DIDEVICEOBJECTINSTANCEW ow;
    memset(&oa, 0xA5, sizeof(oa));
    memset(&ow, 0xA5, sizeof(ow));
    oa.dwSize = sizeof(oa);
    ow.dwSize = sizeof(ow);
    if (device->lpVtbl->GetObjectInfo(device, &oa, 0x1e, DIPH_BYOFFSET) != DI_OK ||
        wide_device->lpVtbl->GetObjectInfo(wide_device, &ow, 0x1e, DIPH_BYOFFSET) != DI_OK ||
        oa.dwSize != sizeof(oa) || ow.dwSize != sizeof(ow) ||
        !oa.tszName[0] || !ow.tszName[0] ||
        oa.dwFFMaxForce != 0 || ow.dwFFMaxForce != 0 || ow.dwDimension != 0)
        return 0;
    wide_device->lpVtbl->Release(wide_device);
    separate->lpVtbl->Release(separate);
    wide->lpVtbl->Release(wide);
    return 1;
}

void entry(void) {
    HMODULE lib = LoadLibraryA("dinput8.dll");
    if (!lib) {
        out("dinput load failed\n");
        ExitProcess(1);
    }
    DirectInput8CreateFn create =
        (DirectInput8CreateFn)GetProcAddress(lib, "DirectInput8Create");
    if (!create) {
        out("dinput symbol failed\n");
        ExitProcess(2);
    }
    IDirectInput8A* di = 0;
    if (create(0, DIRECTINPUT_VERSION, &kIID_IDirectInput8A, (void**)&di, 0) != DI_OK || !di) {
        out("dinput create failed\n");
        ExitProcess(3);
    }
    IDirectInputDevice8A* dev = 0;
    if (di->lpVtbl->CreateDevice(di, &kGUID_SysKeyboard, &dev, 0) != DI_OK || !dev) {
        out("dinput device failed\n");
        ExitProcess(4);
    }
    if (!interface_layout_test(create, di, dev)) {
        out("dinput interface layouts failed\n");
        ExitProcess(7);
    }
    if (dev->lpVtbl->SetDataFormat(dev, (const DIDATAFORMAT*)1) != DI_OK ||
        dev->lpVtbl->SetCooperativeLevel(dev, 0, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE) != DI_OK ||
        dev->lpVtbl->Acquire(dev) != DI_OK) {
        out("dinput setup failed\n");
        ExitProcess(5);
    }
    BYTE state[256];
    memset(state, 0xff, sizeof(state));
    if (dev->lpVtbl->GetDeviceState(dev, sizeof(state), state) != DI_OK) {
        out("dinput state failed\n");
        ExitProcess(6);
    }
    dev->lpVtbl->Unacquire(dev);
    dev->lpVtbl->Release(dev);
    di->lpVtbl->Release(di);
    out("dinput ok\n");
    ExitProcess(0);
}
