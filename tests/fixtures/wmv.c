#include <windows.h>

#define RGB32 0xe436eb7eUL
#define I420 0x30323449UL

typedef struct MediaType {
    GUID major, subtype;
    BOOL fixed, temporal;
    DWORD sample_size;
    GUID format;
    void* unknown;
    DWORD format_size;
    BYTE* format_data;
} MediaType;

typedef HRESULT (WINAPI *CreateReader)(void*, DWORD, void**);
typedef HRESULT (WINAPI *GetFormat)(void*, DWORD, DWORD, void**);
typedef HRESULT (WINAPI *GetProps)(void*, DWORD, void**);
typedef HRESULT (WINAPI *SetProps)(void*, DWORD, void*);
typedef HRESULT (WINAPI *GetCount)(void*, DWORD, DWORD*);
typedef HRESULT (WINAPI *GetType)(void*, MediaType*, DWORD*);
typedef ULONG (WINAPI *Release)(void*);
#define VT(o,n,t) ((t)(*(void***)(o))[n])

static HANDLE sample_event;
static volatile LONG sample_size, sample_red;
static HRESULT WINAPI cb_query(void* self, const GUID* iid, void** out) {
    (void)self; (void)iid; if (out) *out = 0; return E_NOINTERFACE;
}
static ULONG WINAPI cb_ref(void* self) { (void)self; return 1; }
static HRESULT WINAPI cb_status(void* self, DWORD status, HRESULT hr, DWORD type, void* value, void* ctx) {
    (void)self; (void)status; (void)hr; (void)type; (void)value; (void)ctx; return S_OK;
}
static HRESULT WINAPI cb_sample(void* self, DWORD out, ULONGLONG time, ULONGLONG duration,
                                DWORD flags, void* sample, void* ctx) {
    (void)self; (void)out; (void)time; (void)duration; (void)flags; (void)ctx;
    BYTE* data = 0; DWORD size = 0;
    typedef HRESULT (WINAPI *GetBuffer)(void*, BYTE**, DWORD*);
    if (!VT(sample, 7, GetBuffer)(sample, &data, &size)) {
        sample_size = size;
        sample_red = size == 1024 ? data[0] < 40 && data[1] < 40 && data[2] > 200
                                  : size == 384 && data[0] > 50 && data[0] < 110 && data[320] > 180;
        SetEvent(sample_event);
    }
    return S_OK;
}
static void* cb_vtable[] = {cb_query, cb_ref, cb_ref, cb_status, cb_sample};
static void** callback = cb_vtable;

static void fail(const char* message) {
    DWORD n; WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), message, lstrlenA(message), &n, 0);
    ExitProcess(1);
}
static DWORD subtype(void* props, DWORD* sample) {
    BYTE data[256]; DWORD size = sizeof(data);
    MediaType* mt = (MediaType*)data;
    if (VT(props, 4, GetType)(props, mt, &size)) fail("wmv media type failed\n");
    if (sample) *sample = mt->sample_size;
    return mt->subtype.Data1;
}
static void check_sample(void* reader, DWORD expected) {
    void* sample = 0; ULONGLONG time, duration; DWORD flags, output; WORD stream;
    typedef HRESULT (WINAPI *Next)(void*, WORD, void**, ULONGLONG*, ULONGLONG*, DWORD*, DWORD*, WORD*);
    typedef HRESULT (WINAPI *Buffer)(void*, BYTE**, DWORD*);
    if (VT(reader, 7, Next)(reader, 0, &sample, &time, &duration, &flags, &output, &stream) || !sample)
        fail("wmv next sample failed\n");
    BYTE* pixels = 0; DWORD len = 0;
    if (VT(sample, 7, Buffer)(sample, &pixels, &len) || len != (expected == RGB32 ? 1024 : 384))
        fail("wmv sample size failed\n");
    if (expected == RGB32 ? !(pixels[0] < 40 && pixels[1] < 40 && pixels[2] > 200)
                          : !(pixels[0] > 50 && pixels[0] < 110 && pixels[320] > 180))
        fail("wmv sample layout failed\n");
    VT(sample, 2, Release)(sample);
}

void entry(void) {
    HMODULE dll = LoadLibraryA("wmvcore.dll");
    CreateReader create_sync = dll ? (CreateReader)GetProcAddress(dll, "WMCreateSyncReader") : 0;
    CreateReader create_async = dll ? (CreateReader)GetProcAddress(dll, "WMCreateReader") : 0;
    void *sync = 0, *async = 0, *formats[2] = {0, 0}, *current = 0;
    DWORD count = 0, size0 = 0, size1 = 0, types[2];
    typedef HRESULT (WINAPI *OpenSync)(void*, const WCHAR*);
    typedef HRESULT (WINAPI *OpenAsync)(void*, const WCHAR*, void*, void*);
    typedef HRESULT (WINAPI *Close)(void*);
    typedef HRESULT (WINAPI *Range)(void*, ULONGLONG, ULONGLONG, LONG);
    typedef HRESULT (WINAPI *FrameRange)(void*, WORD, ULONGLONG, LONGLONG);
    typedef HRESULT (WINAPI *Next)(void*, WORD, void**, ULONGLONG*, ULONGLONG*, DWORD*, DWORD*, WORD*);
    typedef HRESULT (WINAPI *Start)(void*, ULONGLONG, ULONGLONG, float, void*);
    if (!create_sync || !create_async || create_sync(0, 0, &sync) ||
        VT(sync, 3, OpenSync)(sync, L"C:\\gamedir\\sample.wmv"))
        fail("wmv sync open failed\n");
    if (VT(sync, 17, GetCount)(sync, 0, &count) || count != 2 ||
        VT(sync, 18, GetFormat)(sync, 0, 0, &formats[0]) ||
        VT(sync, 18, GetFormat)(sync, 0, 1, &formats[1])) fail("wmv sync enumeration failed\n");
    types[0] = subtype(formats[0], &size0); types[1] = subtype(formats[1], &size1);
    if (types[0] == types[1] || (types[0] != RGB32 && types[0] != I420) ||
        (types[1] != RGB32 && types[1] != I420) ||
        size0 != (types[0] == RGB32 ? 1024 : 384) || size1 != (types[1] == RGB32 ? 1024 : 384))
        fail("wmv format description failed\n");
    if (VT(sync, 16, SetProps)(sync, 0, formats[1]) ||
        VT(sync, 15, GetProps)(sync, 0, &current) || subtype(current, 0) != types[1])
        fail("wmv sync selection failed\n");
    VT(current, 2, Release)(current);
    // Enumeration remains stable after selection; invalid media types must not
    // silently change the selected format.
    if (VT(sync, 18, GetFormat)(sync, 0, 0, &current) || subtype(current, 0) != types[0])
        fail("wmv enumeration order changed\n");
    {
        BYTE data[256]; DWORD n = sizeof(data);
        MediaType* mt = (MediaType*)data;
        typedef HRESULT (WINAPI *SetType)(void*, const MediaType*);
        if (VT(current, 4, GetType)(current, mt, &n)) fail("wmv invalid setup failed\n");
        mt->subtype.Data1 = 0x12345678;
        if (VT(current, 5, SetType)(current, mt) || VT(sync, 16, SetProps)(sync, 0, current) == S_OK)
            fail("wmv invalid format accepted\n");
    }
    VT(current, 2, Release)(current);
    check_sample(sync, types[1]);
    if (VT(sync, 16, SetProps)(sync, 0, formats[0])) fail("wmv queued switch failed\n");
    check_sample(sync, types[0]);
    if (VT(sync, 5, Range)(sync, 10000000ULL, 0, 0) ||
        VT(sync, 15, GetProps)(sync, 0, &current) || subtype(current, 0) != types[0])
        fail("wmv sync restart selection failed\n");
    VT(current, 2, Release)(current); check_sample(sync, types[0]);
    {
        void* sample = 0;
        ULONGLONG time, duration;
        DWORD flags, output;
        WORD stream;
        if (VT(sync, 6, FrameRange)(sync, 1, 1, -1) != E_INVALIDARG ||
            VT(sync, 6, FrameRange)(sync, 1, 1, 0))
            fail("wmv frame range validation failed\n");
        check_sample(sync, types[0]);
        if (VT(sync, 6, FrameRange)(sync, 1, 1, 1))
            fail("wmv frame range setup failed\n");
        check_sample(sync, types[0]);
        if (VT(sync, 7, Next)(sync, 1, &sample, &time, &duration, &flags, &output, &stream) == S_OK)
            fail("wmv frame range end failed\n");
    }
    if (VT(sync, 18, GetFormat)(sync, 0, 2, &current) == S_OK) fail("wmv invalid index accepted\n");
    VT(formats[0], 2, Release)(formats[0]); VT(formats[1], 2, Release)(formats[1]);
    VT(sync, 4, Close)(sync); VT(sync, 2, Release)(sync);

    sample_event = CreateEventA(0, FALSE, FALSE, 0);
    if (!sample_event || create_async(0, 0, &async) ||
        VT(async, 3, OpenAsync)(async, L"C:\\gamedir\\sample.wmv", &callback, 0) ||
        VT(async, 8, GetCount)(async, 0, &count) || count != 2 ||
        VT(async, 9, GetFormat)(async, 0, 1, &formats[1]) ||
        VT(async, 7, SetProps)(async, 0, formats[1])) fail("wmv async selection failed\n");
    if (VT(async, 10, Start)(async, 0, 0, 1.0f, 0) ||
        WaitForSingleObject(sample_event, 3000) != WAIT_OBJECT_0 ||
        sample_size != (types[1] == RGB32 ? 1024 : 384) || !sample_red)
        fail("wmv async sample failed\n");
    if (VT(async, 7, SetProps)(async, 0, formats[1]) == S_OK) fail("wmv active switch accepted\n");
    VT(async, 11, Close)(async);
    if (VT(async, 6, GetProps)(async, 0, &current) || subtype(current, 0) != types[1])
        fail("wmv async selection after stop failed\n");
    VT(current, 2, Release)(current);
    sample_size = sample_red = 0;
    if (VT(async, 10, Start)(async, 0, 0, 1.0f, 0) ||
        WaitForSingleObject(sample_event, 3000) != WAIT_OBJECT_0 ||
        sample_size != (types[1] == RGB32 ? 1024 : 384) || !sample_red)
        fail("wmv async restart sample failed\n");
    VT(async, 11, Close)(async);
    VT(formats[1], 2, Release)(formats[1]);
    VT(async, 4, Close)(async); VT(async, 2, Release)(async);
    CloseHandle(sample_event);
    { DWORD n; WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), "wmv negotiation ok\n", 19, &n, 0); }
    ExitProcess(0);
}
