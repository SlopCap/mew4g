#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <objbase.h>
#include <dinput.h>

static const GUID kCLSID_DirectInput8 = {0x25E609E4, 0xB259, 0x11CF,
    {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID kIID_IDirectInput8A = {0xBF798030, 0x483A, 0x4DA2,
    {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
static const GUID kIID_IDirectInput8W = {0xBF798031, 0x483A, 0x4DA2,
    {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
static const GUID kGUID_SysKeyboard = {0x6F1D2B61, 0xD5A0, 0x11CF,
    {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    if (FAILED(CoInitialize(0))) { out("dinputcom init failed\n"); ExitProcess(1); }
    IDirectInput8A* di = 0;
    HRESULT hr = CoCreateInstance(&kCLSID_DirectInput8, 0, CLSCTX_INPROC_SERVER,
                                  &kIID_IDirectInput8A, (void**)&di);
    if (FAILED(hr) || !di) { out("dinputcom create failed\n"); ExitProcess(2); }
    IDirectInputDevice8A* dev = 0;
    if (di->lpVtbl->CreateDevice(di, &kGUID_SysKeyboard, &dev, 0) != DI_OK || !dev) {
        out("dinputcom device failed\n");
        ExitProcess(3);
    }
    if (dev->lpVtbl->SetDataFormat(dev, (const DIDATAFORMAT*)1) != DI_OK ||
        dev->lpVtbl->Acquire(dev) != DI_OK) {
        out("dinputcom setup failed\n");
        ExitProcess(4);
    }
    BYTE state[256];
    if (dev->lpVtbl->GetDeviceState(dev, sizeof(state), state) != DI_OK) {
        out("dinputcom state failed\n");
        ExitProcess(5);
    }
    dev->lpVtbl->Unacquire(dev);
    dev->lpVtbl->Release(dev);
    di->lpVtbl->Release(di);

    IDirectInput8W* wide = 0;
    IDirectInputDevice8W* wide_dev = 0;
    if (CoCreateInstance(&kCLSID_DirectInput8, 0, CLSCTX_INPROC_SERVER,
                         &kIID_IDirectInput8W, (void**)&wide) != DI_OK || !wide ||
        wide->lpVtbl->CreateDevice(wide, &kGUID_SysKeyboard, &wide_dev, 0) != DI_OK)
        { out("dinputcom wide create failed\n"); ExitProcess(6); }
    DIDEVICEINSTANCEW wide_info;
    memset(&wide_info, 0xA5, sizeof(wide_info));
    wide_info.dwSize = sizeof(wide_info);
    if (wide_dev->lpVtbl->GetDeviceInfo(wide_dev, &wide_info) != DI_OK ||
        wide_info.dwSize != sizeof(wide_info) || wide_info.tszProductName[0] != 'K' ||
        wide_info.tszProductName[8] != 0 || wide_info.wUsage != 6)
        { out("dinputcom wide info failed\n"); ExitProcess(7); }
    wide_dev->lpVtbl->Release(wide_dev);
    wide->lpVtbl->Release(wide);

    MULTI_QI results[2] = {{&kIID_IDirectInput8A, 0, 0}, {&kIID_IDirectInput8W, 0, 0}};
    if (CoCreateInstanceEx(&kCLSID_DirectInput8, 0, CLSCTX_INPROC_SERVER, 0, 2, results) != S_OK ||
        results[0].hr != S_OK || results[1].hr != S_OK || !results[0].pItf || !results[1].pItf)
        { out("dinputcom multi create failed\n"); ExitProcess(8); }
    IDirectInput8A* multi_a = (IDirectInput8A*)results[0].pItf;
    IDirectInput8W* multi_w = (IDirectInput8W*)results[1].pItf;
    void* identity_a = 0;
    void* identity_w = 0;
    static const GUID unknown = {0, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
    if (multi_a->lpVtbl->QueryInterface(multi_a, &unknown, &identity_a) != S_OK ||
        multi_w->lpVtbl->QueryInterface(multi_w, &unknown, &identity_w) != S_OK ||
        identity_a != identity_w)
        { out("dinputcom identity failed\n"); ExitProcess(9); }
    ((IUnknown*)identity_a)->lpVtbl->Release((IUnknown*)identity_a);
    ((IUnknown*)identity_w)->lpVtbl->Release((IUnknown*)identity_w);
    multi_a->lpVtbl->Release(multi_a);
    multi_w->lpVtbl->Release(multi_w);
    CoUninitialize();
    out("dinputcom ok\n");
    ExitProcess(0);
}
