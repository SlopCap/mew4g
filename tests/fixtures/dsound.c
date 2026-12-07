#define DIRECTSOUND_VERSION 0x0800
#include <windows.h>
#include <dsound.h>

typedef HRESULT(WINAPI* DirectSoundCreate8Fn)(const GUID*, IDirectSound8**, IUnknown*);
typedef HRESULT(WINAPI* DirectSoundEnumerateAFn)(LPDSENUMCALLBACKA, void*);
typedef BOOL(WINAPI* AlIsExtensionPresentFn)(const char*);

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static void fail(const char* s, unsigned code) {
    out(s);
    ExitProcess(code);
}

static BOOL CALLBACK enum_cb(LPGUID guid, const char* desc, const char* module, void* ctx) {
    (void)guid;
    (void)module;
    (void)ctx;
    out("device: ");
    out(desc ? desc : "?");
    out("\n");
    return TRUE;
}

static const char kSine[] =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

void entry(void) {
    HMODULE lib = LoadLibraryA("dsound.dll");
    if (!lib)
        fail("dsound load failed\n", 1);

    DirectSoundCreate8Fn create = (DirectSoundCreate8Fn)GetProcAddress(lib, "DirectSoundCreate8");
    DirectSoundEnumerateAFn enumerate =
        (DirectSoundEnumerateAFn)GetProcAddress(lib, "DirectSoundEnumerateA");
    if (!create || !enumerate)
        fail("dsound symbols failed\n", 2);

    // Enumeration goes through IMMDeviceEnumerator, which the runtime backs
    // with its virtual endpoint.
    if (enumerate(enum_cb, 0) != DS_OK)
        fail("dsound enumerate failed\n", 3);

    IDirectSound8* ds = 0;
    if (create(0, &ds, 0) != DS_OK || !ds)
        fail("dsound create failed\n", 4);

    if (ds->lpVtbl->SetCooperativeLevel(ds, 0, DSSCL_PRIORITY) != DS_OK)
        fail("dsound coop failed\n", 5);

    // EAX lives in the OpenAL backend, which dsoal reaches through
    // dsoal-aldrv.dll. The vendored OpenAL Soft is built with ALSOFT_EAX, so
    // both the entry points and the extension strings must be there while the
    // device's context is current.
    HMODULE aldrv = LoadLibraryA("dsoal-aldrv.dll");
    if (!aldrv)
        fail("aldrv load failed\n", 11);
    AlIsExtensionPresentFn is_ext =
        (AlIsExtensionPresentFn)GetProcAddress(aldrv, "alIsExtensionPresent");
    if (!is_ext)
        fail("aldrv symbols failed\n", 12);
    if (!GetProcAddress(aldrv, "EAXSet") || !GetProcAddress(aldrv, "EAXGet"))
        fail("eax entry points missing\n", 13);
    if (!is_ext("EAX5.0"))
        fail("eax extension missing\n", 14);
    out("eax: present\n");

    WAVEFORMATEX fmt;
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 2;
    fmt.nSamplesPerSec = 22050;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = (WORD)(fmt.nChannels * fmt.wBitsPerSample / 8);
    fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;
    fmt.cbSize = 0;

    DSBUFFERDESC desc;
    memset(&desc, 0, sizeof(desc));
    desc.dwSize = sizeof(desc);
    desc.dwFlags = DSBCAPS_CTRLVOLUME | DSBCAPS_GLOBALFOCUS;
    desc.dwBufferBytes = 8 * fmt.nBlockAlign;
    desc.lpwfxFormat = &fmt;

    IDirectSoundBuffer* buf = 0;
    if (ds->lpVtbl->CreateSoundBuffer(ds, &desc, &buf, 0) != DS_OK || !buf)
        fail("dsound buffer failed\n", 6);

    void* ptr = 0;
    DWORD bytes = 0;
    if (buf->lpVtbl->Lock(buf, 0, desc.dwBufferBytes, &ptr, &bytes, 0, 0, 0) != DS_OK)
        fail("dsound lock failed\n", 7);
    for (DWORD i = 0; i < bytes; i++)
        ((char*)ptr)[i] = kSine[i % (sizeof(kSine) - 1)];
    buf->lpVtbl->Unlock(buf, ptr, bytes, 0, 0);

    if (buf->lpVtbl->SetVolume(buf, DSBVOLUME_MAX) != DS_OK)
        fail("dsound volume failed\n", 8);
    if (buf->lpVtbl->Play(buf, 0, 0, DSBPLAY_LOOPING) != DS_OK)
        fail("dsound play failed\n", 9);

    // OpenAL's null backend starts its mixer thread asynchronously; on a busy
    // host the first period can take a few hundred milliseconds to land.
    // Poll for up to three seconds instead of assuming a fixed startup cost.
    DWORD t0 = GetTickCount();
    DWORD play_pos = 0;
    DWORD write_pos = 0;
    while (GetTickCount() - t0 < 3000) {
        buf->lpVtbl->GetCurrentPosition(buf, &play_pos, &write_pos);
        if (play_pos != 0)
            break;
        Sleep(5);
    }
    if (play_pos == 0)
        fail("dsound playback stalled\n", 10);

    buf->lpVtbl->Stop(buf);
    buf->lpVtbl->Release(buf);
    ds->lpVtbl->Release(ds);

    out("dsound ok\n");
    ExitProcess(0);
}
