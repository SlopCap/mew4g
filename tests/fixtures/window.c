#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>

static HWND g_enum_target, g_enum_child;
static int g_enum_target_seen, g_enum_child_seen;
static HWND g_destroy_parent, g_destroy_child, g_destroy_reentrant;
static HWND g_affinity_win;
static HANDLE g_affinity_ready, g_affinity_done;
static char g_destroy_log[8];
static int g_destroy_log_n, g_reentrant_ok;

static BOOL CALLBACK enum_check(HWND w, LPARAM lp) {
    (void)lp;
    if (w == g_enum_target)
        g_enum_target_seen++;
    if (w == g_enum_child)
        g_enum_child_seen++;
    return TRUE;
}

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static int clipboard_test(void) {
    HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, 16);
    if (!data || !OpenClipboard(0) || !EmptyClipboard() ||
        !SetClipboardData(CF_TEXT, data) || !GetClipboardData(CF_TEXT) ||
        !EmptyClipboard() || IsClipboardFormatAvailable(CF_TEXT) ||
        GetClipboardData(CF_TEXT) || !CloseClipboard()) return 0;
    GlobalFree(data);
    return 1;
}

static int last_input_test(void) {
    if (!clipboard_test()) return 0;
    LASTINPUTINFO info = {sizeof(info), 0};
    INPUT input = {0};
    DWORD tick, first;
    if (!GetLastInputInfo(&info)) return 0;
    first = info.dwTime;
    Sleep(30);
    if (!GetLastInputInfo(&info) || info.dwTime != first) return 0;
    info.cbSize = sizeof(info) + 4;
    if (GetLastInputInfo(&info)) return 0;
    info.cbSize = sizeof(info);
    tick = GetTickCount();
    keybd_event('A', 0, 0, 0);
    if (!GetLastInputInfo(&info) || info.dwTime - tick > GetTickCount() - tick) return 0;
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = 'B';
    input.ki.time = 12345;
    if (SendInput(1, &input, sizeof(input)) != 1 ||
        !GetLastInputInfo(&info) || info.dwTime != 12345) return 0;
    input.ki.wVk = 0;
    input.ki.wScan = 'C';
    input.ki.dwFlags = KEYEVENTF_UNICODE;
    input.ki.time = 12346;
    if (SendInput(1, &input, sizeof(input)) != 1 ||
        !GetLastInputInfo(&info) || info.dwTime != 12346) return 0;
    input.type = INPUT_MOUSE;
    input.mi.dx = 0;
    input.mi.dy = 0;
    input.mi.mouseData = 0;
    input.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    input.mi.time = 12347;
    if (SendInput(1, &input, sizeof(input)) != 1 ||
        !GetLastInputInfo(&info) || info.dwTime != 12347) return 0;
    tick = GetTickCount();
    mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);
    return GetLastInputInfo(&info) && info.dwTime - tick <= GetTickCount() - tick;
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    (void)wp;
    (void)lp;
    switch (msg) {
    case WM_CREATE:
        out("wm_create\n");
        return 0;
    case WM_PAINT:
        out("wm_paint\n");
        return 0;
    case WM_CLOSE:
        out("wm_close\n");
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        out("wm_destroy\n");
        if (hwnd == g_destroy_parent || hwnd == g_destroy_child) {
            if (g_destroy_log_n < (int)sizeof(g_destroy_log))
                g_destroy_log[g_destroy_log_n++] =
                    hwnd == g_destroy_parent ? 'P' : 'C';
        }
        if (hwnd == g_destroy_reentrant)
            g_reentrant_ok = DestroyWindow(hwnd) ? 1 : 0;
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcA(hwnd, msg, wp, lp);
    }
}

static DWORD WINAPI affinity_worker(void* arg) {
    (void)arg;
    g_affinity_win = CreateWindowExA(0, "TestClass", "Affinity", WS_OVERLAPPEDWINDOW,
                                     0, 0, 100, 80, 0, 0, 0, 0);
    SetEvent(g_affinity_ready);
    WaitForSingleObject(g_affinity_done, 2000);
    if (g_affinity_win)
        DestroyWindow(g_affinity_win);
    return 0;
}

static int raw_input_test(HWND h) {
    RAWINPUTDEVICE device = {1, 6, 0, h};
    if (!RegisterRawInputDevices(&device, 1, sizeof(device)))
        return 0;

    MSG msg;
    RAWINPUT input;
    UINT size;
    // Keep the first batch of WM_INPUT messages queued while removing only
    // their legacy key messages, then inject another batch. None of the old
    // packets may be overwritten by the newer ones.
    for (int batch = 0; batch < 2; batch++) {
        for (int i = 0; i < 150; i++)
            keybd_event('A', 0x1e, 0, 0);
        while (PeekMessageA(&msg, h, WM_KEYDOWN, WM_KEYDOWN, PM_REMOVE)) {}
    }
    for (int i = 0; i < 300; i++) {
        if (!PeekMessageA(&msg, h, WM_INPUT, WM_INPUT, PM_REMOVE))
            return 0;
        size = sizeof(input);
        if (GetRawInputData((HRAWINPUT)msg.lParam, RID_INPUT, &input, &size,
                            sizeof(RAWINPUTHEADER)) == (UINT)-1 ||
            input.header.dwType != RIM_TYPEKEYBOARD || input.data.keyboard.VKey != 'A')
            return 0;
    }
    // Removing a message does not end the packet's lifetime. Keep one
    // unread while enough newer packets are processed to wrap the slot ring.
    keybd_event('B', 0x30, 0, 0);
    MSG delayed;
    if (!PeekMessageA(&delayed, h, WM_INPUT, WM_INPUT, PM_REMOVE))
        return 0;
    PeekMessageA(&msg, h, WM_KEYDOWN, WM_KEYDOWN, PM_REMOVE);
    // Exercise generation and slot wrap after thousands of events.
    for (int i = 0; i < 9000; i++) {
        keybd_event('A', 0x1e, 0, 0);
        if (!PeekMessageA(&msg, h, WM_INPUT, WM_INPUT, PM_REMOVE))
            return 0;
        size = sizeof(input);
        if (GetRawInputData((HRAWINPUT)msg.lParam, RID_INPUT, &input, &size,
                            sizeof(RAWINPUTHEADER)) == (UINT)-1 ||
            input.header.dwType != RIM_TYPEKEYBOARD || input.data.keyboard.VKey != 'A')
            return 0;
        PeekMessageA(&msg, h, WM_KEYDOWN, WM_KEYDOWN, PM_REMOVE);
    }
    size = sizeof(input);
    if (GetRawInputData((HRAWINPUT)delayed.lParam, RID_INPUT, &input, &size,
                        sizeof(RAWINPUTHEADER)) == (UINT)-1 ||
        input.header.dwType != RIM_TYPEKEYBOARD || input.data.keyboard.VKey != 'B')
        return 0;
    device.dwFlags = RIDEV_REMOVE;
    device.hwndTarget = 0;
    return RegisterRawInputDevices(&device, 1, sizeof(device)) != 0;
}

static int dinput_keyboard_test(void) {
    static const GUID iid = {0xBF798030, 0x483A, 0x4DA2,
        {0x99, 0xBD, 0x48, 0x05, 0x87, 0x06, 0x12, 0x68}};
    static const GUID keyboard = {0x6F1D2B61, 0xD5A0, 0x11CF,
        {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
    typedef HRESULT (WINAPI *CreateFn)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    HMODULE lib = LoadLibraryA("dinput8.dll");
    CreateFn create = lib ? (CreateFn)GetProcAddress(lib, "DirectInput8Create") : 0;
    IDirectInput8A* di = 0;
    IDirectInputDevice8A* dev = 0;
    // The raw-input stress above leaves these synthetic keys held.
    keybd_event('A', 0x1e, KEYEVENTF_KEYUP, 0);
    keybd_event('B', 0x30, KEYEVENTF_KEYUP, 0);
    if (!create || create(0, DIRECTINPUT_VERSION, &iid, (void**)&di, 0) != DI_OK ||
        di->lpVtbl->CreateDevice(di, &keyboard, &dev, 0) != DI_OK ||
        dev->lpVtbl->SetDataFormat(dev, (const DIDATAFORMAT*)1) != DI_OK ||
        dev->lpVtbl->Acquire(dev) != DI_OK)
        return 0;
    BYTE state[256];
    DIDEVICEOBJECTDATA events[4];
    DWORD count = 4;
    keybd_event('A', 0x1e, 0, 0);
    if (dev->lpVtbl->GetDeviceState(dev, sizeof(state), state) != DI_OK ||
        !(state[0x1e] & 0x80) ||
        dev->lpVtbl->GetDeviceData(dev, sizeof(events[0]), events, &count, 0) != DI_OK ||
        count != 1 || events[0].dwOfs != 0x1e || events[0].dwData != 0x80)
        return 0;
    keybd_event('A', 0x1e, KEYEVENTF_KEYUP, 0);
    if (dev->lpVtbl->GetDeviceState(dev, sizeof(state), state) != DI_OK || state[0x1e])
        return 0;
    dev->lpVtbl->Unacquire(dev);
    dev->lpVtbl->Release(dev);
    di->lpVtbl->Release(di);
    return 1;
}

// Just Cause 2 uses the standard DIMOUSESTATE2 format: each button has
// DIDFT_ANYINSTANCE rather than a fixed instance number.
static int dinput_mouse_test(void) {
    static const GUID iid = {0xBF798030, 0x483A, 0x4DA2,
        {0x99, 0xBD, 0x48, 0x05, 0x87, 0x06, 0x12, 0x68}};
    static const GUID mouse = {0x6F1D2B60, 0xD5A0, 0x11CF,
        {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
    static const GUID xaxis = {0xA36D02E0, 0xC9F3, 0x11CF,
        {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
    static const GUID yaxis = {0xA36D02E1, 0xC9F3, 0x11CF,
        {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
    static const GUID zaxis = {0xA36D02E2, 0xC9F3, 0x11CF,
        {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
    DIOBJECTDATAFORMAT objects[11] = {
        {&xaxis, 0, DIDFT_AXIS | DIDFT_ANYINSTANCE, 0},
        {&yaxis, 4, DIDFT_AXIS | DIDFT_ANYINSTANCE, 0},
        {&zaxis, 8, DIDFT_AXIS | DIDFT_ANYINSTANCE | DIDFT_OPTIONAL, 0},
    };
    for (DWORD i = 0; i < 8; i++) {
        objects[3 + i].pguid = 0;
        objects[3 + i].dwOfs = 12 + i;
        objects[3 + i].dwType = DIDFT_BUTTON | DIDFT_ANYINSTANCE |
                                (i >= 2 ? DIDFT_OPTIONAL : 0);
        objects[3 + i].dwFlags = 0;
    }
    DIDATAFORMAT format = {sizeof(format), sizeof(objects[0]), DIDF_RELAXIS,
                           sizeof(DIMOUSESTATE2), 11, objects};
    typedef HRESULT (WINAPI *CreateFn)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    HMODULE lib = LoadLibraryA("dinput8.dll");
    CreateFn create = lib ? (CreateFn)GetProcAddress(lib, "DirectInput8Create") : 0;
    IDirectInput8A* di = 0;
    IDirectInputDevice8A* dev = 0;
    if (!create || create(0, DIRECTINPUT_VERSION, &iid, (void**)&di, 0) != DI_OK ||
        di->lpVtbl->CreateDevice(di, &mouse, &dev, 0) != DI_OK ||
        dev->lpVtbl->SetDataFormat(dev, &format) != DI_OK ||
        dev->lpVtbl->Acquire(dev) != DI_OK)
        return 0;
    DIMOUSESTATE2 state;
    mouse_event(MOUSEEVENTF_LEFTDOWN | MOUSEEVENTF_RIGHTDOWN, 0, 0, 0, 0);
    if (dev->lpVtbl->GetDeviceState(dev, sizeof(state), &state) != DI_OK ||
        state.rgbButtons[0] != 0x80 || state.rgbButtons[1] != 0x80 ||
        state.rgbButtons[2] != 0)
        return 0;
    mouse_event(MOUSEEVENTF_LEFTUP | MOUSEEVENTF_RIGHTUP | MOUSEEVENTF_MIDDLEDOWN,
                0, 0, 0, 0);
    if (dev->lpVtbl->GetDeviceState(dev, sizeof(state), &state) != DI_OK ||
        state.rgbButtons[0] != 0 || state.rgbButtons[1] != 0 ||
        state.rgbButtons[2] != 0x80)
        return 0;
    mouse_event(MOUSEEVENTF_MIDDLEUP, 0, 0, 0, 0);

    // Explicit and wildcard instances may be mixed and mapped to custom offsets.
    objects[3].dwOfs = 15;
    objects[3].dwType = DIDFT_PSHBUTTON | DIDFT_ANYINSTANCE;
    objects[4].dwOfs = 12;
    objects[4].dwType = DIDFT_BUTTON | DIDFT_MAKEINSTANCE(0);
    objects[6].dwOfs = 13;
    if (dev->lpVtbl->Unacquire(dev) != DI_OK ||
        dev->lpVtbl->SetDataFormat(dev, &format) != DI_OK ||
        dev->lpVtbl->Acquire(dev) != DI_OK)
        return 0;
    mouse_event(MOUSEEVENTF_LEFTDOWN | MOUSEEVENTF_RIGHTDOWN, 0, 0, 0, 0);
    if (dev->lpVtbl->GetDeviceState(dev, sizeof(state), &state) != DI_OK ||
        state.rgbButtons[0] != 0x80 || state.rgbButtons[3] != 0x80)
        return 0;
    mouse_event(MOUSEEVENTF_LEFTUP | MOUSEEVENTF_RIGHTUP, 0, 0, 0, 0);
    dev->lpVtbl->Unacquire(dev);
    dev->lpVtbl->Release(dev);
    di->lpVtbl->Release(di);
    return 1;
}

// Buffered GetDeviceData: every device has its own queue, dwOfs follows the
// guest's installed format, and dropped events surface as DI_BUFFEROVERFLOW.
static int dinput_buffered_test(void) {
    static const GUID iid = {0xBF798030, 0x483A, 0x4DA2,
        {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
    static const GUID keyboard = {0x6F1D2B61, 0xD5A0, 0x11CF,
        {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
    static const GUID mouse = {0x6F1D2B60, 0xD5A0, 0x11CF,
        {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
    typedef HRESULT (WINAPI *CreateFn)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    HMODULE lib = LoadLibraryA("dinput8.dll");
    CreateFn create = lib ? (CreateFn)GetProcAddress(lib, "DirectInput8Create") : 0;
    IDirectInput8A* di = 0;
    if (!create || create(0, DIRECTINPUT_VERSION, &iid, (void**)&di, 0) != DI_OK || !di)
        return 0;

    // Two keyboards: draining one must not consume the other's events.
    IDirectInputDevice8A* ka = 0;
    IDirectInputDevice8A* kb = 0;
    if (di->lpVtbl->CreateDevice(di, &keyboard, &ka, 0) != DI_OK ||
        di->lpVtbl->CreateDevice(di, &keyboard, &kb, 0) != DI_OK)
        return 0;
    if (ka->lpVtbl->SetDataFormat(ka, (const DIDATAFORMAT*)1) != DI_OK ||
        kb->lpVtbl->SetDataFormat(kb, (const DIDATAFORMAT*)1) != DI_OK ||
        ka->lpVtbl->Acquire(ka) != DI_OK || kb->lpVtbl->Acquire(kb) != DI_OK)
        return 0;
    DIDEVICEOBJECTDATA ev[8];
    DWORD count = 8;
    keybd_event('A', 0x1e, 0, 0);
    if (ka->lpVtbl->GetDeviceData(ka, sizeof(ev[0]), ev, &count, 0) != DI_OK ||
        count != 1 || ev[0].dwOfs != 0x1e || ev[0].dwData != 0x80)
        return 0;
    count = 8;
    if (kb->lpVtbl->GetDeviceData(kb, sizeof(ev[0]), ev, &count, 0) != DI_OK ||
        count != 1 || ev[0].dwOfs != 0x1e || ev[0].dwData != 0x80)
        return 0; // the first device consumed it, the second still sees it
    keybd_event('A', 0x1e, KEYEVENTF_KEYUP, 0);
    ka->lpVtbl->Unacquire(ka);
    kb->lpVtbl->Unacquire(kb);
    ka->lpVtbl->Release(ka);
    kb->lpVtbl->Release(kb);

    // Custom mouse format: buttons at offsets the guest chose.
    static DIOBJECTDATAFORMAT objects[2];
    objects[0].pguid = 0;
    objects[0].dwOfs = 20;
    objects[0].dwType = DIDFT_BUTTON | DIDFT_MAKEINSTANCE(0);
    objects[0].dwFlags = 0;
    objects[1].pguid = 0;
    objects[1].dwOfs = 21;
    objects[1].dwType = DIDFT_BUTTON | DIDFT_MAKEINSTANCE(1);
    objects[1].dwFlags = 0;
    DIDATAFORMAT format = {sizeof(format), sizeof(objects[0]), DIDF_RELAXIS,
                           24, 2, objects};
    IDirectInputDevice8A* md = 0;
    if (di->lpVtbl->CreateDevice(di, &mouse, &md, 0) != DI_OK ||
        md->lpVtbl->SetDataFormat(md, &format) != DI_OK ||
        md->lpVtbl->Acquire(md) != DI_OK)
        return 0;
    mouse_event(MOUSEEVENTF_LEFTDOWN | MOUSEEVENTF_RIGHTDOWN, 0, 0, 0, 0);
    count = 8;
    if (md->lpVtbl->GetDeviceData(md, sizeof(ev[0]), ev, &count, 0) != DI_OK ||
        count != 2 || ev[0].dwOfs != 20 || ev[0].dwData != 0x80 ||
        ev[1].dwOfs != 21 || ev[1].dwData != 0x80)
        return 0;
    mouse_event(MOUSEEVENTF_LEFTUP | MOUSEEVENTF_RIGHTUP, 0, 0, 0, 0);
    count = 8;
    md->lpVtbl->GetDeviceData(md, sizeof(ev[0]), ev, &count, 0);

    // The format now describes only the left button: a right-button transition
    // is not part of the device's data and must not be reported at all.
    format.dwNumObjs = 1;
    if (md->lpVtbl->SetDataFormat(md, &format) != DI_OK)
        return 0;
    mouse_event(MOUSEEVENTF_RIGHTDOWN, 0, 0, 0, 0);
    count = 8;
    if (md->lpVtbl->GetDeviceData(md, sizeof(ev[0]), ev, &count, 0) != DI_OK || count != 0)
        return 0;
    mouse_event(MOUSEEVENTF_RIGHTUP, 0, 0, 0, 0);
    md->lpVtbl->Unacquire(md);
    md->lpVtbl->Release(md);

    // A full buffer drops the oldest events and says so on the next read.
    IDirectInputDevice8A* ov = 0;
    if (di->lpVtbl->CreateDevice(di, &keyboard, &ov, 0) != DI_OK ||
        ov->lpVtbl->SetDataFormat(ov, (const DIDATAFORMAT*)1) != DI_OK ||
        ov->lpVtbl->Acquire(ov) != DI_OK)
        return 0;
    for (int i = 0; i < 300; i++)
        keybd_event('B', 0x30, (i & 1) ? KEYEVENTF_KEYUP : 0, 0);
    static DIDEVICEOBJECTDATA many[300];
    count = 300;
    HRESULT hr = ov->lpVtbl->GetDeviceData(ov, sizeof(many[0]), many, &count, 0);
    if (!SUCCEEDED(hr) || hr == DI_OK || count != 256)
        return 0; // DI_BUFFEROVERFLOW: success severity, but not DI_OK
    count = 300;
    if (ov->lpVtbl->GetDeviceData(ov, sizeof(many[0]), many, &count, 0) != DI_OK ||
        count != 0)
        return 0; // the overflow is reported once, and the queue is then empty
    ov->lpVtbl->Unacquire(ov);
    ov->lpVtbl->Release(ov);

    // A configured DIPROP_BUFFERSIZE caps the queue itself, so the third
    // event drops the first and the read reports the overflow.
    IDirectInputDevice8A* capped = 0;
    if (di->lpVtbl->CreateDevice(di, &keyboard, &capped, 0) != DI_OK ||
        capped->lpVtbl->SetDataFormat(capped, (const DIDATAFORMAT*)1) != DI_OK)
        return 0;
    DIPROPDWORD pd = {};
    pd.diph.dwSize = sizeof(pd);
    pd.diph.dwHeaderSize = sizeof(DIPROPHEADER);
    pd.dwData = 2;
    if (capped->lpVtbl->SetProperty(capped, DIPROP_BUFFERSIZE,
                                    (const DIPROPHEADER*)&pd) != DI_OK ||
        capped->lpVtbl->Acquire(capped) != DI_OK)
        return 0;
    for (int i = 0; i < 3; i++)
        keybd_event('C', 0x2e, (i == 1) ? KEYEVENTF_KEYUP : 0, 0);
    count = 8;
    hr = capped->lpVtbl->GetDeviceData(capped, sizeof(ev[0]), ev, &count, 0);
    if (!SUCCEEDED(hr) || hr == DI_OK || count != 2)
        return 0;
    count = 8;
    if (capped->lpVtbl->GetDeviceData(capped, sizeof(ev[0]), ev, &count, 0) != DI_OK ||
        count != 0)
        return 0;
    capped->lpVtbl->Unacquire(capped);
    capped->lpVtbl->Release(capped);

    di->lpVtbl->Release(di);
    return 1;
}

// GetAsyncKeyState follows the physical device, so it sees a transition with
// no message pump at all, while GetKeyState follows the message queue: the
// transition lands when the message is retrieved, not when it is dispatched.
static int key_state_test(void) {
    MSG msg;
    // The tests above leave synthetic key messages queued; drain them so the
    // first key message retrieved below is ours.
    while (PeekMessageA(&msg, 0, WM_KEYDOWN, WM_SYSKEYUP, PM_REMOVE)) {}

    keybd_event('K', 0x25, 0, 0);
    SHORT async = GetAsyncKeyState('K');
    if (!(async & 0x8000) || !(async & 1))
        return 0; // polling sees the press and its edge without pumping
    if (GetKeyState('K') & 0x8000)
        return 0; // the message has not been retrieved yet

    if (!PeekMessageA(&msg, 0, WM_KEYDOWN, WM_SYSKEYUP, PM_REMOVE) ||
        msg.message != WM_KEYDOWN || msg.wParam != 'K')
        return 0;
    BYTE ks[256];
    if (!(GetKeyState('K') & 0x8000) || !GetKeyboardState(ks) || !(ks['K'] & 0x80))
        return 0;

    keybd_event('K', 0x25, KEYEVENTF_KEYUP, 0);
    if (GetAsyncKeyState('K') & 0x8000)
        return 0; // released physically right away
    if (!(GetKeyState('K') & 0x8000))
        return 0; // ...but the key-up is still in the queue
    if (!PeekMessageA(&msg, 0, WM_KEYDOWN, WM_SYSKEYUP, PM_REMOVE) ||
        msg.message != WM_KEYUP)
        return 0;
    return (GetKeyState('K') & 0x8000) == 0;
}

// VK_SHIFT/VK_CONTROL/VK_MENU mirror either physical side. Releasing one of
// two held sides must leave the generic key (and MK_SHIFT/MK_CONTROL in mouse
// messages, which read only that slot) down while the other side is held.
static int overlapping_modifier_test(void) {
    MSG msg;
    while (PeekMessageA(&msg, 0, 0x0100, 0x0109, PM_REMOVE)) {}
    while (PeekMessageA(&msg, 0, 0x0200, 0x020e, PM_REMOVE)) {}

    keybd_event(VK_SHIFT, 0x2A, 0, 0); // left shift
    keybd_event(VK_SHIFT, 0x36, 0, 0); // right shift
    while (PeekMessageA(&msg, 0, 0x0100, 0x0109, PM_REMOVE)) {}
    keybd_event(VK_SHIFT, 0x2A, KEYEVENTF_KEYUP, 0);
    while (PeekMessageA(&msg, 0, 0x0100, 0x0109, PM_REMOVE)) {}

    BYTE ks[256];
    if (!(GetKeyState(VK_SHIFT) & 0x8000))
        return 0;
    if (!(GetAsyncKeyState(VK_SHIFT) & 0x8000))
        return 0;
    if (!GetKeyboardState(ks) || !(ks[VK_SHIFT] & 0x80))
        return 0;
    if (!(ks[VK_RSHIFT] & 0x80) || (ks[VK_LSHIFT] & 0x80))
        return 0;

    mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0);
    if (!PeekMessageA(&msg, 0, WM_LBUTTONDOWN, WM_LBUTTONDOWN, PM_REMOVE) ||
        !(msg.wParam & MK_SHIFT))
        return 0;
    mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);

    keybd_event(VK_CONTROL, 0x1D, 0, 0); // left ctrl
    keybd_event(VK_CONTROL, 0x9D, KEYEVENTF_EXTENDEDKEY, 0); // right ctrl
    while (PeekMessageA(&msg, 0, 0x0100, 0x0109, PM_REMOVE)) {}
    keybd_event(VK_CONTROL, 0x1D, KEYEVENTF_KEYUP, 0);
    while (PeekMessageA(&msg, 0, 0x0100, 0x0109, PM_REMOVE)) {}
    if (!(GetKeyState(VK_CONTROL) & 0x8000))
        return 0;

    mouse_event(MOUSEEVENTF_RIGHTDOWN, 0, 0, 0, 0);
    int ok = PeekMessageA(&msg, 0, WM_RBUTTONDOWN, WM_RBUTTONDOWN, PM_REMOVE) &&
             (msg.wParam & MK_CONTROL);
    mouse_event(MOUSEEVENTF_RIGHTUP, 0, 0, 0, 0);

    // Release what is still held and drain, so later tests start clean.
    keybd_event(VK_SHIFT, 0x36, KEYEVENTF_KEYUP, 0);
    keybd_event(VK_CONTROL, 0x9D, KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP, 0);
    while (PeekMessageA(&msg, 0, 0x0100, 0x0109, PM_REMOVE)) {}
    while (PeekMessageA(&msg, 0, 0x0200, 0x020e, PM_REMOVE)) {}
    return ok;
}

// Registration flags are validated the way Windows validates them, and a
// WM_INPUT packet the guest has already peeked must not be rewritten by later
// motion: the newer delta belongs in a new packet.
static int raw_flag_test(HWND h) {
    MSG msg;
    while (PeekMessageA(&msg, 0, WM_INPUT, WM_INPUT, PM_REMOVE)) {}
    while (PeekMessageA(&msg, 0, 0x0200, 0x020e, PM_REMOVE)) {}

    RAWINPUTDEVICE device = {1, 6, 0, h};
    // RIDEV_REMOVE must not name a target window, RIDEV_INPUTSINK must.
    device.dwFlags = RIDEV_REMOVE;
    device.hwndTarget = h;
    if (RegisterRawInputDevices(&device, 1, sizeof(device)) ||
        GetLastError() != ERROR_INVALID_PARAMETER)
        return 0;
    device.dwFlags = RIDEV_INPUTSINK;
    device.hwndTarget = 0;
    if (RegisterRawInputDevices(&device, 1, sizeof(device)) ||
        GetLastError() != ERROR_INVALID_PARAMETER)
        return 0;
    // The rejected calls registered nothing: no WM_INPUT for this key.
    keybd_event('C', 0x2e, 0, 0);
    if (!PeekMessageA(&msg, 0, WM_KEYDOWN, WM_KEYDOWN, PM_REMOVE))
        return 0;
    if (PeekMessageA(&msg, 0, WM_INPUT, WM_INPUT, PM_REMOVE))
        return 0;
    keybd_event('C', 0x2e, KEYEVENTF_KEYUP, 0);
    while (PeekMessageA(&msg, 0, 0x0100, 0x0109, PM_REMOVE)) {}

    RAWINPUTDEVICE mouse = {1, 2, 0, h};
    if (!RegisterRawInputDevices(&mouse, 1, sizeof(mouse)))
        return 0;
    mouse_event(MOUSEEVENTF_MOVE, 10, 5, 0, 0);
    if (!PeekMessageA(&msg, 0, WM_INPUT, WM_INPUT, PM_NOREMOVE))
        return 0;
    HRAWINPUT first = (HRAWINPUT)msg.lParam;
    // This motion arrives while that packet has only been peeked, not read.
    mouse_event(MOUSEEVENTF_MOVE, 7, 0, 0, 0);

    if (!PeekMessageA(&msg, 0, WM_INPUT, WM_INPUT, PM_REMOVE) ||
        (HRAWINPUT)msg.lParam != first)
        return 0;
    RAWINPUT input;
    UINT size = sizeof(input);
    if (GetRawInputData(first, RID_INPUT, &input, &size, sizeof(RAWINPUTHEADER)) == (UINT)-1 ||
        input.header.dwType != RIM_TYPEMOUSE ||
        input.data.mouse.lLastX != 10 || input.data.mouse.lLastY != 5)
        return 0;
    // ...and the newer motion was not lost with it.
    if (!PeekMessageA(&msg, 0, WM_INPUT, WM_INPUT, PM_REMOVE))
        return 0;
    size = sizeof(input);
    int ok = GetRawInputData((HRAWINPUT)msg.lParam, RID_INPUT, &input, &size,
                             sizeof(RAWINPUTHEADER)) != (UINT)-1 &&
             input.header.dwType == RIM_TYPEMOUSE &&
             input.data.mouse.lLastX == 7 && input.data.mouse.lLastY == 0;

    mouse.dwFlags = RIDEV_REMOVE;
    mouse.hwndTarget = 0;
    if (!RegisterRawInputDevices(&mouse, 1, sizeof(mouse)))
        return 0;
    while (PeekMessageA(&msg, 0, WM_INPUT, WM_INPUT, PM_REMOVE)) {}
    while (PeekMessageA(&msg, 0, 0x0200, 0x020e, PM_REMOVE)) {}
    return ok;
}

// Characters have exactly one source: the layout-aware text path. A printable
// key must not also be translated into a (US-layout) character, while the
// editing keys, which text input never reports, still become WM_CHAR.
static int translate_char_test(void) {
    MSG msg;
    while (PeekMessageA(&msg, 0, 0x0100, 0x0109, PM_REMOVE)) {}

    keybd_event('A', 0x1e, 0, 0);
    if (!PeekMessageA(&msg, 0, WM_KEYDOWN, WM_KEYDOWN, PM_REMOVE) || msg.wParam != 'A')
        return 0;
    if (TranslateMessage(&msg))
        return 0; // would post a second 'a' next to the text input one
    if (PeekMessageA(&msg, 0, WM_CHAR, WM_CHAR, PM_REMOVE))
        return 0;
    keybd_event('A', 0x1e, KEYEVENTF_KEYUP, 0);

    keybd_event(VK_RETURN, 0x1C, 0, 0);
    if (!PeekMessageA(&msg, 0, WM_KEYDOWN, WM_KEYDOWN, PM_REMOVE) ||
        msg.wParam != VK_RETURN || !TranslateMessage(&msg) ||
        !PeekMessageA(&msg, 0, WM_CHAR, WM_CHAR, PM_REMOVE) || msg.wParam != '\r' ||
        PeekMessageA(&msg, 0, WM_CHAR, WM_CHAR, PM_REMOVE))
        return 0;
    keybd_event(VK_RETURN, 0x1C, KEYEVENTF_KEYUP, 0);

    keybd_event(VK_BACK, 0x0E, 0, 0);
    if (!PeekMessageA(&msg, 0, WM_KEYDOWN, WM_KEYDOWN, PM_REMOVE) ||
        !TranslateMessage(&msg) ||
        !PeekMessageA(&msg, 0, WM_CHAR, WM_CHAR, PM_REMOVE) || msg.wParam != 0x08)
        return 0;
    keybd_event(VK_BACK, 0x0E, KEYEVENTF_KEYUP, 0);

    // Ctrl+letter is a control character on every layout, not text.
    keybd_event(VK_CONTROL, 0x1D, 0, 0);
    if (!PeekMessageA(&msg, 0, WM_KEYDOWN, WM_KEYDOWN, PM_REMOVE))
        return 0; // retrieving the ctrl key message applies the queue state
    keybd_event('A', 0x1e, 0, 0);
    if (!PeekMessageA(&msg, 0, WM_KEYDOWN, WM_KEYDOWN, PM_REMOVE) ||
        !TranslateMessage(&msg) ||
        !PeekMessageA(&msg, 0, WM_CHAR, WM_CHAR, PM_REMOVE) || msg.wParam != 0x01)
        return 0;
    keybd_event('A', 0x1e, KEYEVENTF_KEYUP, 0);
    keybd_event(VK_CONTROL, 0x1D, KEYEVENTF_KEYUP, 0);
    while (PeekMessageA(&msg, 0, 0x0100, 0x0109, PM_REMOVE)) {}
    return 1;
}

// SR2 uses wide formatting to construct key-image names, and translates
// DirectInput scan codes through MapVirtualKeyExW/ToAsciiEx for text fields.
static int keyboard_format_test(void) {
    static const WCHAR fmt[] = {'u','i','_','c','t','r','l','_','P','C','_','k','e','y','_',
                                '%','s',0};
    static const WCHAR esc[] = {'e','s','c',0};
    static const WCHAR expected[] = {'u','i','_','c','t','r','l','_','P','C','_','k','e','y',
                                     '_','e','s','c',0};
    WCHAR buf[128];
    if (wsprintfW(buf, fmt, esc) != 18 || lstrcmpW(buf, expected) != 0)
        return 0;
    BYTE state[256] = {0};
    WORD ch = 0;
    HKL layout = GetKeyboardLayout(0);
    UINT vk = MapVirtualKeyExW(0x1e, 1, layout);
    if (vk != 'A' || ToAsciiEx(vk, 0x1e, state, &ch, 0, layout) != 1 || ch != 'a')
        return 0;
    state[VK_SHIFT] = 0x80;
    ch = 0;
    if (ToAsciiEx(vk, 0x1e, state, &ch, 0, layout) != 1 || ch != 'A')
        return 0;
    return 1;
}

void entry(void) {
    if (!last_input_test()) {
        out("window last input time failed\n"); ExitProcess(21);
    }
    if (!SetDoubleClickTime(350) || GetDoubleClickTime() != 350 ||
        !SystemParametersInfoA(SPI_SETDOUBLECLICKTIME, 700, NULL, 0) || GetDoubleClickTime() != 700 ||
        !SetDoubleClickTime(6000) || GetDoubleClickTime() != 5000 ||
        !SetDoubleClickTime(0) || GetDoubleClickTime() != 500) {
        out("window double click time failed\n"); ExitProcess(20);
    }
    HMENU menu = CreateMenu();
    HMENU popup = CreatePopupMenu();
    WCHAR label[32];
    if (!menu || !popup || !AppendMenuA(menu, MF_POPUP, (UINT_PTR)popup, "Options") ||
        GetSubMenu(menu, 0) != popup ||
        GetMenuStringW(menu, 0, label, 32, MF_BYPOSITION) != 7 ||
        lstrcmpW(label, L"Options") != 0 || !DestroyMenu(menu)) {
        out("window popup menu label failed\n");
        ExitProcess(16);
    }
    if (!keyboard_format_test()) {
        out("window keyboard formatting failed\n");
        ExitProcess(13);
    }
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = (WNDPROC)wndproc;
    wc.lpszClassName = "TestClass";
    ATOM test_atom = RegisterClassA(&wc);
    {
        /* Re-registering an existing class name must fail instead of
         * replacing its window procedure. */
        SetLastError(0);
        if (RegisterClassA(&wc) || GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            out("window duplicate class accepted\n");
            ExitProcess(34);
        }
    }
    if (!test_atom) {
        out("window class failed\n");
        ExitProcess(1);
    }

    // More top-level windows than the old fixed presentation table held must
    // all be usable at the same time.
    HWND bulk[24];
    for (int i = 0; i < 24; i++) {
        bulk[i] = CreateWindowExA(0, "TestClass", "Bulk", WS_POPUP,
                                  0, 0, 64, 64, 0, 0, 0, 0);
        if (!bulk[i]) {
            out("window table exhaustion failed\n");
            ExitProcess(17);
        }
    }
    for (int i = 0; i < 24; i++)
        DestroyWindow(bulk[i]);

    RECT adjusted = {0, 0, 1280, 720};
    if (!AdjustWindowRectEx(&adjusted, WS_OVERLAPPEDWINDOW, FALSE, 0)) {
        out("window adjust failed\n");
        ExitProcess(5);
    }
    HWND h = CreateWindowExA(0, "TestClass", "Test", WS_OVERLAPPEDWINDOW, 100, 100,
                             adjusted.right - adjusted.left, adjusted.bottom - adjusted.top,
                             0, 0, 0, 0);
    if (!h) {
        out("window create failed\n");
        ExitProcess(2);
    }

    {
        ACCEL accel = {FVIRTKEY, 'A', 1}, copied;
        HACCEL table = CreateAcceleratorTableA(&accel, 1);
        MSG thread_msg;
        char long_title[512], title[512];
        for (int i = 0; i < 511; i++) long_title[i] = 'x';
        long_title[511] = 0;
        if (!table || CopyAcceleratorTableA(table, &copied, -1) != 0 ||
            !DestroyAcceleratorTable(table) ||
            FindWindowExA(0, 0, MAKEINTATOM(test_atom), 0) != h ||
            FindWindowExW(0, 0, MAKEINTRESOURCEW(test_atom), 0) != h ||
            !SetWindowTextA(h, long_title) || GetWindowTextA(h, title, sizeof(title)) <= 0 ||
            lstrlenA(title) >= sizeof(title) ||
            !PostThreadMessageA(GetCurrentThreadId(), WM_APP + 42, 0, 0) ||
            !PeekMessageA(&thread_msg, (HWND)-1, WM_APP + 42, WM_APP + 42, PM_REMOVE) ||
            thread_msg.hwnd || thread_msg.message != WM_APP + 42) {
            out("window audit regressions failed\n"); ExitProcess(22);
        }
        SetClassLongA(h, GCL_CBCLSEXTRA, 8);
        SetClassLongA(h, 4, 0x12345678);
        if (GetClassLongA(h, 4) != 0x12345678) {
            out("window class extra failed\n"); ExitProcess(23);
        }
        HMENU resource_menu = LoadMenuW(0, MAKEINTRESOURCEW(123));
        if (!resource_menu || !DestroyMenu(resource_menu)) {
            out("window resource atom failed\n"); ExitProcess(24);
        }
    }

    {
        /* DefWindowProc handles SC_CLOSE through WM_CLOSE and answers
         * WM_SETCURSOR for the window class. */
        HWND temp = CreateWindowExA(0, "TestClass", "DefProc", WS_OVERLAPPEDWINDOW,
                                    0, 0, 100, 80, 0, 0, 0, 0);
        if (!temp) {
            out("window def proc create failed\n");
            ExitProcess(36);
        }
        if (!DefWindowProcA(h, WM_SETCURSOR, (WPARAM)h, HTCLIENT)) {
            out("window def proc setcursor failed\n");
            ExitProcess(37);
        }
        DefWindowProcA(temp, WM_SYSCOMMAND, SC_CLOSE, 0);
        if (IsWindow(temp)) {
            out("window def proc close failed\n");
            ExitProcess(38);
        }
    }
    {
        DEVMODEA dm;
        memset(&dm, 0, sizeof(dm));
        dm.dmSize = 8;
        SetLastError(0);
        if (EnumDisplaySettingsA(0, ENUM_CURRENT_SETTINGS, &dm) ||
            GetLastError() != ERROR_INVALID_PARAMETER) {
            out("window enum display size failed\n");
            ExitProcess(39);
        }
    }
    if (!OpenClipboard(h) || GetOpenClipboardWindow() != h || !CloseClipboard() ||
        GetOpenClipboardWindow()) {
        out("window clipboard owner failed\n");
        ExitProcess(35);
    }

    /* Children are destroyed before their parent, and a recursive
     * DestroyWindow from WM_DESTROY is a no-op rather than a double free. */
    {
        g_destroy_parent = CreateWindowExA(0, "TestClass", "Parent", WS_OVERLAPPEDWINDOW,
                                           0, 0, 100, 80, 0, 0, 0, 0);
        g_destroy_child = CreateWindowExA(0, "TestClass", "Child", WS_CHILD,
                                          0, 0, 10, 10, g_destroy_parent, 0, 0, 0);
        g_destroy_log_n = 0;
        if (!g_destroy_parent || !g_destroy_child || !DestroyWindow(g_destroy_parent) ||
            g_destroy_log_n != 2 || g_destroy_log[0] != 'C' || g_destroy_log[1] != 'P') {
            out("window destroy order failed\n");
            ExitProcess(30);
        }
        g_destroy_reentrant = CreateWindowExA(0, "TestClass", "Reentrant",
                                              WS_OVERLAPPEDWINDOW, 0, 0, 100, 80, 0, 0, 0, 0);
        g_reentrant_ok = 0;
        if (!g_destroy_reentrant || !DestroyWindow(g_destroy_reentrant) ||
            !g_reentrant_ok) {
            out("window destroy reentrancy failed\n");
            ExitProcess(31);
        }
    }

    /* A window can only be destroyed by the thread that owns it. */
    {
        DWORD tid = 0;
        g_affinity_ready = CreateEventA(0, TRUE, FALSE, 0);
        g_affinity_done = CreateEventA(0, TRUE, FALSE, 0);
        HANDLE thread = CreateThread(0, 0, affinity_worker, 0, 0, &tid);
        SetLastError(0);
        if (!thread || WaitForSingleObject(g_affinity_ready, 2000) != WAIT_OBJECT_0 ||
            !g_affinity_win || DestroyWindow(g_affinity_win) ||
            GetLastError() != ERROR_ACCESS_DENIED) {
            out("window destroy affinity failed\n");
            ExitProcess(32);
        }
        SetEvent(g_affinity_done);
        WaitForSingleObject(thread, 2000);
        CloseHandle(thread);
        CloseHandle(g_affinity_ready);
        CloseHandle(g_affinity_done);
    }

    /* Window enumeration only reports top-level windows. */
    {
        g_enum_target = h;
        g_enum_child = CreateWindowExA(0, "TestClass", "Child", WS_CHILD, 0, 0, 10, 10,
                                       h, 0, 0, 0);
        g_enum_target_seen = g_enum_child_seen = 0;
        if (!g_enum_child || !EnumWindows(enum_check, 0) ||
            g_enum_target_seen != 1 || g_enum_child_seen) {
            out("window enum children failed\n");
            ExitProcess(26);
        }
        g_enum_target_seen = g_enum_child_seen = 0;
        if (!EnumThreadWindows(GetCurrentThreadId(), enum_check, 0) ||
            g_enum_target_seen != 1 || g_enum_child_seen) {
            out("window enum thread children failed\n");
            ExitProcess(27);
        }
        DestroyWindow(g_enum_child);
    }

    /* UOI_NAME's wide size includes the terminating NUL. */
    {
        DWORD needed = 0;
        WCHAR station_name[16];
        SetLastError(0);
        if (GetUserObjectInformationW(GetProcessWindowStation(), UOI_NAME, 0, 0,
                                      &needed) ||
            GetLastError() != ERROR_INSUFFICIENT_BUFFER || needed != 16 ||
            !GetUserObjectInformationW(GetProcessWindowStation(), UOI_NAME, station_name,
                                       needed, 0) ||
            lstrcmpW(station_name, L"WinSta0") != 0) {
            out("window user object info failed\n");
            ExitProcess(29);
        }
    }

    /* MAPVK_VK_TO_CHAR reports uppercase letters for letter virtual keys. */
    if (MapVirtualKeyA('A', 2) != 'A' || MapVirtualKeyA('Z', 2) != 'Z' ||
        MapVirtualKeyA('1', 2) != '1') {
        out("window vk to char failed\n");
        ExitProcess(28);
    }

    /* Truncating copies must report the characters stored, not the required
     * untruncated length, and always terminate the buffer. */
    {
        WCHAR small_class[4] = {0x5a5a, 0x5a5a, 0x5a5a, 0x5a5a};
        WCHAR small_text[4] = {0x5a5a, 0x5a5a, 0x5a5a, 0x5a5a};
        if (GetClassNameW(h, small_class, 3) != 2 || small_class[2] != 0) {
            out("window class truncated length failed\n");
            ExitProcess(25);
        }
        if (DefWindowProcW(h, WM_GETTEXT, 3, (LPARAM)small_text) != 2 ||
            small_text[2] != 0) {
            out("window text truncated length failed\n");
            ExitProcess(26);
        }
    }

    // The game passes an AdjustWindowRectEx result to CreateWindowEx/MoveWindow,
    // but normalizes WM_MOUSEMOVE coordinates by the requested client size.
    RECT client, outer;
    POINT origin = {0, 0};
    if (!GetClientRect(h, &client) || client.right != 1280 || client.bottom != 720 ||
        !MoveWindow(h, 100, 100, adjusted.right - adjusted.left,
                    adjusted.bottom - adjusted.top, FALSE) ||
        !GetClientRect(h, &client) || client.right != 1280 || client.bottom != 720 ||
        !GetWindowRect(h, &outer) ||
        outer.right - outer.left != adjusted.right - adjusted.left ||
        outer.bottom - outer.top != adjusted.bottom - adjusted.top ||
        !ClientToScreen(h, &origin) || origin.x != outer.left - adjusted.left ||
        origin.y != outer.top - adjusted.top || !ScreenToClient(h, &origin) ||
        origin.x != 0 || origin.y != 0) {
        out("window decorated geometry failed\n");
        ExitProcess(5);
    }
    POINT invalid_point = {11, 22};
    SetLastError(0);
    if (ClientToScreen(NULL, &invalid_point) || GetLastError() != ERROR_INVALID_WINDOW_HANDLE ||
        invalid_point.x != 11 || invalid_point.y != 22) {
        out("window invalid client-to-screen failed\n"); ExitProcess(18);
    }
    SetLastError(0);
    if (ScreenToClient((HWND)0xdeadbeef, &invalid_point) ||
        GetLastError() != ERROR_INVALID_WINDOW_HANDLE ||
        invalid_point.x != 11 || invalid_point.y != 22) {
        out("window invalid screen-to-client failed\n"); ExitProcess(19);
    }
    // A borderless window has no frame to subtract.
    SetWindowLongA(h, GWL_STYLE, WS_POPUP);
    if (!MoveWindow(h, 50, 60, 640, 480, FALSE) || !GetClientRect(h, &client) ||
        client.right != 640 || client.bottom != 480 || !GetWindowRect(h, &outer) ||
        outer.right - outer.left != 640 || outer.bottom - outer.top != 480) {
        out("window borderless geometry failed\n");
        ExitProcess(6);
    }

    // Rapid requests can leave older host resize events queued. They must not
    // overwrite the guest's most recent size after the event pump catches up.
    for (int i = 0; i < 12; i++) {
        if (!MoveWindow(h, 50, 60, 400 + i * 13, 300 + i * 7, FALSE)) {
            out("window repeated resize failed\n");
            ExitProcess(14);
        }
    }
    Sleep(100);
    if (!GetClientRect(h, &client) || client.right != 543 || client.bottom != 377) {
        out("window stale resize failed\n");
        ExitProcess(15);
    }

    if (!raw_input_test(h)) {
        out("window raw input failed\n");
        ExitProcess(3);
    }

    if (!dinput_keyboard_test()) {
        out("window dinput keyboard failed\n");
        ExitProcess(4);
    }

    if (!dinput_mouse_test()) {
        out("window dinput mouse failed\n");
        ExitProcess(11);
    }

    if (!dinput_buffered_test()) {
        out("window dinput buffered failed\n");
        ExitProcess(12);
    }

    if (!key_state_test()) {
        out("window key state failed\n");
        ExitProcess(7);
    }

    if (!overlapping_modifier_test()) {
        out("window modifier state failed\n");
        ExitProcess(8);
    }

    if (!raw_flag_test(h)) {
        out("window raw flags failed\n");
        ExitProcess(9);
    }

    if (!translate_char_test()) {
        out("window char translation failed\n");
        ExitProcess(10);
    }

    ShowWindow(h, SW_SHOW);
    InvalidateRect(h, 0, 0);
    PostMessageA(h, WM_CLOSE, 0, 0);

    MSG msg;
    while (GetMessageA(&msg, 0, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    out("window ok\n");
    ExitProcess(0);
}
