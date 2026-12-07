// Regression test for x87 FPU control word isolation across thread creation
// and WMV/WMA audio decoding (both async reader_worker and sync GetNextSample).
// D3D9 without D3DCREATE_FPU_PRESERVE narrows the thread's x87 CW to 24-bit
// single precision (0x007f); without resetting to the host FP environment on
// new threads and host FFmpeg calls, WMA/WMAPro exp2/IMDCT math collapses the
// decoded audio amplitude to near-silence.

#include <windows.h>

typedef HRESULT (WINAPI *CreateReader)(void*, DWORD, void**);
typedef ULONG (WINAPI *Release)(void*);
typedef HRESULT (WINAPI *GetBuffer)(void*, BYTE**, DWORD*);
#define VT(o,n,t) ((t)(*(void***)(o))[n])

static unsigned short read_cw(void) {
    unsigned short cw = 0;
    __asm__ __volatile__("fnstcw %0" : "=m"(cw));
    return cw;
}

static void write_cw(unsigned short cw) {
    __asm__ __volatile__("fldcw %0" : : "m"(cw));
}

static void fail(const char* message) {
    DWORD n;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), message, lstrlenA(message), &n, 0);
    ExitProcess(1);
}

static int pcm16_peak(const BYTE* data, DWORD len) {
    const short* s = (const short*)data;
    DWORD count = len / 2;
    int peak = 0;
    for (DWORD i = 0; i < count; i++) {
        int a = s[i] < 0 ? -(int)s[i] : (int)s[i];
        if (a > peak) peak = a;
    }
    return peak;
}

static volatile unsigned short child_cw;
static DWORD WINAPI child_thread(LPVOID param) {
    (void)param;
    child_cw = read_cw();
    return 0;
}

static HANDLE audio_event;
static volatile LONG audio_samples;
static volatile LONG audio_peak;

static HRESULT WINAPI cb_query(void* self, const GUID* iid, void** out) {
    (void)self; (void)iid;
    if (out) *out = 0;
    return E_NOINTERFACE;
}
static ULONG WINAPI cb_ref(void* self) { (void)self; return 1; }
static HRESULT WINAPI cb_status(void* self, DWORD status, HRESULT hr, DWORD type, void* value, void* ctx) {
    (void)self; (void)status; (void)hr; (void)type; (void)value; (void)ctx;
    return S_OK;
}
static HRESULT WINAPI cb_sample(void* self, DWORD out, ULONGLONG time, ULONGLONG duration,
                                DWORD flags, void* sample, void* ctx) {
    (void)self; (void)time; (void)duration; (void)flags; (void)ctx;
    if (out == 1) {
        BYTE* data = 0;
        DWORD size = 0;
        if (!VT(sample, 7, GetBuffer)(sample, &data, &size) && data && size >= 2) {
            int pk = pcm16_peak(data, size);
            if (pk > audio_peak) audio_peak = pk;
            if (InterlockedIncrement(&audio_samples) >= 3)
                SetEvent(audio_event);
        }
    }
    return S_OK;
}
static void* cb_vtable[] = {cb_query, cb_ref, cb_ref, cb_status, cb_sample};
static void** callback = cb_vtable;

void entry(void) {
    // Narrow x87 precision to 24-bit (0x007f), matching D3D9 without
    // D3DCREATE_FPU_PRESERVE.
    write_cw(0x007f);
    if (read_cw() != 0x007f)
        fail("fpu_audio: failed to set 24-bit x87 CW\n");

    // 1. A newly created Win32 thread must start with the clean Windows 53-bit
    //    x87 CW (0x027f), not inherit the parent's 24-bit CW (0x007f).
    HANDLE th = CreateThread(0, 0, child_thread, 0, 0, 0);
    if (!th || WaitForSingleObject(th, 5000) != WAIT_OBJECT_0)
        fail("fpu_audio: child thread failed\n");
    CloseHandle(th);
    if (child_cw != 0x027f)
        fail("fpu_audio: child thread inherited narrowed x87 CW\n");

    HMODULE dll = LoadLibraryA("wmvcore.dll");
    CreateReader create_sync = dll ? (CreateReader)GetProcAddress(dll, "WMCreateSyncReader") : 0;
    CreateReader create_async = dll ? (CreateReader)GetProcAddress(dll, "WMCreateReader") : 0;
    if (!create_sync || !create_async)
        fail("fpu_audio: missing wmvcore exports\n");

    typedef HRESULT (WINAPI *OpenSync)(void*, const WCHAR*);
    typedef HRESULT (WINAPI *OpenAsync)(void*, const WCHAR*, void*, void*);
    typedef HRESULT (WINAPI *Close)(void*);
    typedef HRESULT (WINAPI *Next)(void*, WORD, void**, ULONGLONG*, ULONGLONG*, DWORD*, DWORD*, WORD*);
    typedef HRESULT (WINAPI *Start)(void*, ULONGLONG, ULONGLONG, float, void*);

    // 2. Async IWMReader started from a 24-bit x87 CW thread must decode
    //    full-amplitude WMA audio (worker thread must not inherit 0x007f).
    void* async = 0;
    audio_event = CreateEventA(0, TRUE, FALSE, 0);
    if (!audio_event || create_async(0, 0, &async) ||
        VT(async, 3, OpenAsync)(async, L"C:\\gamedir\\tone.wmv", &callback, 0))
        fail("fpu_audio: async open failed\n");
    if (read_cw() != 0x007f)
        fail("fpu_audio: async open clobbered caller x87 CW\n");
    if (VT(async, 10, Start)(async, 0, 0, 1.0f, 0))
        fail("fpu_audio: async start failed\n");
    if (WaitForSingleObject(audio_event, 5000) != WAIT_OBJECT_0)
        fail("fpu_audio: async audio timeout\n");
    VT(async, 4, Close)(async);
    VT(async, 2, Release)(async);
    CloseHandle(audio_event);
    if (audio_peak < 8000)
        fail("fpu_audio: async WMA audio attenuated under 24-bit x87 CW\n");

    // 3. Sync IWMSyncReader decoding directly on a 24-bit x87 CW thread must
    //    also decode full-amplitude WMA audio and preserve the caller's CW.
    void* sync = 0;
    if (create_sync(0, 0, &sync) ||
        VT(sync, 3, OpenSync)(sync, L"C:\\gamedir\\tone.wmv"))
        fail("fpu_audio: sync open failed\n");
    if (read_cw() != 0x007f)
        fail("fpu_audio: sync open clobbered caller x87 CW\n");
    int sync_peak = 0;
    for (int i = 0; i < 12; i++) {
        void* sample = 0;
        ULONGLONG t = 0, d = 0;
        DWORD flags = 0, out = 0;
        WORD stream = 0;
        if (VT(sync, 7, Next)(sync, 2, &sample, &t, &d, &flags, &out, &stream) || !sample)
            break;
        BYTE* data = 0;
        DWORD size = 0;
        if (!VT(sample, 7, GetBuffer)(sample, &data, &size) && data && size >= 2) {
            int pk = pcm16_peak(data, size);
            if (pk > sync_peak) sync_peak = pk;
        }
        VT(sample, 2, Release)(sample);
    }
    if (read_cw() != 0x007f)
        fail("fpu_audio: sync decode clobbered caller x87 CW\n");
    VT(sync, 4, Close)(sync);
    VT(sync, 2, Release)(sync);
    if (sync_peak < 8000)
        fail("fpu_audio: sync WMA audio attenuated under 24-bit x87 CW\n");

    DWORD n;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), "fpu audio ok\n", 13, &n, 0);
    ExitProcess(0);
}
