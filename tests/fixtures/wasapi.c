#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
const GUID CLSID_MMDeviceEnumerator = {0xBCDE0395,0xE52F,0x467C,{0x8E,0x3D,0xC4,0x57,0x92,0x91,0x69,0x2E}};
const GUID IID_IMMDeviceEnumerator = {0xA95664D2,0x9614,0x4F35,{0xA7,0x46,0xDE,0x8D,0xB6,0x36,0x17,0xE6}};
const GUID IID_IAudioClient = {0x1CB9AD4C,0xDBFA,0x4C32,{0xB1,0x78,0xC2,0xF5,0x68,0xA7,0x03,0xB2}};
const GUID IID_IAudioRenderClient = {0xF294ACFC,0x3146,0x4483,{0xA7,0xBF,0xAD,0xDC,0xA7,0xC2,0x60,0xE2}};

static void out(const char* s) {
    DWORD w = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &w, 0);
}

void entry(void) {
    HRESULT hr;
    IMMDeviceEnumerator* enumerator = 0;
    IMMDevice* device = 0;
    IAudioClient* client = 0;
    IAudioRenderClient* render = 0;
    WAVEFORMATEX* format = 0;
    UINT32 frames = 0;

    hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, 0, CLSCTX_ALL,
                          &IID_IMMDeviceEnumerator, (void**)&enumerator);
    if (FAILED(hr) || !enumerator) { out("wasapi enum failed\n"); ExitProcess(1); }
    hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eConsole, &device);
    if (FAILED(hr) || !device) { out("wasapi device failed\n"); ExitProcess(2); }
    hr = IMMDevice_Activate(device, &IID_IAudioClient, CLSCTX_ALL, 0, (void**)&client);
    if (FAILED(hr) || !client) { out("wasapi activate failed\n"); ExitProcess(3); }
    hr = IAudioClient_GetMixFormat(client, &format);
    if (FAILED(hr) || !format) { out("wasapi format failed\n"); ExitProcess(4); }
    HANDLE event = CreateEventW(0, FALSE, FALSE, 0);
    if (!event) { out("wasapi event failed\n"); ExitProcess(5); }
    hr = IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED,
                                 AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                 1000000, 0, format, 0);
    if (FAILED(hr)) { out("wasapi init failed\n"); ExitProcess(5); }
    hr = IAudioClient_GetBufferSize(client, &frames);
    if (FAILED(hr) || !frames) { out("wasapi size failed\n"); ExitProcess(6); }
    hr = IAudioClient_GetService(client, &IID_IAudioRenderClient, (void**)&render);
    if (FAILED(hr) || !render) { out("wasapi service failed\n"); ExitProcess(7); }
    hr = IAudioClient_SetEventHandle(client, event);
    if (FAILED(hr)) { out("wasapi set event failed\n"); ExitProcess(8); }
    hr = IAudioClient_Start(client);
    if (FAILED(hr)) { out("wasapi start failed\n"); ExitProcess(9); }
    if (WaitForSingleObject(event, 1000) != WAIT_OBJECT_0) {
        out("wasapi event timeout\n");
        ExitProcess(10);
    }

    for (int i = 0; i < 20; i++) {
        UINT32 padding = 0;
        IAudioClient_GetCurrentPadding(client, &padding);
        UINT32 want = frames > padding ? frames - padding : 0;
        if (want > 256) want = 256;
        if (!want) { Sleep(5); continue; }
        BYTE* data = 0;
        hr = IAudioRenderClient_GetBuffer(render, want, &data);
        if (FAILED(hr) || !data) { out("wasapi buffer failed\n"); ExitProcess(11); }
        for (UINT32 j = 0; j < want; j++) {
            for (UINT32 c = 0; c < format->nChannels; c++) {
                int sample = (int)((i * 256 + j) & 63) * 512 - 16384;
                if (format->wBitsPerSample == 32)
                    ((float*)data)[j * format->nChannels + c] = (float)sample / 32768.0f;
                else if (format->wBitsPerSample == 16)
                    ((short*)data)[j * format->nChannels + c] = (short)sample;
                else
                    data[(j * format->nChannels + c) * (format->wBitsPerSample / 8)] = (BYTE)(sample >> 8);
            }
        }
        hr = IAudioRenderClient_ReleaseBuffer(render, want, 0);
        if (FAILED(hr)) { out("wasapi release failed\n"); ExitProcess(12); }
        Sleep(3);
    }

    IAudioClient_Stop(client);
    IAudioRenderClient_Release(render);
    IAudioClient_Release(client);
    CloseHandle(event);
    CoTaskMemFree(format);

    // Unsigned 8-bit PCM silence is 0x80, not zero. Reacquire the render
    // buffer after submitting a silent packet to inspect its contents.
    client = 0;
    render = 0;
    hr = IMMDevice_Activate(device, &IID_IAudioClient, CLSCTX_ALL, 0, (void**)&client);
    if (FAILED(hr) || !client) { out("wasapi u8 activate failed\n"); ExitProcess(13); }
    WAVEFORMATEX pcm = {0};
    pcm.wFormatTag = WAVE_FORMAT_PCM;
    pcm.nChannels = 1;
    pcm.nSamplesPerSec = 48000;
    pcm.nAvgBytesPerSec = 48000;
    pcm.nBlockAlign = 1;
    pcm.wBitsPerSample = 8;
    hr = IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, &pcm, 0);
    if (FAILED(hr)) { out("wasapi u8 init failed\n"); ExitProcess(14); }
    hr = IAudioClient_GetService(client, &IID_IAudioRenderClient, (void**)&render);
    if (FAILED(hr) || !render) { out("wasapi u8 service failed\n"); ExitProcess(15); }
    BYTE* silent = 0;
    hr = IAudioRenderClient_GetBuffer(render, 16, &silent);
    if (FAILED(hr) || !silent) { out("wasapi u8 buffer failed\n"); ExitProcess(16); }
    memset(silent, 0, 16);
    hr = IAudioRenderClient_ReleaseBuffer(render, 16, AUDCLNT_BUFFERFLAGS_SILENT);
    if (FAILED(hr)) { out("wasapi u8 release failed\n"); ExitProcess(17); }
    silent = 0;
    hr = IAudioRenderClient_GetBuffer(render, 16, &silent);
    if (FAILED(hr) || !silent) { out("wasapi u8 reacquire failed\n"); ExitProcess(18); }
    for (int i = 0; i < 16; i++) {
        if (silent[i] != 0x80) { out("wasapi u8 silence failed\n"); ExitProcess(19); }
    }
    IAudioRenderClient_ReleaseBuffer(render, 0, 0);
    IAudioRenderClient_Release(render);
    IAudioClient_Release(client);
    IMMDevice_Release(device);
    IMMDeviceEnumerator_Release(enumerator);
    out("wasapi ok\n");
    ExitProcess(0);
}
