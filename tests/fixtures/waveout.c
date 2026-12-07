#include <windows.h>
#include <mmsystem.h>

#define WAVE_FORMAT_EXTENSIBLE 0xFFFE
typedef struct {
    WAVEFORMATEX Format;
    union {
        WORD wValidBitsPerSample;
        WORD wSamplesPerBlock;
        WORD wReserved;
    } Samples;
    DWORD dwChannelMask;
    GUID SubFormat;
} WAVEFORMATEXTENSIBLE;

static void out(const char* s) {
    DWORD w;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &w, 0);
}

static volatile LONG g_done;
static WAVEHDR g_hdr[2];
static short g_pcm[2][2048 * 2];
static volatile LONG g_requeue;
static volatile LONG g_requeue_result;
static volatile LONG g_callback_active;
static volatile LONG g_opened, g_closed, g_lifecycle_bad;
static DWORD g_lifecycle_thread;
static HWAVEOUT g_lifecycle_handle;

static void CALLBACK wave_proc(HWAVEOUT hwo, UINT msg, DWORD_PTR inst, DWORD_PTR p1,
                               DWORD_PTR p2) {
    if (msg == WOM_OPEN || msg == WOM_CLOSE) {
        if (inst != 0x12345678 || p1 || p2 || GetCurrentThreadId() != g_lifecycle_thread)
            InterlockedExchange(&g_lifecycle_bad, 1);
        if (msg == WOM_OPEN) {
            g_lifecycle_handle = hwo;
            InterlockedIncrement(&g_opened);
        } else {
            if (hwo != g_lifecycle_handle)
                InterlockedExchange(&g_lifecycle_bad, 1);
            InterlockedIncrement(&g_closed);
        }
    } else if (msg == WOM_DONE) {
        InterlockedExchange(&g_callback_active, 1);
        if (InterlockedExchange(&g_requeue, 0))
            g_requeue_result = waveOutWrite(hwo, (WAVEHDR*)p1, sizeof(WAVEHDR)) == MMSYSERR_NOERROR ? 1 : -1;
        InterlockedIncrement(&g_done);
        InterlockedExchange(&g_callback_active, 0);
    }
}

void entry(void) {
    {
        static const unsigned char wav[] = {
            'R','I','F','F', 40,0,0,0, 'W','A','V','E',
            'f','m','t',' ', 16,0,0,0, 1,0, 1,0, 0x40,0x1f,0,0,
            0x80,0x3e,0,0, 2,0, 16,0,
            'd','a','t','a', 4,0,0,0, 0,0,0,0
        };
        const char* path = "C:\\mew4g_playsound.wav";
        DWORD n = 0;
        HANDLE file = CreateFileA(path, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
        if (file == INVALID_HANDLE_VALUE || !WriteFile(file, wav, sizeof(wav), &n, 0) || n != sizeof(wav))
            { out("playsound fixture creation failed\n"); ExitProcess(22); }
        CloseHandle(file);
        if (!PlaySoundA(path, 0, SND_FILENAME | SND_SYNC) ||
            PlaySoundA("C:\\mew4g_missing.wav", 0, SND_FILENAME | SND_SYNC) ||
            PlaySoundA(path, 0, SND_FILENAME | SND_ASYNC))
            { out("playsound failed\n"); ExitProcess(23); }
        DeleteFileA(path);
    }
    UINT devs = waveOutGetNumDevs();
    if (devs < 1) {
        out("waveout no devices\n");
        ExitProcess(1);
    }

    {
        char a[3] = {'x', 'x', 'x'};
        WCHAR w[3] = {'x', 'x', 'x'};
        char out_error[128], in_error[128], success[128];
        if (waveOutGetErrorTextA(MMSYSERR_NOERROR, NULL, 0) != MMSYSERR_NOERROR ||
            waveOutGetErrorTextW(MMSYSERR_NOERROR, NULL, 0) != MMSYSERR_NOERROR ||
            waveOutGetErrorTextA(MMSYSERR_NOERROR, a, 2) != MMSYSERR_NOERROR ||
            waveOutGetErrorTextW(MMSYSERR_NOERROR, w, 2) != MMSYSERR_NOERROR ||
            a[1] != 0 || a[2] != 'x' || w[1] != 0 || w[2] != 'x' ||
            waveOutGetErrorTextA(MMSYSERR_NOERROR, NULL, 1) == MMSYSERR_NOERROR ||
            waveOutGetErrorTextW(MMSYSERR_NOERROR, NULL, 1) == MMSYSERR_NOERROR ||
            waveOutGetErrorTextA(WAVERR_BADFORMAT, out_error, sizeof(out_error)) != MMSYSERR_NOERROR ||
            waveInGetErrorTextA(WAVERR_BADFORMAT, in_error, sizeof(in_error)) != MMSYSERR_NOERROR ||
            waveOutGetErrorTextA(MMSYSERR_NOERROR, success, sizeof(success)) != MMSYSERR_NOERROR ||
            lstrcmpA(out_error, in_error) || !lstrcmpA(out_error, success) ||
            waveOutGetErrorTextA(0xffffffffu, out_error, sizeof(out_error)) != MMSYSERR_BADERRNUM ||
            waveOutGetErrorTextW(0xffffffffu, w, 3) != MMSYSERR_BADERRNUM ||
            waveInGetErrorTextA(0xffffffffu, in_error, sizeof(in_error)) != MMSYSERR_BADERRNUM) {
            out("waveout error text bounds failed\n"); ExitProcess(21);
        }
    }
    WAVEOUTCAPSA caps;
    if (waveOutGetDevCapsA(WAVE_MAPPER, &caps, sizeof(caps)) != MMSYSERR_NOERROR ||
        caps.wChannels < 2 || !caps.szPname[0] ||
        (caps.dwFormats & (WAVE_FORMAT_2M16 | WAVE_FORMAT_2S16 |
                           WAVE_FORMAT_4M16 | WAVE_FORMAT_4S16)) !=
            (WAVE_FORMAT_2M16 | WAVE_FORMAT_2S16 | WAVE_FORMAT_4M16 | WAVE_FORMAT_4S16)) {
        out("waveout devcaps failed\n");
        ExitProcess(2);
    }

    WAVEFORMATEX wfx;
    ZeroMemory(&wfx, sizeof(wfx));
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = 2;
    wfx.nSamplesPerSec = 44100;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = 4;
    wfx.nAvgBytesPerSec = 44100 * 4;

    HWAVEOUT hwo = 0;
    if (waveOutOpen(0, WAVE_MAPPER, &wfx, 0, 0, WAVE_FORMAT_QUERY) != MMSYSERR_NOERROR ||
        waveOutOpen(&hwo, WAVE_MAPPER, &wfx, 0, 0, WAVE_FORMAT_QUERY) != MMSYSERR_NOERROR) {
        out("waveout format query failed\n"); ExitProcess(16);
    }
    g_lifecycle_thread = GetCurrentThreadId();
    if (waveOutOpen(&hwo, WAVE_MAPPER, &wfx, (DWORD_PTR)wave_proc, 0x12345678,
                    CALLBACK_FUNCTION) != MMSYSERR_NOERROR || !hwo ||
        g_opened != 1 || g_lifecycle_bad || g_lifecycle_handle != hwo) {
        out("waveout open failed\n");
        ExitProcess(3);
    }

    {
        WAVEOUTCAPSA short_a;
        WAVEOUTCAPSW short_w;
        memset(&short_a, 0xa5, sizeof(short_a));
        memset(&short_w, 0xa5, sizeof(short_w));
        if (waveOutGetDevCapsA((UINT_PTR)hwo, &short_a, sizeof(short_a.wMid)) != MMSYSERR_NOERROR ||
            short_a.wMid != caps.wMid || short_a.wPid != 0xa5a5 ||
            waveOutGetDevCapsW((UINT_PTR)hwo, &short_w, sizeof(short_w.wMid)) != MMSYSERR_NOERROR ||
            short_w.wMid != caps.wMid || short_w.wPid != 0xa5a5 ||
            waveOutGetDevCapsA(0, NULL, 0) != MMSYSERR_NOERROR ||
            waveOutGetDevCapsW(0, NULL, 0) != MMSYSERR_NOERROR) {
            out("waveout partial devcaps failed\n"); ExitProcess(18);
        }
    }
    {
        HANDLE queue = CreateTimerQueue();
        if (!queue || waveOutPause((HWAVEOUT)queue) != MMSYSERR_INVALHANDLE ||
            CloseHandle(hwo) || !DeleteTimerQueueEx(queue, INVALID_HANDLE_VALUE)) {
            out("waveout handle type validation failed\n"); ExitProcess(17);
        }
    }
    for (int b = 0; b < 2; b++) {
        for (int i = 0; i < 2048 * 2; i++)
            g_pcm[b][i] = 0x0400;
        ZeroMemory(&g_hdr[b], sizeof(g_hdr[b]));
        g_hdr[b].lpData = (LPSTR)g_pcm[b];
        g_hdr[b].dwBufferLength = sizeof(g_pcm[b]);
        if (waveOutPrepareHeader(hwo, &g_hdr[b], sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            out("waveout prepare failed\n");
            ExitProcess(4);
        }
        if (waveOutWrite(hwo, &g_hdr[b], sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            out("waveout write failed\n");
            ExitProcess(5);
        }
    }

    DWORD start = GetTickCount();
    while (g_done < 2 && GetTickCount() - start < 3000)
        Sleep(10);
    while (g_callback_active && GetTickCount() - start < 3000)
        Sleep(1);
    if (g_done < 2 || g_callback_active) {
        out("waveout no completion\n");
        ExitProcess(6);
    }
    if (!(g_hdr[0].dwFlags & WHDR_DONE) || !(g_hdr[1].dwFlags & WHDR_DONE)) {
        out("waveout header not done\n");
        ExitProcess(7);
    }
    DWORD done_flags = g_hdr[0].dwFlags;
    if (waveOutPrepareHeader(hwo, &g_hdr[0], sizeof(WAVEHDR)) != MMSYSERR_NOERROR ||
        g_hdr[0].dwFlags != done_flags) {
        out("waveout repeated prepare done failed\n"); ExitProcess(19);
    }

    MMTIME mt;
    mt.wType = TIME_MS;
    if (waveOutGetPosition(hwo, &mt, sizeof(mt)) != MMSYSERR_NOERROR || mt.u.ms == 0) {
        out("waveout position failed\n");
        ExitProcess(8);
    }

    // Reset must return old buffers without consuming a new buffer submitted
    // reentrantly by the completion callback.
    if (waveOutPause(hwo) != MMSYSERR_NOERROR ||
        waveOutWrite(hwo, &g_hdr[0], sizeof(WAVEHDR)) != MMSYSERR_NOERROR ||
        waveOutPrepareHeader(hwo, &g_hdr[0], sizeof(WAVEHDR)) != MMSYSERR_NOERROR ||
        !(g_hdr[0].dwFlags & WHDR_INQUEUE) ||
        waveOutWrite(hwo, &g_hdr[0], sizeof(WAVEHDR)) != WAVERR_STILLPLAYING ||
        waveOutUnprepareHeader(hwo, &g_hdr[0], sizeof(WAVEHDR)) != WAVERR_STILLPLAYING ||
        waveOutClose(hwo) != WAVERR_STILLPLAYING) {
        out("waveout pending close failed\n");
        ExitProcess(13);
    }
    g_requeue = 1;
    g_requeue_result = 0;
    if (waveOutReset(hwo) != MMSYSERR_NOERROR || g_requeue_result != 1 ||
        !(g_hdr[0].dwFlags & WHDR_INQUEUE)) {
        out("waveout reset requeue failed\n");
        ExitProcess(14);
    }
    if (waveOutReset(hwo) != MMSYSERR_NOERROR) {
        out("waveout second reset failed\n");
        ExitProcess(15);
    }
    if (waveOutUnprepareHeader(hwo, &g_hdr[0], sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
        out("waveout unprepare failed\n");
        ExitProcess(9);
    }
    MMRESULT close_result = WAVERR_STILLPLAYING;
    for (int i = 0; i < 100 && close_result == WAVERR_STILLPLAYING; i++) {
        close_result = waveOutClose(hwo);
        if (close_result == WAVERR_STILLPLAYING)
            Sleep(1);
    }
    if (close_result != MMSYSERR_NOERROR || g_closed != 1 || g_lifecycle_bad) {
        out("waveout close failed\n");
        ExitProcess(10);
    }
    {
        MSG msg;
        PeekMessageA(&msg, NULL, 0, 0, PM_NOREMOVE);
        if (waveOutOpen(&hwo, WAVE_MAPPER, &wfx, GetCurrentThreadId(), 0,
                        CALLBACK_THREAD) != MMSYSERR_NOERROR ||
            !PeekMessageA(&msg, NULL, WOM_OPEN, WOM_OPEN, PM_REMOVE) ||
            msg.wParam != (WPARAM)hwo || msg.lParam != 0 ||
            waveOutClose(hwo) != MMSYSERR_NOERROR ||
            !PeekMessageA(&msg, NULL, WOM_CLOSE, WOM_CLOSE, PM_REMOVE) ||
            msg.wParam != (WPARAM)hwo || msg.lParam != 0) {
            out("waveout thread lifecycle failed\n"); ExitProcess(20);
        }
    }
    // WAVE_FORMAT_EXTENSIBLE: the SubFormat GUID has to be read from the
    // packed Windows layout, not from a naturally aligned C struct.
    WAVEFORMATEXTENSIBLE wext;
    ZeroMemory(&wext, sizeof(wext));
    wext.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wext.Format.nChannels = 2;
    wext.Format.nSamplesPerSec = 48000;
    wext.Format.wBitsPerSample = 32;
    wext.Format.nBlockAlign = 8;
    wext.Format.nAvgBytesPerSec = 48000 * 8;
    wext.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wext.Samples.wValidBitsPerSample = 32;
    wext.dwChannelMask = 3;
    static const GUID float_subformat = {0x00000003, 0x0000, 0x0010,
                                         {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
    wext.SubFormat = float_subformat;

    if (waveOutOpen(&hwo, WAVE_MAPPER, &wext.Format, 0, 0, WAVE_FORMAT_QUERY) !=
        MMSYSERR_NOERROR) {
        out("waveout extensible query failed\n");
        ExitProcess(11);
    }
    if (waveOutOpen(&hwo, WAVE_MAPPER, &wext.Format, 0, 0,
                    CALLBACK_NULL) != MMSYSERR_NOERROR || !hwo) {
        out("waveout extensible open failed\n");
        ExitProcess(12);
    }
    waveOutClose(hwo);

    out("waveout ok\n");
    ExitProcess(0);
}
