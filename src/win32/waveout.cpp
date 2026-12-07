// Win32 waveform audio output (winmm waveOut*) on top of the SDL backend.
//
// FMOD 3/4 - used by many DirectX-era games, Just Cause 2 among them - probes
// the winmm output with waveOutGetNumDevs and disables audio entirely when no
// device is reported. The waveOut model is submit-based: the guest hands over
// WAVEHDR blocks, and once a block has been played Windows marks it
// WHDR_DONE and calls the waveOut callback, at which point the guest queues
// the next block. This implements that contract over a single SDL audio
// stream, with completion callbacks delivered from a guest thread so they may
// call back into Win32.

#include "win32/waveout.h"

#include "bridge/audio_out.h"
#include "core/fp_state.h"
#include "core/guest_thread.h"
#include "core/handles.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/sync.h"
#include "module/module.h"
#include "win32/win32.h"

#include <time.h>

namespace {

constexpr u32 MMSYSERR_NOERROR_ = 0;
constexpr u32 MMSYSERR_BADDEVICEID_ = 2;
constexpr u32 MMSYSERR_INVALHANDLE_ = 5;
constexpr u32 MMSYSERR_NODRIVER_ = 6;
constexpr u32 MMSYSERR_NOMEM_ = 7;
constexpr u32 MMSYSERR_NOTSUPPORTED_ = 8;
constexpr u32 MMSYSERR_BADERRNUM_ = 9;
constexpr u32 WAVERR_BADFORMAT_ = 32;
constexpr u32 WAVERR_STILLPLAYING_ = 33;
constexpr u32 WAVERR_UNPREPARED_ = 34;

constexpr u32 WHDR_DONE_ = 0x00000001;
constexpr u32 WHDR_PREPARED_ = 0x00000002;
constexpr u32 WHDR_INQUEUE_ = 0x00000010;

constexpr u32 WAVE_MAPPER_ = 0xffffffffu;
constexpr u32 CALLBACK_WINDOW_ = 0x00010000;
constexpr u32 CALLBACK_THREAD_ = 0x00020000;
constexpr u32 CALLBACK_FUNCTION_ = 0x00030000;
constexpr u32 CALLBACK_EVENT_ = 0x00050000;
constexpr u32 WAVE_FORMAT_QUERY_ = 0x0001;

constexpr u16 WAVE_FORMAT_PCM_ = 1;
constexpr u16 WAVE_FORMAT_IEEE_FLOAT_ = 3;
constexpr u16 WAVE_FORMAT_EXTENSIBLE_ = 0xFFFE;

constexpr u32 WOM_OPEN_ = 0x3BB;
constexpr u32 WOM_CLOSE_ = 0x3BC;
constexpr u32 WOM_DONE_ = 0x3BD;

constexpr u32 TIME_MS_ = 0x0001;
constexpr u32 TIME_SAMPLES_ = 0x0002;
constexpr u32 TIME_BYTES_ = 0x0004;

// 32-bit Windows guest layouts. WAVEFORMATEX is 2-byte packed (sizeof 18);
// without the attribute C++ rounds it to 20 and the EXTENSIBLE SubFormat GUID
// is read four bytes past its real position.
struct __attribute__((packed)) WaveFormatEx32 {
    u16 wFormatTag;
    u16 nChannels;
    u32 nSamplesPerSec;
    u32 nAvgBytesPerSec;
    u16 nBlockAlign;
    u16 wBitsPerSample;
    u16 cbSize;
};

struct __attribute__((packed)) WaveFormatExtensible32 {
    WaveFormatEx32 Format;
    u16 wValidBitsPerSample;
    u32 dwChannelMask;
    GUID SubFormat;
};

struct WaveHdr32 {
    u32 lpData;
    u32 dwBufferLength;
    u32 dwBytesRecorded;
    u32 dwUser;
    u32 dwFlags;
    u32 dwLoops;
    u32 lpNext;
    u32 reserved;
};

struct WaveOutCapsA {
    u16 wMid;
    u16 wPid;
    u32 vDriverVersion;
    char szPname[32];
    u32 dwFormats;
    u16 wChannels;
    u16 wReserved1;
    u32 dwSupport;
};

struct WaveOutCapsW {
    u16 wMid;
    u16 wPid;
    u32 vDriverVersion;
    u16 szPname[32];
    u32 dwFormats;
    u16 wChannels;
    u16 wReserved1;
    u32 dwSupport;
};

struct MmTime32 {
    u32 wType;
    union {
        u32 ms;
        u32 sample;
        u32 cb;
        u32 ticks;
        struct { u8 hour, min, sec, pad; } smpte;
        struct { u32 fps, frame, dummy, pad[2]; } midi;
    } u;
};

const GUID KSDATAFORMAT_SUBTYPE_PCM_ = {0x00000001, 0x0000, 0x0010,
                                        {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
const GUID KSDATAFORMAT_SUBTYPE_IEEE_FLOAT_ = {0x00000003, 0x0000, 0x0010,
                                               {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

constexpr u32 kMaxPending = 64;

struct PendingHeader {
    u32 hdr;
    u64 end_bytes; // cumulative stream position where this block ends
};

struct WaveOutObj {
    AudioOut* out;
    u32 handle;
    u32 rate;
    u32 frame_size;
    u32 callback;
    u32 instance;
    u32 callback_type;
    u32 volume;
    u64 submitted;
    bool paused;
    PendingHeader pending[kMaxPending];
    u32 pending_count;
    u32 callbacks_in_flight;
    // Headers detached for completion remain reserved until their callback is
    // delivered, even while the stream lock is released around guest code.
    u32 completing[kMaxPending * 2];
    u32 completing_count;
    bool worker_in_callback;
    bool reset_in_progress;
    mew4g_mutex_t lock;
    mew4g_cond_t cond;
    GuestThread worker;
    bool worker_started;
    bool stop;
};

// CALLBACK is __stdcall on i386: the callee pops the five arguments. Using
// cdecl here shifted our stack by 20 bytes after the callback returned, which
// sent the worker off into unmapped memory.
typedef void(__attribute__((stdcall))* WaveOutProc)(u32 hwo, u32 msg, u32 instance,
                                                    u32 p1, u32 p2);

extern "C" BOOL MEW4GAPI SetEvent(u32 handle);
extern "C" i32 MEW4GAPI PostMessageA(u32 hwnd, u32 msg, u32 wp, u32 lp);
extern "C" i32 MEW4GAPI PostThreadMessageA(u32 thread_id, u32 msg, u32 wp, u32 lp);

constexpr u32 kMaxWaveOutDevices = 4;

// waveOutSetVolume/GetVolume take a device ID (0 or WAVE_MAPPER), not the
// handle waveOutOpen returned. Keep the open devices and the device volume in a
// registry so the volume can be set before a stream is open and applied to
// every stream afterwards.
static WaveOutObj* g_waveout_devices[kMaxWaveOutDevices];
static mew4g_mutex_t g_waveout_registry_lock = MEW4G_MUTEX_INITIALIZER;
static u32 g_waveout_volume = 0xFFFFFFFFu;

WaveOutObj* from_handle(u32 h) {
    return (WaveOutObj*)handle_get(h, HANDLE_WAVEOUT);
}

void registry_add(WaveOutObj* o) {
    mew4g_mutex_lock(&g_waveout_registry_lock);
    for (u32 i = 0; i < kMaxWaveOutDevices; i++) {
        if (!g_waveout_devices[i]) {
            g_waveout_devices[i] = o;
            break;
        }
    }
    mew4g_mutex_unlock(&g_waveout_registry_lock);
}

void registry_remove(WaveOutObj* o) {
    mew4g_mutex_lock(&g_waveout_registry_lock);
    for (u32 i = 0; i < kMaxWaveOutDevices; i++) {
        if (g_waveout_devices[i] == o)
            g_waveout_devices[i] = nullptr;
    }
    mew4g_mutex_unlock(&g_waveout_registry_lock);
}

// Apply the stored device volume to a stream; both channels are averaged.
void apply_volume(WaveOutObj* o) {
    u32 left = o->volume & 0xFFFF;
    u32 right = (o->volume >> 16) & 0xFFFF;
    audio_out_set_gain(o->out, (float)((left + right) / 2) / 65535.0f);
}

bool is_zero_guid(const GUID* g) {
    static const GUID zero = {};
    return memcmp(g, &zero, sizeof(GUID)) == 0;
}

// Translate a guest WAVEFORMATEX(TENSIBLE) into the SDL backend's format.
bool format_to_audio(const WaveFormatEx32* wfx, u16* fmt, u32* channels, u32* rate,
                     u32* frame_size) {
    if (!wfx || !fmt || !channels || !rate || !frame_size)
        return false;
    if (wfx->nChannels == 0 || wfx->nChannels > 8 || wfx->nSamplesPerSec < 8000 ||
        wfx->nSamplesPerSec > 192000)
        return false;

    u16 tag = wfx->wFormatTag;
    u16 bits = wfx->wBitsPerSample;
    if (tag == WAVE_FORMAT_EXTENSIBLE_) {
        const WaveFormatExtensible32* ext = (const WaveFormatExtensible32*)wfx;
        if (wfx->cbSize < 22)
            return false;
        if (memcmp(&ext->SubFormat, &KSDATAFORMAT_SUBTYPE_IEEE_FLOAT_, sizeof(GUID)) == 0)
            tag = WAVE_FORMAT_IEEE_FLOAT_;
        else if (memcmp(&ext->SubFormat, &KSDATAFORMAT_SUBTYPE_PCM_, sizeof(GUID)) == 0 ||
                 is_zero_guid(&ext->SubFormat))
            tag = WAVE_FORMAT_PCM_;
        else
            return false;
    }

    if (tag == WAVE_FORMAT_IEEE_FLOAT_ && bits == 32)
        *fmt = AUDIO_OUT_F32LSB;
    else if (tag == WAVE_FORMAT_PCM_ && bits == 8)
        *fmt = AUDIO_OUT_U8;
    else if (tag == WAVE_FORMAT_PCM_ && bits == 16)
        *fmt = AUDIO_OUT_S16LSB;
    else if (tag == WAVE_FORMAT_PCM_ && bits == 32)
        *fmt = AUDIO_OUT_S32LSB;
    else
        return false;

    *channels = wfx->nChannels;
    *rate = wfx->nSamplesPerSec;
    u32 expected = (u32)wfx->nChannels * bits / 8;
    if (wfx->nBlockAlign && wfx->nBlockAlign != expected)
        return false;
    *frame_size = expected;
    return expected != 0;
}

u64 played_bytes(WaveOutObj* o) {
    u64 queued = (u64)audio_out_queued_frames(o->out, o->rate) * o->frame_size;
    return o->submitted > queued ? o->submitted - queued : 0;
}

void notify(WaveOutObj* o, u32 hdr, u32 message = WOM_DONE_) {
    switch (o->callback_type) {
    case CALLBACK_FUNCTION_:
        if (o->callback) {
            GuestCallFp fp;
            ((WaveOutProc)(uptr)o->callback)(o->handle, message, o->instance, hdr, 0);
        }
        break;
    case CALLBACK_EVENT_:
        if (o->callback)
            SetEvent(o->callback);
        break;
    case CALLBACK_WINDOW_:
        if (o->callback)
            PostMessageA(o->callback, message, o->handle, hdr);
        break;
    case CALLBACK_THREAD_:
        if (o->callback)
            PostThreadMessageA(o->callback, message, o->handle, hdr);
        break;
    default:
        break;
    }
}

void* worker_main(void* arg) {
    WaveOutObj* o = (WaveOutObj*)arg;
    mew4g_mutex_lock(&o->lock);
    while (!o->stop) {
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_nsec += 4 * 1000 * 1000;
        while (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_sec++;
            deadline.tv_nsec -= 1000000000L;
        }
        mew4g_cond_timedwait(&o->cond, &o->lock, &deadline);
        if (o->stop)
            break;

        if (o->completing_count || o->reset_in_progress)
            continue;
        // Compact holes left by callbacks before reserving a new batch.
        o->completing_count = 0;
        u64 played = played_bytes(o);
        // Must cover kMaxPending: with a smaller batch, headers past the batch
        // were removed from pending but never got WOM_DONE_, so the guest's
        // write callback stopped being called and its pipeline stalled.
        u32 done[kMaxPending];
        u32 ndone = 0;
        u32 keep = 0;
        for (u32 i = 0; i < o->pending_count; i++) {
            if (o->pending[i].end_bytes <= played) {
                if (ndone < (u32)ARRAY_SIZE(done)) {
                    u32 header = o->pending[i].hdr;
                    o->completing[ndone] = header;
                    done[ndone++] = header;
                }
            } else {
                o->pending[keep++] = o->pending[i];
            }
        }
        o->pending_count = keep;
        if (ndone) {
            o->completing_count = ndone;
            o->callbacks_in_flight++;
            o->worker_in_callback = true;
            for (u32 i = 0; i < ndone; i++) {
                WaveHdr32* h = (WaveHdr32*)(uptr)done[i];
                h->dwFlags = (h->dwFlags & ~WHDR_INQUEUE_) | WHDR_DONE_;
                for (u32 j = 0; j < o->completing_count; j++) {
                    if (o->completing[j] == done[i]) {
                        o->completing[j] = 0;
                        break;
                    }
                }
                mew4g_mutex_unlock(&o->lock);
                notify(o, done[i]);
                mew4g_mutex_lock(&o->lock);
            }
            o->worker_in_callback = false;
            o->callbacks_in_flight--;
            if (!o->callbacks_in_flight)
                o->completing_count = 0;
            mew4g_cond_broadcast(&o->cond);
        }
    }
    mew4g_mutex_unlock(&o->lock);
    return nullptr;
}

// Remove a snapshot while holding the stream lock; callbacks may queue new
// buffers and must not be swept into the reset currently being completed.
u32 take_pending_locked(WaveOutObj* o, u32 list[kMaxPending]) {
    u32 n = o->pending_count;
    for (u32 i = 0; i < n; i++)
        list[i] = o->pending[i].hdr;
    o->pending_count = 0;
    return n;
}

void notify_pending(WaveOutObj* o, const u32* list, u32 n) {
    for (u32 i = 0; i < n; i++) {
        mew4g_mutex_lock(&o->lock);
        for (u32 j = 0; j < o->completing_count; j++) {
            if (o->completing[j] == list[i]) {
                o->completing[j] = 0;
                break;
            }
        }
        WaveHdr32* h = (WaveHdr32*)(uptr)list[i];
        h->dwFlags = (h->dwFlags & ~WHDR_INQUEUE_) | WHDR_DONE_;
        mew4g_mutex_unlock(&o->lock);
        notify(o, list[i]);
    }
}

u32 MEW4GAPI waveout_get_num_devs() {
    return 1;
}

u32 MEW4GAPI waveout_get_dev_caps_a(u32 device, WaveOutCapsA* caps, u32 size) {
    if (device != WAVE_MAPPER_ && device != 0 && !from_handle(device))
        return MMSYSERR_BADDEVICEID_;
    if (!size)
        return MMSYSERR_NOERROR_;
    if (!caps)
        return MMSYSERR_NOMEM_;
    WaveOutCapsA result = {};
    result.wMid = 1;
    result.wPid = 1;
    result.vDriverVersion = 0x0100;
    strncpy(result.szPname, "audiobackend", sizeof(result.szPname) - 1);
    // 11.025/22.05/44.1 kHz mono and stereo, 8 and 16 bit.
    result.dwFormats = 0x0FFF;
    result.wChannels = 2;
    result.dwSupport = 0x000Cu; // WAVECAPS_VOLUME | WAVECAPS_LRVOLUME
    memcpy(caps, &result, size < sizeof(result) ? size : sizeof(result));
    return MMSYSERR_NOERROR_;
}

u32 MEW4GAPI waveout_get_dev_caps_w(u32 device, WaveOutCapsW* caps, u32 size) {
    if (device != WAVE_MAPPER_ && device != 0 && !from_handle(device))
        return MMSYSERR_BADDEVICEID_;
    if (!size)
        return MMSYSERR_NOERROR_;
    if (!caps)
        return MMSYSERR_NOMEM_;
    WaveOutCapsW result = {};
    result.wMid = 1;
    result.wPid = 1;
    result.vDriverVersion = 0x0100;
    utf8_to_utf16("audiobackend", -1, result.szPname, 32);
    result.dwFormats = 0x0FFF;
    result.wChannels = 2;
    result.dwSupport = 0x000Cu; // WAVECAPS_VOLUME | WAVECAPS_LRVOLUME
    memcpy(caps, &result, size < sizeof(result) ? size : sizeof(result));
    return MMSYSERR_NOERROR_;
}

u32 MEW4GAPI waveout_open(u32* phwo, u32 device, const WaveFormatEx32* wfx,
                          u32 callback, u32 instance, u32 flags) {
    if (!phwo && !(flags & WAVE_FORMAT_QUERY_))
        return MMSYSERR_INVALHANDLE_;
    if (device != WAVE_MAPPER_ && device != 0)
        return MMSYSERR_BADDEVICEID_;

    u16 fmt = 0;
    u32 channels = 0, rate = 0, frame_size = 0;
    if (!format_to_audio(wfx, &fmt, &channels, &rate, &frame_size))
        return WAVERR_BADFORMAT_;
    if (flags & WAVE_FORMAT_QUERY_)
        return MMSYSERR_NOERROR_;

    AudioOut* out = audio_out_open(fmt, channels, rate, 0);
    if (!out) {
        LOG_WARN("waveout: could not open the SDL audio device");
        return MMSYSERR_NODRIVER_;
    }
    audio_out_pause(out, false);

    WaveOutObj* obj = (WaveOutObj*)calloc(1, sizeof(WaveOutObj));
    if (!obj) {
        audio_out_close(out);
        return MMSYSERR_NOMEM_;
    }
    obj->out = out;
    obj->rate = rate;
    obj->frame_size = frame_size;
    obj->callback = callback;
    obj->instance = instance;
    obj->callback_type = flags & 0x00070000u;
    obj->volume = g_waveout_volume;
    mew4g_mutex_init(&obj->lock, 1);
    mew4g_cond_init(&obj->cond);

    u32 h = handle_alloc(HANDLE_WAVEOUT, obj);
    obj->handle = h;
    if (!h) {
        mew4g_cond_destroy(&obj->cond);
        mew4g_mutex_destroy(&obj->lock);
        audio_out_close(out);
        free(obj);
        return MMSYSERR_NOMEM_;
    }
    if (!guest_thread_create(256 * 1024, worker_main, obj, &obj->worker, false)) {
        LOG_WARN("waveout: cannot start the completion thread");
        handle_close(h, nullptr, nullptr);
        mew4g_cond_destroy(&obj->cond);
        mew4g_mutex_destroy(&obj->lock);
        audio_out_close(out);
        free(obj);
        return MMSYSERR_NOMEM_;
    }
    obj->worker_started = true;
    apply_volume(obj);
    registry_add(obj);
    // Keep the stream alive if a callback attempts to close it while opening.
    mew4g_mutex_lock(&obj->lock);
    obj->callbacks_in_flight++;
    *phwo = h;
    mew4g_mutex_unlock(&obj->lock);
    LOG_DEBUG("waveout: opened handle=%08x %u Hz, %u ch, frame=%u, callback=%08x type=%x",
              h, rate, channels, frame_size, callback, obj->callback_type);
    notify(obj, 0, WOM_OPEN_);
    mew4g_mutex_lock(&obj->lock);
    obj->callbacks_in_flight--;
    if (!obj->callbacks_in_flight)
        obj->completing_count = 0;
    mew4g_mutex_unlock(&obj->lock);
    return MMSYSERR_NOERROR_;
}

u32 MEW4GAPI waveout_close(u32 hwo) {
    WaveOutObj* o = from_handle(hwo);
    if (!o)
        return MMSYSERR_INVALHANDLE_;
    mew4g_mutex_lock(&o->lock);
    // Closing with queued headers or from a completion callback cannot safely
    // tear down the worker. Windows requires the buffers to be returned first.
    if (o->stop || o->pending_count || o->callbacks_in_flight ||
        (o->worker_started && guest_thread_current_id() == o->worker.id)) {
        mew4g_mutex_unlock(&o->lock);
        return WAVERR_STILLPLAYING_;
    }
    o->stop = true;
    mew4g_cond_broadcast(&o->cond);
    mew4g_mutex_unlock(&o->lock);
    registry_remove(o);
    if (o->worker_started && !guest_thread_join(&o->worker)) {
        LOG_ERROR("waveout: could not join completion thread");
        return MMSYSERR_NOMEM_;
    }
    // The handle is still valid during WOM_CLOSE; stop prevents recursive close.
    notify(o, 0, WOM_CLOSE_);
    handle_close(hwo, nullptr, nullptr);
    mew4g_cond_destroy(&o->cond);
    mew4g_mutex_destroy(&o->lock);
    if (o->out)
        audio_out_close(o->out);
    LOG_DEBUG("waveout: closed handle=%08x", hwo);
    free(o);
    return MMSYSERR_NOERROR_;
}

u32 MEW4GAPI waveout_prepare_header(u32 hwo, WaveHdr32* hdr, u32 size) {
    (void)size;
    WaveOutObj* o = from_handle(hwo);
    if (!o)
        return MMSYSERR_INVALHANDLE_;
    if (!hdr)
        return MMSYSERR_NOMEM_;
    mew4g_mutex_lock(&o->lock);
    if (!(hdr->dwFlags & WHDR_PREPARED_))
        hdr->dwFlags = (hdr->dwFlags | WHDR_PREPARED_) & ~(WHDR_DONE_ | WHDR_INQUEUE_);
    mew4g_mutex_unlock(&o->lock);
    return MMSYSERR_NOERROR_;
}

u32 MEW4GAPI waveout_unprepare_header(u32 hwo, WaveHdr32* hdr, u32 size) {
    (void)size;
    WaveOutObj* o = from_handle(hwo);
    if (!o)
        return MMSYSERR_INVALHANDLE_;
    if (!hdr)
        return MMSYSERR_NOMEM_;
    mew4g_mutex_lock(&o->lock);
    if (!(hdr->dwFlags & WHDR_PREPARED_)) {
        mew4g_mutex_unlock(&o->lock);
        return MMSYSERR_NOERROR_;
    }
    if (hdr->dwFlags & WHDR_INQUEUE_) {
        mew4g_mutex_unlock(&o->lock);
        return WAVERR_STILLPLAYING_;
    }
    hdr->dwFlags &= ~(WHDR_PREPARED_ | WHDR_DONE_);
    mew4g_mutex_unlock(&o->lock);
    return MMSYSERR_NOERROR_;
}

u32 MEW4GAPI waveout_write(u32 hwo, WaveHdr32* hdr, u32 size) {
    (void)size;
    WaveOutObj* o = from_handle(hwo);
    if (!o)
        return MMSYSERR_INVALHANDLE_;
    if (!hdr)
        return MMSYSERR_NOMEM_;
    mew4g_mutex_lock(&o->lock);
    if (o->stop) {
        mew4g_mutex_unlock(&o->lock);
        return MMSYSERR_INVALHANDLE_;
    }
    if (!(hdr->dwFlags & WHDR_PREPARED_)) {
        mew4g_mutex_unlock(&o->lock);
        return WAVERR_UNPREPARED_;
    }
    if (hdr->dwFlags & WHDR_INQUEUE_) {
        mew4g_mutex_unlock(&o->lock);
        return WAVERR_STILLPLAYING_;
    }
    for (u32 i = 0; i < o->completing_count; i++) {
        if (o->completing[i] == (u32)(uptr)hdr) {
            mew4g_mutex_unlock(&o->lock);
            return WAVERR_STILLPLAYING_;
        }
    }

    hdr->dwFlags = (hdr->dwFlags | WHDR_INQUEUE_) & ~WHDR_DONE_;
    if (!hdr->lpData || hdr->dwBufferLength == 0) {
        // An empty block completes immediately, as on Windows.
        hdr->dwFlags = (hdr->dwFlags & ~WHDR_INQUEUE_) | WHDR_DONE_;
        o->callbacks_in_flight++;
        mew4g_mutex_unlock(&o->lock);
        notify(o, (u32)(uptr)hdr);
        mew4g_mutex_lock(&o->lock);
        o->callbacks_in_flight--;
        mew4g_mutex_unlock(&o->lock);
        return MMSYSERR_NOERROR_;
    }

    if (o->pending_count >= kMaxPending) {
        hdr->dwFlags &= ~WHDR_INQUEUE_;
        mew4g_mutex_unlock(&o->lock);
        return MMSYSERR_NOMEM_;
    }
    bool queued = audio_out_queue(o->out, (const void*)(uptr)hdr->lpData, hdr->dwBufferLength);
    if (!queued) {
        hdr->dwFlags &= ~WHDR_INQUEUE_;
        mew4g_mutex_unlock(&o->lock);
        return MMSYSERR_NOMEM_;
    }
    o->submitted += hdr->dwBufferLength;
    o->pending[o->pending_count].hdr = (u32)(uptr)hdr;
    o->pending[o->pending_count].end_bytes = o->submitted;
    o->pending_count++;
    mew4g_mutex_unlock(&o->lock);
    return MMSYSERR_NOERROR_;
}

u32 MEW4GAPI waveout_reset(u32 hwo) {
    WaveOutObj* o = from_handle(hwo);
    if (!o)
        return MMSYSERR_INVALHANDLE_;
    u32 list[kMaxPending];
    mew4g_mutex_lock(&o->lock);
    // A reset callback may re-enter waveOutReset. Do not recursively detach
    // another batch while callbacks still own headers from this reset.
    if (o->reset_in_progress) {
        mew4g_mutex_unlock(&o->lock);
        return WAVERR_STILLPLAYING_;
    }
    o->reset_in_progress = true;
    // Wait for any in-flight worker completion batch so all previously
    // detached headers are marked WHDR_DONE before waveOutReset returns.
    if (!o->worker_started || guest_thread_current_id() != o->worker.id) {
        while (o->worker_in_callback)
            mew4g_cond_wait(&o->cond, &o->lock);
    }
    audio_out_clear(o->out);
    if (o->paused) {
        o->paused = false;
        audio_out_pause(o->out, false);
    }
    o->submitted = 0;
    u32 count = take_pending_locked(o, list);
    // Reserve detached headers until each callback is about to run. Reentrant
    // resets may append another batch, so compact previously released slots.
    u32 kept = 0;
    for (u32 i = 0; i < o->completing_count; i++)
        if (o->completing[i])
            o->completing[kept++] = o->completing[i];
    o->completing_count = kept;
    for (u32 i = 0; i < count; i++)
        o->completing[o->completing_count++] = list[i];
    // Even with no pending headers, keep the object alive across the
    // unlock and return path if another thread attempts to close it.
    o->callbacks_in_flight++;
    mew4g_mutex_unlock(&o->lock);
    notify_pending(o, list, count);
    mew4g_mutex_lock(&o->lock);
    o->callbacks_in_flight--;
    o->reset_in_progress = false;
    if (!o->callbacks_in_flight)
        o->completing_count = 0;
    mew4g_mutex_unlock(&o->lock);
    return MMSYSERR_NOERROR_;
}

u32 MEW4GAPI waveout_pause(u32 hwo) {
    WaveOutObj* o = from_handle(hwo);
    if (!o)
        return MMSYSERR_INVALHANDLE_;
    mew4g_mutex_lock(&o->lock);
    o->paused = true;
    audio_out_pause(o->out, true);
    mew4g_mutex_unlock(&o->lock);
    return MMSYSERR_NOERROR_;
}

u32 MEW4GAPI waveout_restart(u32 hwo) {
    WaveOutObj* o = from_handle(hwo);
    if (!o)
        return MMSYSERR_INVALHANDLE_;
    mew4g_mutex_lock(&o->lock);
    o->paused = false;
    audio_out_pause(o->out, false);
    mew4g_mutex_unlock(&o->lock);
    return MMSYSERR_NOERROR_;
}

u32 MEW4GAPI waveout_set_volume(u32 device, u32 volume) {
    if (device != 0 && device != WAVE_MAPPER_)
        return MMSYSERR_BADDEVICEID_;
    mew4g_mutex_lock(&g_waveout_registry_lock);
    g_waveout_volume = volume;
    for (u32 i = 0; i < kMaxWaveOutDevices; i++) {
        WaveOutObj* o = g_waveout_devices[i];
        if (!o)
            continue;
        mew4g_mutex_lock(&o->lock);
        o->volume = volume;
        apply_volume(o);
        mew4g_mutex_unlock(&o->lock);
    }
    mew4g_mutex_unlock(&g_waveout_registry_lock);
    return MMSYSERR_NOERROR_;
}

u32 MEW4GAPI waveout_get_volume(u32 device, u32* volume) {
    if (device != 0 && device != WAVE_MAPPER_)
        return MMSYSERR_BADDEVICEID_;
    if (!volume)
        return MMSYSERR_NOMEM_;
    mew4g_mutex_lock(&g_waveout_registry_lock);
    *volume = g_waveout_volume;
    mew4g_mutex_unlock(&g_waveout_registry_lock);
    return MMSYSERR_NOERROR_;
}

u32 MEW4GAPI waveout_get_position(u32 hwo, MmTime32* time, u32 size) {
    if (size < 12 || !is_guest_range(time, 12))
        return MMSYSERR_NOMEM_;
    WaveOutObj* o = from_handle(hwo);
    if (!o)
        return MMSYSERR_INVALHANDLE_;
    if (!time)
        return MMSYSERR_NOMEM_;
    mew4g_mutex_lock(&o->lock);
    u64 bytes = played_bytes(o);
    mew4g_mutex_unlock(&o->lock);
    if (!o->frame_size) {
        time->u.cb = (u32)bytes;
        return MMSYSERR_NOERROR_;
    }
    u64 frames = bytes / o->frame_size;
    switch (time->wType) {
    case TIME_SAMPLES_:
        time->u.sample = (u32)frames;
        break;
    case TIME_BYTES_:
        time->u.cb = (u32)bytes;
        break;
    case TIME_MS_:
    default:
        time->wType = TIME_MS_;
        time->u.ms = o->rate ? (u32)(frames * 1000ull / o->rate) : 0;
        break;
    }
    return MMSYSERR_NOERROR_;
}

u32 MEW4GAPI waveout_get_id(u32 hwo, u32* device) {
    if (!from_handle(hwo))
        return MMSYSERR_INVALHANDLE_;
    if (!device)
        return MMSYSERR_NOMEM_;
    *device = 0;
    return MMSYSERR_NOERROR_;
}

u32 MEW4GAPI waveout_get_error_text_a(u32 err, char* text, u32 size) {
    if (!size)
        return MMSYSERR_NOERROR_;
    if (!text)
        return MMSYSERR_NOMEM_;
    static const char* const general[] = {
        "No error", "Unspecified error", "Invalid device ID", "Driver not enabled",
        "Device already allocated", "Invalid handle", "No device driver", "Out of memory",
        "Operation not supported", "Invalid error number", "Invalid flag", "Invalid parameter",
        "Handle is busy", "Invalid alias", "Invalid registry database", "Registry key not found",
        "Registry read error", "Registry write error", "Registry delete error",
        "Registry value not found", "Driver callback unavailable", "More data available"
    };
    static const char* const wave[] = {
        "Unsupported waveform format", "Waveform buffer still playing",
        "Waveform buffer not prepared", "Synchronous device"
    };
    const char* msg;
    if (err < ARRAY_SIZE(general))
        msg = general[err];
    else if (err >= 32 && err - 32 < ARRAY_SIZE(wave))
        msg = wave[err - 32];
    else
        return MMSYSERR_BADERRNUM_;
    strncpy(text, msg, size - 1);
    text[size - 1] = 0;
    return MMSYSERR_NOERROR_;
}

u32 MEW4GAPI waveout_get_error_text_w(u32 err, u16* text, u32 size) {
    if (!size)
        return MMSYSERR_NOERROR_;
    if (!text)
        return MMSYSERR_NOMEM_;
    char tmp[128];
    u32 result = waveout_get_error_text_a(err, tmp, sizeof(tmp));
    if (result != MMSYSERR_NOERROR_)
        return result;
    utf8_to_utf16(tmp, -1, text, (i32)size);
    return MMSYSERR_NOERROR_;
}

u32 MEW4GAPI waveout_message(u32 hwo, u32 msg, u32 p1, u32 p2) {
    (void)hwo; (void)msg; (void)p1; (void)p2;
    return MMSYSERR_NOTSUPPORTED_;
}

// waveIn: no capture devices, but every entry point must exist so callers get
// a clean MMSYSERR_NODRIVER instead of a null function pointer.
u32 MEW4GAPI wavein_get_num_devs() {
    return 0;
}

u32 MEW4GAPI wavein_open(u32* phwi, u32 device, const WaveFormatEx32* wfx,
                         u32 callback, u32 instance, u32 flags) {
    (void)device; (void)wfx; (void)callback; (void)instance; (void)flags;
    if (phwi)
        *phwi = 0;
    return MMSYSERR_NODRIVER_;
}

u32 MEW4GAPI wavein_close(u32 hwi) {
    (void)hwi;
    return MMSYSERR_NODRIVER_;
}

u32 MEW4GAPI wavein_header(u32 hwi, void* hdr, u32 size) {
    (void)hwi; (void)hdr; (void)size;
    return MMSYSERR_NODRIVER_;
}

u32 MEW4GAPI wavein_one(u32 hwi) {
    (void)hwi;
    return MMSYSERR_NODRIVER_;
}

u32 MEW4GAPI wavein_get_position(u32 hwi, void* time, u32 size) {
    (void)hwi; (void)time; (void)size;
    return MMSYSERR_NODRIVER_;
}

u32 MEW4GAPI wavein_get_dev_caps_a(u32 device, void* caps, u32 size) {
    (void)device; (void)caps; (void)size;
    return MMSYSERR_NODRIVER_;
}

u32 MEW4GAPI wavein_get_dev_caps_w(u32 device, void* caps, u32 size) {
    (void)device; (void)caps; (void)size;
    return MMSYSERR_NODRIVER_;
}

u32 MEW4GAPI wavein_get_id(u32 hwi, u32* device) {
    (void)hwi;
    if (device)
        *device = 0;
    return MMSYSERR_NODRIVER_;
}

u32 MEW4GAPI wavein_get_error_text_a(u32 err, char* text, u32 size) {
    return waveout_get_error_text_a(err, text, size);
}

u32 MEW4GAPI wavein_get_error_text_w(u32 err, u16* text, u32 size) {
    return waveout_get_error_text_w(err, text, size);
}

u32 MEW4GAPI wavein_message(u32 hwi, u32 msg, u32 p1, u32 p2) {
    (void)hwi; (void)msg; (void)p1; (void)p2;
    return MMSYSERR_NOTSUPPORTED_;
}

} // namespace

static const ModuleExport g_waveout_exports[] = {
    {"waveOutGetNumDevs", 0, (void*)(uptr)&waveout_get_num_devs, nullptr},
    {"waveOutGetDevCapsA", 0, (void*)(uptr)&waveout_get_dev_caps_a, nullptr},
    {"waveOutGetDevCapsW", 0, (void*)(uptr)&waveout_get_dev_caps_w, nullptr},
    {"waveOutOpen", 0, (void*)(uptr)&waveout_open, nullptr},
    {"waveOutClose", 0, (void*)(uptr)&waveout_close, nullptr},
    {"waveOutPrepareHeader", 0, (void*)(uptr)&waveout_prepare_header, nullptr},
    {"waveOutUnprepareHeader", 0, (void*)(uptr)&waveout_unprepare_header, nullptr},
    {"waveOutWrite", 0, (void*)(uptr)&waveout_write, nullptr},
    {"waveOutReset", 0, (void*)(uptr)&waveout_reset, nullptr},
    {"waveOutPause", 0, (void*)(uptr)&waveout_pause, nullptr},
    {"waveOutRestart", 0, (void*)(uptr)&waveout_restart, nullptr},
    {"waveOutSetVolume", 0, (void*)(uptr)&waveout_set_volume, nullptr},
    {"waveOutGetVolume", 0, (void*)(uptr)&waveout_get_volume, nullptr},
    {"waveOutGetPosition", 0, (void*)(uptr)&waveout_get_position, nullptr},
    {"waveOutGetID", 0, (void*)(uptr)&waveout_get_id, nullptr},
    {"waveOutGetErrorTextA", 0, (void*)(uptr)&waveout_get_error_text_a, nullptr},
    {"waveOutGetErrorTextW", 0, (void*)(uptr)&waveout_get_error_text_w, nullptr},
    {"waveOutMessage", 0, (void*)(uptr)&waveout_message, nullptr},

    {"waveInGetNumDevs", 0, (void*)(uptr)&wavein_get_num_devs, nullptr},
    {"waveInOpen", 0, (void*)(uptr)&wavein_open, nullptr},
    {"waveInClose", 0, (void*)(uptr)&wavein_close, nullptr},
    {"waveInPrepareHeader", 0, (void*)(uptr)&wavein_header, nullptr},
    {"waveInUnprepareHeader", 0, (void*)(uptr)&wavein_header, nullptr},
    {"waveInAddBuffer", 0, (void*)(uptr)&wavein_header, nullptr},
    {"waveInStart", 0, (void*)(uptr)&wavein_one, nullptr},
    {"waveInStop", 0, (void*)(uptr)&wavein_one, nullptr},
    {"waveInReset", 0, (void*)(uptr)&wavein_one, nullptr},
    {"waveInGetPosition", 0, (void*)(uptr)&wavein_get_position, nullptr},
    {"waveInGetDevCapsA", 0, (void*)(uptr)&wavein_get_dev_caps_a, nullptr},
    {"waveInGetDevCapsW", 0, (void*)(uptr)&wavein_get_dev_caps_w, nullptr},
    {"waveInGetID", 0, (void*)(uptr)&wavein_get_id, nullptr},
    {"waveInGetErrorTextA", 0, (void*)(uptr)&wavein_get_error_text_a, nullptr},
    {"waveInGetErrorTextW", 0, (void*)(uptr)&wavein_get_error_text_w, nullptr},
    {"waveInMessage", 0, (void*)(uptr)&wavein_message, nullptr},
};

void waveout_install(void* winmm_module) {
    Module* m = (Module*)winmm_module;
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_waveout_exports); i++) {
        if (module_set_export_fn(m, g_waveout_exports[i].name, g_waveout_exports[i].fn) ||
            module_add_export(m, g_waveout_exports[i].name, g_waveout_exports[i].fn))
            installed++;
    }
    LOG_DEBUG("winmm: installed %u waveform audio exports", installed);
}

void waveout_shutdown(void) {
}
