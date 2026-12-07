#define _WIN32_WINNT 0x0600
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <objbase.h>
#include <dinput.h>

static ULONG g_released;
static HRESULT WINAPI fake_query(IUnknown* self, REFIID iid, void** out) {
    (void)self; (void)iid; (void)out; return E_NOINTERFACE;
}
static ULONG WINAPI fake_addref(IUnknown* self) { (void)self; return 2; }
static ULONG WINAPI fake_release(IUnknown* self) { (void)self; return ++g_released; }
static IUnknownVtbl g_fake_vtable = { fake_query, fake_addref, fake_release };
static IUnknown g_fake_unknown = { &g_fake_vtable };

static const GUID kCLSID_Test = {0x12345678, 0x1234, 0x1234,
    {0x90, 0xab, 0xcd, 0xef, 0x11, 0x22, 0x33, 0x44}};
static const GUID kIID_IClassFactory = {1, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
static const GUID kCLSID_GameExplorer = {0x9a5ea990, 0x3034, 0x4d6f,
    {0x91, 0x28, 0x01, 0xf3, 0xc6, 0x10, 0x22, 0xbc}};
static const GUID kIID_IUnknown = {0, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
static const GUID kCLSID_DirectInput8 = {0x25E609E4, 0xB259, 0x11CF,
    {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID kIID_IDirectInput8A = {0xBF798030, 0x483A, 0x4DA2,
    {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};

static DWORD WINAPI com_worker(void* unused) {
    (void)unused;
    if (CoInitializeEx(0, COINIT_MULTITHREADED) != S_OK ||
        CoInitializeEx(0, COINIT_MULTITHREADED) != S_FALSE ||
        CoInitialize(0) != RPC_E_CHANGED_MODE) return 1;
    CoUninitialize(); CoUninitialize();
    if (CoInitialize(0) != S_OK) return 2;
    CoUninitialize();
    return 0;
}

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    {
        STGMEDIUM medium;
        memset(&medium, 0, sizeof(medium));
        medium.tymed = TYMED_ISTREAM;
        medium.pstm = (IStream*)&g_fake_unknown;
        ReleaseStgMedium(&medium);
        medium.tymed = TYMED_HGLOBAL;
        medium.hGlobal = 0;
        medium.pUnkForRelease = &g_fake_unknown;
        ReleaseStgMedium(&medium);
        medium.tymed = TYMED_ISTORAGE;
        medium.pstg = (IStorage*)&g_fake_unknown;
        ReleaseStgMedium(&medium);
        if (g_released != 3 || medium.tymed != TYMED_NULL || medium.pstg ||
            medium.pUnkForRelease) {
            out("ole2 storage medium release failed\n"); ExitProcess(19);
        }
        HANDLE temp = CreateFileW(L"C:\\mew4g_medium.tmp", GENERIC_WRITE, 0, 0,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
        if (temp == INVALID_HANDLE_VALUE) { out("ole2 temp file create failed\n"); ExitProcess(20); }
        CloseHandle(temp);
        medium.tymed = TYMED_FILE;
        medium.pUnkForRelease = 0;
        medium.lpszFileName = CoTaskMemAlloc(sizeof(L"C:\\mew4g_medium.tmp"));
        if (!medium.lpszFileName) ExitProcess(21);
        memcpy(medium.lpszFileName, L"C:\\mew4g_medium.tmp", sizeof(L"C:\\mew4g_medium.tmp"));
        ReleaseStgMedium(&medium);
        if (GetFileAttributesW(L"C:\\mew4g_medium.tmp") != INVALID_FILE_ATTRIBUTES) {
            out("ole2 storage file not deleted\n"); ExitProcess(22);
        }
    }
    if (CoInitialize(0) != S_OK || CoInitialize(0) != S_FALSE ||
        CoInitializeEx(0, COINIT_MULTITHREADED) != RPC_E_CHANGED_MODE) {
        out("ole2 init failed\n"); ExitProcess(1);
    }
    CoUninitialize();
    {
        HANDLE thread = CreateThread(0, 0, com_worker, 0, 0, 0);
        DWORD code = 1;
        if (!thread || WaitForSingleObject(thread, 5000) != WAIT_OBJECT_0 ||
            !GetExitCodeThread(thread, &code) || code) {
            out("ole2 thread apartment failed\n"); ExitProcess(13);
        }
        CloseHandle(thread);
        if (CoInitialize(0) != S_FALSE) { out("ole2 main apartment failed\n"); ExitProcess(14); }
        CoUninitialize();
    }
    if (FAILED(CoInitializeSecurity(0, -1, 0, 0, 0, 0, 0, 0, 0))) {
        out("ole2 security failed\n"); ExitProcess(2);
    }
    MULTI_QI qi;
    qi.pIID = &kIID_IDirectInput8A;
    qi.pItf = 0;
    qi.hr = 0;
    HRESULT hr = CoCreateInstanceEx(&kCLSID_DirectInput8, 0, CLSCTX_INPROC_SERVER, 0, 1,
                                    &qi);
    if (FAILED(hr) || FAILED(qi.hr) || !qi.pItf) {
        out("ole2 create ex failed\n"); ExitProcess(3);
    }
    IDirectInput8A* di = (IDirectInput8A*)qi.pItf;
    di->lpVtbl->Release(di);
    qi.pIID = &kIID_IUnknown;
    qi.pItf = 0;
    qi.hr = E_FAIL;
    hr = CoCreateInstanceEx(&kCLSID_GameExplorer, 0, CLSCTX_INPROC_SERVER, 0, 1, &qi);
    if (hr != S_OK || qi.hr != S_OK || !qi.pItf) {
        out("ole2 game explorer create ex failed\n"); ExitProcess(23);
    }
    qi.pItf->lpVtbl->Release(qi.pItf);

    {
        const char* key = "CLSID\\{12345678-1234-1234-90AB-CDEF11223344}\\InprocServer32";
        HKEY reg = 0;
        const char path[] = "plugin.dll";
        if (RegCreateKeyExA(HKEY_CLASSES_ROOT, key, 0, 0, 0, KEY_ALL_ACCESS, 0, &reg, 0) ||
            RegSetValueExA(reg, 0, 0, REG_SZ, (const BYTE*)path, sizeof(path))) {
            out("ole2 register class failed\n"); ExitProcess(24);
        }
        RegCloseKey(reg);
        IClassFactory* factory = 0;
        hr = CoGetClassObject(&kCLSID_Test, CLSCTX_INPROC_SERVER, 0, &kIID_IClassFactory,
                              (void**)&factory);
        if (hr != S_OK || !factory) { out("ole2 class factory failed\n"); ExitProcess(25); }
        factory->lpVtbl->Release(factory);
        IUnknown* instance = 0;
        hr = CoCreateInstance(&kCLSID_Test, 0, CLSCTX_INPROC_SERVER, &kIID_IUnknown,
                              (void**)&instance);
        if (hr != S_OK || !instance) { out("ole2 registered class failed\n"); ExitProcess(26); }
        instance->lpVtbl->Release(instance);
        RegDeleteKeyA(HKEY_CLASSES_ROOT, key);
        RegDeleteKeyA(HKEY_CLASSES_ROOT, "CLSID\\{12345678-1234-1234-90AB-CDEF11223344}");
    }

    LPOLESTR str = 0;
    if (FAILED(StringFromCLSID(&kCLSID_DirectInput8, &str)) || !str || str[0] != L'{') {
        out("ole2 string clsid failed\n"); ExitProcess(4);
    }
    CoTaskMemFree(str);
    if (!IsEqualGUID(&kCLSID_DirectInput8, &kCLSID_DirectInput8) ||
        IsEqualGUID(&kCLSID_DirectInput8, &kIID_IDirectInput8A)) {
        out("ole2 guid compare failed\n"); ExitProcess(5);
    }
    FILETIME ft;
    if (CoFileTimeNow(&ft) != S_OK || (ft.dwLowDateTime == 0 && ft.dwHighDateTime == 0)) {
        out("ole2 file time failed\n"); ExitProcess(6);
    }
    {
        SYSTEMTIME st = {0}; WORD date = 0, time = 0;
        st.wYear = 1980; st.wMonth = 1; st.wDay = 1;
        if (!SystemTimeToFileTime(&st, &ft) || !CoFileTimeToDosDateTime(&ft, &date, &time) || date != 0x21 || time != 0) {
            out("ole2 dos date conversion failed\n"); ExitProcess(10);
        }
        st.wYear = 1979;
        if (!SystemTimeToFileTime(&st, &ft) || CoFileTimeToDosDateTime(&ft, &date, &time)) {
            out("ole2 dos date underflow failed\n"); ExitProcess(11);
        }
        st.wYear = 2108;
        SYSTEMTIME roundtrip;
        if (!SystemTimeToFileTime(&st, &ft) || !FileTimeToSystemTime(&ft, &roundtrip) ||
            roundtrip.wYear != 2108 || roundtrip.wMonth != 1 || roundtrip.wDay != 1 ||
            CoFileTimeToDosDateTime(&ft, &date, &time)) {
            out("ole2 dos date overflow failed\n"); ExitProcess(12);
        }
        st.wYear = 1601;
        if (!SystemTimeToFileTime(&st, &ft) || ft.dwLowDateTime || ft.dwHighDateTime ||
            !FileTimeToSystemTime(&ft, &roundtrip) || roundtrip.wYear != 1601 ||
            roundtrip.wMonth != 1 || roundtrip.wDay != 1 || roundtrip.wDayOfWeek != 1) {
            out("ole2 filetime epoch failed\n"); ExitProcess(18);
        }
    }
    if (CoAddRefServerProcess() == 0 || CoReleaseServerProcess() != 0 ||
        CoLockObjectExternal(0, TRUE, FALSE) != E_INVALIDARG ||
        CoLockObjectExternal(&g_fake_unknown, TRUE, FALSE) != S_OK) {
        out("ole2 server refs failed\n"); ExitProcess(7);
    }
    PROPVARIANT v;
    memset(&v, 0, sizeof(v));
    PROPVARIANT v2;
    if (FAILED(PropVariantCopy(&v2, &v)) || FAILED(PropVariantClear(&v2))) {
        out("ole2 propvariant failed\n"); ExitProcess(8);
    }
    {
        PROPVARIANT src, dest;
        memset(&src, 0, sizeof(src)); memset(&dest, 0x77, sizeof(dest));
        src.vt = VT_LPWSTR; src.pwszVal = (LPWSTR)L"owned";
        if (FAILED(PropVariantCopy(&dest, &src)) || dest.pwszVal == src.pwszVal ||
            lstrcmpW(dest.pwszVal, L"owned") || FAILED(PropVariantClear(&dest))) {
            out("ole2 property string copy failed\n"); ExitProcess(15);
        }
        src.vt = VT_LPSTR; src.pszVal = (LPSTR)"text";
        if (FAILED(PropVariantCopy(&dest, &src)) || dest.pszVal == src.pszVal ||
            lstrcmpA(dest.pszVal, "text") || FAILED(PropVariantClear(&dest))) {
            out("ole2 property ansi copy failed\n"); ExitProcess(16);
        }
        src.vt = VT_VECTOR | VT_UI1;
        memset(&dest, 0x77, sizeof(dest));
        if (SUCCEEDED(PropVariantCopy(&dest, &src)) || dest.vt != 0x7777 ||
            SUCCEEDED(PropVariantClear(&src)) || src.vt != (VT_VECTOR | VT_UI1) ||
            FAILED(PropVariantClear(0))) {
            out("ole2 unsupported property type failed\n"); ExitProcess(17);
        }
    }
    if (FAILED(OleInitialize(0))) { out("ole2 oleinit failed\n"); ExitProcess(9); }
    OleUninitialize();
    CoUninitialize();
    out("ole2 ok\n");
    ExitProcess(0);
}
