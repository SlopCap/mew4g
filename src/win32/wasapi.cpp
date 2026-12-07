#include "win32/wasapi.h"
#include "win32/win32.h"
#include "core/handles.h"
#include "core/log.h"
#include "core/sdl_thread.h"
#include "bridge/audio_out.h"

#include <pthread.h>
#include <time.h>
#include "core/sync.h"

namespace {

constexpr i32 S_OK_ = 0;
constexpr i32 S_FALSE_ = 1;
constexpr i32 E_NOINTERFACE_ = (i32)0x80004002u;
constexpr i32 E_INVALIDARG_ = (i32)0x80070057u;
constexpr i32 E_POINTER_ = (i32)0x80004003u;
constexpr i32 E_FAIL_ = (i32)0x80004005u;
constexpr i32 E_OUTOFMEMORY_ = (i32)0x8007000Eu;
constexpr i32 AUDCLNT_E_NOT_INITIALIZED_ = (i32)0x88890001u;
constexpr i32 AUDCLNT_E_ALREADY_INITIALIZED_ = (i32)0x88890002u;
constexpr i32 AUDCLNT_E_DEVICE_INVALIDATED_ = (i32)0x88890004u;
constexpr i32 AUDCLNT_E_NOT_STOPPED_ = (i32)0x88890005u;
constexpr i32 AUDCLNT_E_BUFFER_TOO_LARGE_ = (i32)0x88890006u;
constexpr i32 AUDCLNT_E_UNSUPPORTED_FORMAT_ = (i32)0x88890008u;
constexpr i32 AUDCLNT_E_OUT_OF_ORDER_ = (i32)0x88890007u;
constexpr i32 AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED_ = (i32)0x8889000Fu;

const GUID IID_IUnknown_ = {0x00000000, 0x0000, 0x0000,
                            {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
const GUID IID_IAudioClient_ = {0x1CB9AD4C, 0xDBFA, 0x4C32,
                                {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
const GUID IID_IAudioRenderClient_ = {0xF294ACFC, 0x3146, 0x4483,
                                      {0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2}};
const GUID IID_IAudioClock_ = {0xCD63314F, 0x3FBA, 0x4A1B,
                               {0x81, 0x2F, 0xEF, 0x96, 0x35, 0x87, 0x28, 0xE7}};
const GUID IID_ISimpleAudioVolume_ = {0x87CE5498, 0x68D6, 0x44E5,
                                      {0x92, 0x15, 0x6D, 0xA4, 0x7E, 0xF8, 0x83, 0xD8}};
const GUID IID_IAudioClock2_ = {0x6F49FF73, 0x6727, 0x49AC,
                                {0xA0, 0x08, 0x96, 0x41, 0xE0, 0xA3, 0xE1, 0xE0}};
const GUID IID_IAudioSessionControl_ = {0xF4B1A599, 0x7266, 0x4319,
                                        {0xA8, 0xCA, 0xE7, 0x0A, 0xCB, 0x11, 0xE8, 0xCD}};
const GUID IID_IAudioSessionControl2_ = {0xBFB7FF88, 0x7239, 0x4FC9,
                                         {0x8F, 0xA2, 0x07, 0xC9, 0x50, 0xBE, 0x9C, 0x6D}};

const GUID KSDATAFORMAT_SUBTYPE_PCM_ = {0x00000001, 0x0000, 0x0010,
                                        {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
const GUID KSDATAFORMAT_SUBTYPE_IEEE_FLOAT_ = {0x00000003, 0x0000, 0x0010,
                                               {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

constexpr u16 WAVE_FORMAT_PCM_ = 1;
constexpr u16 WAVE_FORMAT_IEEE_FLOAT_ = 3;
constexpr u16 WAVE_FORMAT_EXTENSIBLE_ = 0xFFFE;
constexpr u32 AUDCLNT_SHAREMODE_SHARED_ = 0;
constexpr u32 AUDCLNT_STREAMFLAGS_EVENTCALLBACK_ = 0x00040000;
constexpr u32 AUDCLNT_BUFFERFLAGS_SILENT_ = 0x2;

// Windows headers pack these to 2-byte alignment (sizeof(WAVEFORMATEX) == 18).
// Without the packing the C++ compiler rounds the struct up to 20 bytes and
// every member after cbSize lands four bytes too late: the SubFormat GUID was
// written to the guest at the wrong offset, so callers passed back a format
// whose subtype looked like garbage and every shared-mode Initialize failed.
struct __attribute__((packed)) WAVEFORMATEX_ {
    u16 wFormatTag;
    u16 nChannels;
    u32 nSamplesPerSec;
    u32 nAvgBytesPerSec;
    u16 nBlockAlign;
    u16 wBitsPerSample;
    u16 cbSize;
};

struct __attribute__((packed)) WAVEFORMATEXTENSIBLE_ {
    WAVEFORMATEX_ Format;
    union {
        u16 wValidBitsPerSample;
        u16 wSamplesPerBlock;
        u16 wReserved;
    } Samples;
    u32 dwChannelMask;
    GUID SubFormat;
};

struct AudioClient;
struct AudioClock;
struct SimpleAudioVolume;
struct AudioSessionControl;

struct AudioRenderClient {
    const void* vtbl;
    u32 refs;
    AudioClient* owner;
};

struct AudioClientVtbl {
    i32(MEW4GAPI* QueryInterface)(void*, const GUID*, void**);
    u32(MEW4GAPI* AddRef)(void*);
    u32(MEW4GAPI* Release)(void*);
    i32(MEW4GAPI* Initialize)(void*, u32, u32, i64, i64, const WAVEFORMATEX_*, const GUID*);
    i32(MEW4GAPI* GetBufferSize)(void*, u32*);
    i32(MEW4GAPI* GetStreamLatency)(void*, i64*);
    i32(MEW4GAPI* GetCurrentPadding)(void*, u32*);
    i32(MEW4GAPI* IsFormatSupported)(void*, u32, const WAVEFORMATEX_*, WAVEFORMATEX_**);
    i32(MEW4GAPI* GetMixFormat)(void*, WAVEFORMATEX_**);
    i32(MEW4GAPI* GetDevicePeriod)(void*, i64*, i64*);
    i32(MEW4GAPI* Start)(void*);
    i32(MEW4GAPI* Stop)(void*);
    i32(MEW4GAPI* Reset)(void*);
    i32(MEW4GAPI* SetEventHandle)(void*, u32);
    i32(MEW4GAPI* GetService)(void*, const GUID*, void**);
};

struct AudioClient {
    const AudioClientVtbl* vtbl;
    u32 refs;
    AudioOut* out;
    u32 guest_rate;
    u32 guest_frame_size;
    u8 silence_byte;
    u32 buffer_frames;
    u8* buffer;
    bool acquired;
    u32 acquired_frames;
    bool initialized;
    bool started;
    i64 buffer_duration;
    u32 event_handle;
    bool event_mode;
    Mew4gThread* event_thread;
    // Serializes Start/Stop/SetEventHandle (state change + thread join/create)
    // so a Start racing a Stop cannot be swallowed by an in-flight join.
    mew4g_mutex_t event_control_mutex;
    mew4g_mutex_t event_mutex;
    mew4g_cond_t event_cond;
    bool event_thread_started;
    bool event_stop;
    u64 frames_submitted;
    float master_volume;
    bool muted;
};

extern "C" BOOL MEW4GAPI SetEvent(u32 handle);

void* event_thread_main(void* arg);

struct AudioRenderClientVtbl {
    i32(MEW4GAPI* QueryInterface)(void*, const GUID*, void**);
    u32(MEW4GAPI* AddRef)(void*);
    u32(MEW4GAPI* Release)(void*);
    i32(MEW4GAPI* GetBuffer)(void*, u32, u8**);
    i32(MEW4GAPI* ReleaseBuffer)(void*, u32, u32);
};

bool guid_eq(const GUID* a, const GUID* b) {
    return a && b && memcmp(a, b, sizeof(GUID)) == 0;
}

u32 next_pow2(u32 value) {
    if (value < 2)
        return 2;
    value--;
    value |= value >> 1;
    value |= value >> 2;
    value |= value >> 4;
    value |= value >> 8;
    value |= value >> 16;
    return value + 1;
}

u16 format_tag(const WAVEFORMATEX_* format, GUID* subformat, u32* channel_mask) {
    *subformat = GUID{};
    *channel_mask = 0;
    if (!format)
        return 0;
    u16 tag = format->wFormatTag;
    if (tag == WAVE_FORMAT_EXTENSIBLE_ && format->cbSize >= 22) {
        const WAVEFORMATEXTENSIBLE_* ext = (const WAVEFORMATEXTENSIBLE_*)format;
        *subformat = ext->SubFormat;
        *channel_mask = ext->dwChannelMask;
        tag = (u16)ext->SubFormat.Data1;
    }
    return tag;
}

bool guest_format(const WAVEFORMATEX_* format, u16* sdl_format,
                  u32* channels, u32* rate, u32* frame_size) {
    GUID subformat;
    u32 channel_mask = 0;
    u16 tag = format_tag(format, &subformat, &channel_mask);
    (void)channel_mask;
    if (!format || !sdl_format || !channels || !rate || !frame_size)
        return false;
    if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE_ &&
        (format->cbSize < 22 ||
         (!guid_eq(&subformat, &KSDATAFORMAT_SUBTYPE_PCM_) &&
          !guid_eq(&subformat, &KSDATAFORMAT_SUBTYPE_IEEE_FLOAT_))))
        return false;
    if (format->nChannels == 0 || format->nChannels > 8 ||
        format->nSamplesPerSec < 8000 || format->nSamplesPerSec > 192000)
        return false;

    if (tag == WAVE_FORMAT_IEEE_FLOAT_ && format->wBitsPerSample == 32) {
        *sdl_format = AUDIO_OUT_F32LSB;
    } else if (tag == WAVE_FORMAT_PCM_) {
        switch (format->wBitsPerSample) {
        case 8:  *sdl_format = AUDIO_OUT_U8; break;
        case 16: *sdl_format = AUDIO_OUT_S16LSB; break;
        case 32: *sdl_format = AUDIO_OUT_S32LSB; break;
        default: return false;
        }
    } else {
        return false;
    }

    *channels = format->nChannels;
    *rate = format->nSamplesPerSec;
    // The SDL stream's frame size is derived from channels/bits, so a bogus
    // nBlockAlign would size the guest buffer and the position/queue math
    // differently from what SDL actually consumes. Windows rejects such a
    // format too (AUDCLNT_E_UNSUPPORTED_FORMAT).
    u32 expected_frame_size = (*channels * format->wBitsPerSample) / 8;
    if (expected_frame_size == 0)
        return false;
    if (format->nBlockAlign != 0 && format->nBlockAlign != expected_frame_size)
        return false;
    *frame_size = expected_frame_size;
    return true;
}

WAVEFORMATEX_* make_mix_format() {
    WAVEFORMATEXTENSIBLE_* ext = (WAVEFORMATEXTENSIBLE_*)calloc(1, sizeof(WAVEFORMATEXTENSIBLE_));
    if (!ext)
        return nullptr;
    ext->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE_;
    ext->Format.nChannels = 2;
    ext->Format.nSamplesPerSec = 48000;
    ext->Format.wBitsPerSample = 32;
    ext->Format.nBlockAlign = 8;
    ext->Format.nAvgBytesPerSec = 48000 * 8;
    ext->Format.cbSize = 22;
    ext->Samples.wValidBitsPerSample = 32;
    ext->dwChannelMask = 0x3;
    ext->SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT_;
    return (WAVEFORMATEX_*)ext;
}

// Both helpers expect event_control_mutex to be held by the caller.
static void ensure_event_thread_locked(AudioClient* client) {
    if (client->event_mode && client->event_handle &&
        client->started && !client->event_thread_started) {
        client->event_stop = false;
        if ((client->event_thread = mew4g_thread_create(
                 "mew4g-wasapi", event_thread_main, client, 0, 0)))
            client->event_thread_started = true;
    }
}

static void stop_event_thread_locked(AudioClient* client) {
    mew4g_mutex_lock(&client->event_mutex);
    if (!client->event_thread_started) {
        mew4g_mutex_unlock(&client->event_mutex);
        return;
    }
    client->event_stop = true;
    mew4g_cond_signal(&client->event_cond);
    mew4g_mutex_unlock(&client->event_mutex);

    // The event thread needs event_mutex to observe event_stop, so release it
    // before joining. event_control_mutex keeps Start from creating a second
    // thread while this one is winding down.
    mew4g_thread_join(client->event_thread, nullptr);

    mew4g_mutex_lock(&client->event_mutex);
    client->event_thread_started = false;
    client->event_stop = false;
    mew4g_mutex_unlock(&client->event_mutex);
}

void stop_event_thread(AudioClient* client) {
    mew4g_mutex_lock(&client->event_control_mutex);
    stop_event_thread_locked(client);
    mew4g_mutex_unlock(&client->event_control_mutex);
}

void* event_thread_main(void* arg) {
    AudioClient* client = (AudioClient*)arg;
    // Sleep for the device period (10ms, capped to half the buffer duration so
    // the buffer never drains before waking the client).
    u64 period_ns = 10000000ull;
    if (client->guest_rate && client->buffer_frames) {
        u64 half_buf_ns = ((u64)client->buffer_frames * 500000000ull) / client->guest_rate;
        if (half_buf_ns < period_ns)
            period_ns = half_buf_ns;
    }
    if (period_ns < 1000000ull)
        period_ns = 1000000ull;

    mew4g_mutex_lock(&client->event_mutex);
    // Signal immediately on start so an event-driven renderer can fill the
    // initial buffer without waiting a full period.
    if (!client->event_stop) {
        u32 handle = client->event_handle;
        bool started = client->started;
        mew4g_mutex_unlock(&client->event_mutex);
        if (started && handle)
            SetEvent(handle);
        mew4g_mutex_lock(&client->event_mutex);
    }

    while (!client->event_stop) {
        // mew4g_cond_timedwait takes an absolute CLOCK_REALTIME deadline.
        // Computing it from CLOCK_MONOTONIC put it in the past on a machine
        // with a few days of uptime, so the wait returned immediately and this
        // thread spun at full speed signalling the event (100% CPU, audio
        // starved) instead of waking once per period.
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += (time_t)(period_ns / 1000000000ull);
        deadline.tv_nsec += (long)(period_ns % 1000000000ull);
        if (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_sec++;
            deadline.tv_nsec -= 1000000000L;
        }

        mew4g_cond_timedwait(&client->event_cond, &client->event_mutex, &deadline);
        if (client->event_stop)
            break;

        u32 handle = client->event_handle;
        bool started = client->started;
        mew4g_mutex_unlock(&client->event_mutex);
        if (started && handle)
            SetEvent(handle);
        mew4g_mutex_lock(&client->event_mutex);
    }
    mew4g_mutex_unlock(&client->event_mutex);
    return nullptr;
}

// Volume and mute have to reach the device. Storing the level alone made the
// in-game volume slider a silent no-op: GetMasterVolume returned exactly what
// had been set, so the game believed it worked, while the output gain was
// never touched.
void apply_volume(AudioClient* client) {
    if (!client || !client->out)
        return;
    audio_out_set_gain(client->out, client->muted ? 0.0f : client->master_volume);
}

void release_audio_client(AudioClient* client) {
    if (!client)
        return;
    stop_event_thread(client);
    mew4g_cond_destroy(&client->event_cond);
    mew4g_mutex_destroy(&client->event_mutex);
    mew4g_mutex_destroy(&client->event_control_mutex);
    if (client->out)
        audio_out_close(client->out);
    free(client->buffer);
    free(client);
}

u32 MEW4GAPI ac_AddRef(void* self) {
    return __atomic_add_fetch(&((AudioClient*)self)->refs, 1, __ATOMIC_RELAXED);
}

u32 MEW4GAPI ac_Release(void* self) {
    AudioClient* client = (AudioClient*)self;
    u32 refs = __atomic_sub_fetch(&client->refs, 1, __ATOMIC_ACQ_REL);
    if (refs == 0)
        release_audio_client(client);
    return refs;
}

AudioRenderClient* render_client_create(AudioClient* owner);
AudioClock* clock_create(AudioClient* owner);
SimpleAudioVolume* volume_create(AudioClient* owner);
AudioSessionControl* session_control_create(AudioClient* owner);

i32 MEW4GAPI ac_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    AudioClient* client = (AudioClient*)self;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IAudioClient_)) {
        *out = self;
        ac_AddRef(self);
        return S_OK_;
    }
    if (guid_eq(iid, &IID_IAudioRenderClient_) && client->initialized) {
        AudioRenderClient* render = render_client_create(client);
        if (!render) {
            *out = nullptr;
            return E_OUTOFMEMORY_;
        }
        *out = render;
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

i32 MEW4GAPI ac_Initialize(void* self, u32 share_mode, u32 stream_flags, i64 duration,
                         i64 periodicity, const WAVEFORMATEX_* format, const GUID* session_guid) {
    (void)periodicity;
    (void)session_guid;
    LOG_DEBUG("wasapi: Initialize share=%u flags=%x dur=%lld", share_mode, stream_flags,
              (long long)duration);
    AudioClient* client = (AudioClient*)self;
    if (client->initialized)
        return AUDCLNT_E_ALREADY_INITIALIZED_;
    if (share_mode != AUDCLNT_SHAREMODE_SHARED_)
        return AUDCLNT_E_UNSUPPORTED_FORMAT_;

    u16 sdl_format = 0;
    u32 channels = 0, rate = 0, frame_size = 0;
    if (!guest_format(format, &sdl_format, &channels, &rate, &frame_size)) {
        LOG_WARN("wasapi: unsupported guest format (tag=%04x ch=%u rate=%u bits=%u "
                 "align=%u cbSize=%u sub=%08x)",
                 format ? format->wFormatTag : 0, format ? format->nChannels : 0,
                 format ? format->nSamplesPerSec : 0, format ? format->wBitsPerSample : 0,
                 format ? format->nBlockAlign : 0, format ? format->cbSize : 0,
                 format && format->wFormatTag == WAVE_FORMAT_EXTENSIBLE_
                     ? ((const WAVEFORMATEXTENSIBLE_*)format)->SubFormat.Data1
                     : 0);
        return AUDCLNT_E_UNSUPPORTED_FORMAT_;
    }
    LOG_DEBUG("wasapi: using %u Hz, %u ch, sdl_format=%04x", rate, channels, sdl_format);

    // Clamp the duration before multiplication and rounding so even a guest's
    // largest REFERENCE_TIME cannot overflow or wrap to a tiny buffer.
    u32 requested_frames = 512;
    if (duration > 0) {
        i64 max_duration = (16384ll * 10000000ll + rate - 1) / rate;
        if (duration >= max_duration)
            requested_frames = 16384;
        else
            requested_frames = (u32)((duration * (i64)rate) / 10000000);
    }
    if (requested_frames < 128)
        requested_frames = 128;
    requested_frames = next_pow2(requested_frames);

    AudioOut* out = audio_out_open(sdl_format, channels, rate, requested_frames);
    if (!out) {
        LOG_WARN("wasapi: could not open SDL audio output");
        return AUDCLNT_E_DEVICE_INVALIDATED_;
    }

    client->out = out;
    client->guest_rate = rate;
    client->guest_frame_size = frame_size;
    client->silence_byte = sdl_format == AUDIO_OUT_U8 ? 0x80 : 0;
    client->buffer_frames = requested_frames;
    client->buffer_duration = duration > 0 ? duration : 1000000;
    client->event_handle = 0;
    client->buffer = (u8*)calloc(1, (usize)requested_frames * frame_size);
    if (!client->buffer) {
        audio_out_close(out);
        client->out = nullptr;
        return E_OUTOFMEMORY_;
    }

    client->initialized = true;
    client->event_mode = (stream_flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK_) != 0;
    LOG_DEBUG("wasapi: Initialize ok, buffer=%u frames", client->buffer_frames);
    return S_OK_;
}

i32 MEW4GAPI ac_GetBufferSize(void* self, u32* frames) {
    AudioClient* client = (AudioClient*)self;
    if (!client->initialized)
        return AUDCLNT_E_NOT_INITIALIZED_;
    if (!frames)
        return E_POINTER_;
    *frames = client->buffer_frames;
    return S_OK_;
}

i32 MEW4GAPI ac_GetStreamLatency(void* self, i64* latency) {
    AudioClient* client = (AudioClient*)self;
    if (!client->initialized)
        return AUDCLNT_E_NOT_INITIALIZED_;
    if (!latency)
        return E_POINTER_;
    *latency = client->buffer_duration;
    return S_OK_;
}

i32 MEW4GAPI ac_GetCurrentPadding(void* self, u32* frames) {
    AudioClient* client = (AudioClient*)self;
    if (!client->initialized)
        return AUDCLNT_E_NOT_INITIALIZED_;
    if (!frames)
        return E_POINTER_;
    // Windows guarantees the padding never exceeds the buffer. SDL's stream
    // queue is not bounded by the guest's buffer size, and a game computing
    // "buffer_frames - padding" from a larger padding wrapped to a huge frame
    // count and then failed every GetBuffer with AUDCLNT_E_BUFFER_TOO_LARGE.
    u32 queued = audio_out_queued_frames(client->out, client->guest_rate);
    *frames = queued > client->buffer_frames ? client->buffer_frames : queued;
    return S_OK_;
}

i32 MEW4GAPI ac_IsFormatSupported(void* self, u32 share_mode, const WAVEFORMATEX_* format,
                               WAVEFORMATEX_** closest) {
    (void)self;
    if (closest)
        *closest = nullptr;
    if (!format)
        return E_POINTER_;
    if (share_mode != AUDCLNT_SHAREMODE_SHARED_)
        return AUDCLNT_E_UNSUPPORTED_FORMAT_;
    u16 sdl_format = 0;
    u32 channels = 0, rate = 0, frame_size = 0;
    if (!guest_format(format, &sdl_format, &channels, &rate, &frame_size)) {
        if (closest) {
            *closest = make_mix_format();
            return *closest ? S_FALSE_ : E_OUTOFMEMORY_;
        }
        return AUDCLNT_E_UNSUPPORTED_FORMAT_;
    }
    return S_OK_;
}

i32 MEW4GAPI ac_GetMixFormat(void* self, WAVEFORMATEX_** format) {
    (void)self;
    if (!format)
        return E_POINTER_;
    *format = make_mix_format();
    return *format ? S_OK_ : E_OUTOFMEMORY_;
}

i32 MEW4GAPI ac_GetDevicePeriod(void* self, i64* default_period, i64* minimum_period) {
    (void)self;
    if (default_period)
        *default_period = 100000;
    if (minimum_period)
        *minimum_period = 30000;
    return S_OK_;
}

i32 MEW4GAPI ac_Start(void* self) {
    AudioClient* client = (AudioClient*)self;
    if (!client->initialized)
        return AUDCLNT_E_NOT_INITIALIZED_;
    mew4g_mutex_lock(&client->event_control_mutex);
    if (client->started) {
        mew4g_mutex_unlock(&client->event_control_mutex);
        return AUDCLNT_E_NOT_STOPPED_;
    }
    audio_out_pause(client->out, false);
    mew4g_mutex_lock(&client->event_mutex);
    client->started = true;
    mew4g_mutex_unlock(&client->event_mutex);
    ensure_event_thread_locked(client);
    mew4g_mutex_unlock(&client->event_control_mutex);
    return S_OK_;
}

i32 MEW4GAPI ac_Stop(void* self) {
    AudioClient* client = (AudioClient*)self;
    if (!client->initialized)
        return AUDCLNT_E_NOT_INITIALIZED_;
    mew4g_mutex_lock(&client->event_control_mutex);
    // Windows reports a stream that was already stopped with S_FALSE, so a
    // caller checking for "was running" sees the real state.
    i32 result = S_FALSE_;
    if (client->started) {
        audio_out_pause(client->out, true);
        mew4g_mutex_lock(&client->event_mutex);
        client->started = false;
        mew4g_mutex_unlock(&client->event_mutex);
        stop_event_thread_locked(client);
        result = S_OK_;
    }
    mew4g_mutex_unlock(&client->event_control_mutex);
    return result;
}

i32 MEW4GAPI ac_Reset(void* self) {
    AudioClient* client = (AudioClient*)self;
    if (!client->initialized)
        return AUDCLNT_E_NOT_INITIALIZED_;
    mew4g_mutex_lock(&client->event_control_mutex);
    if (client->started) {
        mew4g_mutex_unlock(&client->event_control_mutex);
        return AUDCLNT_E_NOT_STOPPED_;
    }
    audio_out_clear(client->out);
    client->acquired = false;
    client->acquired_frames = 0;
    // IAudioClient::Reset rewinds the stream, so IAudioClock::GetPosition has
    // to restart at zero. Leaving the submitted counter alone made the clock
    // keep running from the pre-reset position (and never wrap back).
    __atomic_store_n(&client->frames_submitted, 0ull, __ATOMIC_RELEASE);
    mew4g_mutex_unlock(&client->event_control_mutex);
    return S_OK_;
}

i32 MEW4GAPI ac_SetEventHandle(void* self, u32 event_handle) {
    AudioClient* client = (AudioClient*)self;
    if (!client->initialized)
        return AUDCLNT_E_NOT_INITIALIZED_;
    if (!event_handle || event_handle == kInvalidHandleValue)
        return E_INVALIDARG_;
    // SetEventHandle is only valid on a stream initialized with
    // AUDCLNT_STREAMFLAGS_EVENTCALLBACK; Windows rejects it otherwise.
    if (!client->event_mode)
        return AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED_;
    if (!handle_get(event_handle, HANDLE_EVENT))
        return E_INVALIDARG_;
    mew4g_mutex_lock(&client->event_control_mutex);
    mew4g_mutex_lock(&client->event_mutex);
    client->event_handle = event_handle;
    mew4g_mutex_unlock(&client->event_mutex);
    ensure_event_thread_locked(client);
    mew4g_mutex_unlock(&client->event_control_mutex);
    return S_OK_;
}

i32 MEW4GAPI ac_GetService(void* self, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    AudioClient* client = (AudioClient*)self;
    if (!client->initialized) {
        *out = nullptr;
        return AUDCLNT_E_NOT_INITIALIZED_;
    }
    if (guid_eq(iid, &IID_IAudioRenderClient_)) {
        AudioRenderClient* render = render_client_create(client);
        if (!render) {
            *out = nullptr;
            return E_OUTOFMEMORY_;
        }
        *out = render;
        return S_OK_;
    }
    if (guid_eq(iid, &IID_IAudioClock_)) {
        AudioClock* clock = clock_create(client);
        if (!clock) {
            *out = nullptr;
            return E_OUTOFMEMORY_;
        }
        *out = clock;
        return S_OK_;
    }
    if (guid_eq(iid, &IID_ISimpleAudioVolume_)) {
        SimpleAudioVolume* volume = volume_create(client);
        if (!volume) {
            *out = nullptr;
            return E_OUTOFMEMORY_;
        }
        *out = volume;
        return S_OK_;
    }
    if (guid_eq(iid, &IID_IAudioSessionControl_) ||
        guid_eq(iid, &IID_IAudioSessionControl2_)) {
        AudioSessionControl* session = session_control_create(client);
        if (!session) {
            *out = nullptr;
            return E_OUTOFMEMORY_;
        }
        *out = session;
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

const AudioClientVtbl g_audio_client_vtbl = {
    &ac_QueryInterface, &ac_AddRef, &ac_Release, &ac_Initialize,
    &ac_GetBufferSize, &ac_GetStreamLatency, &ac_GetCurrentPadding,
    &ac_IsFormatSupported, &ac_GetMixFormat, &ac_GetDevicePeriod,
    &ac_Start, &ac_Stop, &ac_Reset, &ac_SetEventHandle, &ac_GetService,
};

AudioClient* audio_client_create() {
    AudioClient* client = (AudioClient*)calloc(1, sizeof(AudioClient));
    if (!client)
        return nullptr;
    client->vtbl = &g_audio_client_vtbl;
    client->refs = 1;
    client->master_volume = 1.0f;
    mew4g_mutex_init(&client->event_control_mutex, 0);
    mew4g_mutex_init(&client->event_mutex, 0);
    mew4g_cond_init(&client->event_cond);
    return client;
}

u32 MEW4GAPI rc_AddRef(void* self) {
    AudioRenderClient* render = (AudioRenderClient*)self;
    return __atomic_add_fetch(&render->refs, 1, __ATOMIC_RELAXED);
}

u32 MEW4GAPI rc_Release(void* self) {
    AudioRenderClient* render = (AudioRenderClient*)self;
    u32 refs = __atomic_sub_fetch(&render->refs, 1, __ATOMIC_ACQ_REL);
    if (refs == 0) {
        AudioClient* owner = render->owner;
        free(render);
        ac_Release(owner);
    }
    return refs;
}

i32 MEW4GAPI rc_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    AudioRenderClient* render = (AudioRenderClient*)self;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IAudioRenderClient_)) {
        *out = self;
        rc_AddRef(self);
        return S_OK_;
    }
    return ac_QueryInterface(render->owner, iid, out);
}

i32 MEW4GAPI rc_GetBuffer(void* self, u32 frames, u8** data) {
    AudioRenderClient* render = (AudioRenderClient*)self;
    AudioClient* client = render->owner;
    if (!data)
        return E_POINTER_;
    *data = nullptr;
    mew4g_mutex_lock(&client->event_control_mutex);
    if (!client->initialized) {
        mew4g_mutex_unlock(&client->event_control_mutex);
        return AUDCLNT_E_NOT_INITIALIZED_;
    }
    if (client->acquired) {
        mew4g_mutex_unlock(&client->event_control_mutex);
        return AUDCLNT_E_OUT_OF_ORDER_;
    }
    u32 queued = audio_out_queued_frames(client->out, client->guest_rate);
    u32 padding = queued > client->buffer_frames ? client->buffer_frames : queued;
    u32 available = client->buffer_frames > padding ? client->buffer_frames - padding : 0;
    if (frames > available) {
        mew4g_mutex_unlock(&client->event_control_mutex);
        return AUDCLNT_E_BUFFER_TOO_LARGE_;
    }
    client->acquired = true;
    client->acquired_frames = frames;
    *data = client->buffer;
    mew4g_mutex_unlock(&client->event_control_mutex);
    return S_OK_;
}

i32 MEW4GAPI rc_ReleaseBuffer(void* self, u32 frames, u32 flags) {
    AudioRenderClient* render = (AudioRenderClient*)self;
    AudioClient* client = render->owner;
    mew4g_mutex_lock(&client->event_control_mutex);
    if (!client->initialized) {
        mew4g_mutex_unlock(&client->event_control_mutex);
        return AUDCLNT_E_NOT_INITIALIZED_;
    }
    if (!client->acquired) {
        mew4g_mutex_unlock(&client->event_control_mutex);
        return AUDCLNT_E_OUT_OF_ORDER_;
    }
    if (frames > client->acquired_frames) {
        mew4g_mutex_unlock(&client->event_control_mutex);
        return AUDCLNT_E_BUFFER_TOO_LARGE_;
    }
    client->acquired = false;
    client->acquired_frames = 0;
    if (frames == 0) {
        mew4g_mutex_unlock(&client->event_control_mutex);
        return S_OK_;
    }

    u32 bytes = frames * client->guest_frame_size;
    if (flags & AUDCLNT_BUFFERFLAGS_SILENT_)
        memset(client->buffer, client->silence_byte, bytes);

    bool ok = audio_out_queue(client->out, client->buffer, bytes);
    mew4g_mutex_unlock(&client->event_control_mutex);
    if (!ok)
        return E_FAIL_;
    // Only frames that actually reached the SDL stream count towards the
    // audio clock; otherwise GetPosition reported playback that never happened.
    __atomic_fetch_add(&client->frames_submitted, (u64)frames, __ATOMIC_RELEASE);
    return S_OK_;
}

const AudioRenderClientVtbl g_audio_render_client_vtbl = {
    &rc_QueryInterface, &rc_AddRef, &rc_Release, &rc_GetBuffer, &rc_ReleaseBuffer,
};

AudioRenderClient* render_client_create(AudioClient* owner) {
    AudioRenderClient* render = (AudioRenderClient*)calloc(1, sizeof(AudioRenderClient));
    if (!render)
        return nullptr;
    render->vtbl = &g_audio_render_client_vtbl;
    render->refs = 1;
    render->owner = owner;
    ac_AddRef(owner);
    return render;
}


struct AudioClockVtbl {
    i32(MEW4GAPI* QueryInterface)(void*, const GUID*, void**);
    u32(MEW4GAPI* AddRef)(void*);
    u32(MEW4GAPI* Release)(void*);
    i32(MEW4GAPI* GetFrequency)(void*, u64*);
    i32(MEW4GAPI* GetPosition)(void*, u64*, u64*);
    i32(MEW4GAPI* GetCharacteristics)(void*, u32*);
};

struct AudioClock2Vtbl {
    i32(MEW4GAPI* QueryInterface)(void*, const GUID*, void**);
    u32(MEW4GAPI* AddRef)(void*);
    u32(MEW4GAPI* Release)(void*);
    i32(MEW4GAPI* GetDevicePosition)(void*, u64*, u64*);
};

struct AudioClock {
    const AudioClockVtbl* vtbl;
    const AudioClock2Vtbl* clock2_vtbl;
    u32 refs;
    AudioClient* owner;
};

u32 MEW4GAPI clock_AddRef(void* self) {
    AudioClock* clock = (AudioClock*)self;
    return __atomic_add_fetch(&clock->refs, 1, __ATOMIC_RELAXED);
}

u32 MEW4GAPI clock_Release(void* self) {
    AudioClock* clock = (AudioClock*)self;
    u32 refs = __atomic_sub_fetch(&clock->refs, 1, __ATOMIC_ACQ_REL);
    if (refs == 0) {
        AudioClient* owner = clock->owner;
        free(clock);
        ac_Release(owner);
    }
    return refs;
}

i32 MEW4GAPI clock_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    AudioClock* clock = (AudioClock*)self;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IAudioClock_)) {
        *out = clock;
        clock_AddRef(clock);
        return S_OK_;
    }
    if (guid_eq(iid, &IID_IAudioClock2_)) {
        *out = &clock->clock2_vtbl;
        clock_AddRef(clock);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

i32 MEW4GAPI clock_GetFrequency(void* self, u64* frequency) {
    AudioClock* clock = (AudioClock*)self;
    if (!frequency)
        return E_POINTER_;
    *frequency = clock->owner->guest_rate;
    return S_OK_;
}

i32 MEW4GAPI clock_GetPosition(void* self, u64* position, u64* qpc_position) {
    AudioClock* clock = (AudioClock*)self;
    if (!position)
        return E_POINTER_;
    AudioClient* client = clock->owner;
    u32 queued = audio_out_queued_frames(client->out, client->guest_rate);
    u64 frames = __atomic_load_n(&client->frames_submitted, __ATOMIC_ACQUIRE);
    *position = frames > queued ? frames - queued : 0;
    if (qpc_position) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        *qpc_position = (u64)now.tv_sec * 10000000ull + (u64)now.tv_nsec / 100ull;
    }
    return S_OK_;
}

i32 MEW4GAPI clock_GetCharacteristics(void* self, u32* characteristics) {
    (void)self;
    if (!characteristics)
        return E_POINTER_;
    *characteristics = 0;
    return S_OK_;
}

AudioClock* clock_from_clock2(void* self) {
    return (AudioClock*)((u8*)self - offsetof(AudioClock, clock2_vtbl));
}

i32 MEW4GAPI clock2_QueryInterface(void* self, const GUID* iid, void** out) {
    return clock_QueryInterface(clock_from_clock2(self), iid, out);
}

u32 MEW4GAPI clock2_AddRef(void* self) {
    return clock_AddRef(clock_from_clock2(self));
}

u32 MEW4GAPI clock2_Release(void* self) {
    return clock_Release(clock_from_clock2(self));
}

i32 MEW4GAPI clock2_GetDevicePosition(void* self, u64* position, u64* qpc_position) {
    return clock_GetPosition(clock_from_clock2(self), position, qpc_position);
}

const AudioClockVtbl g_audio_clock_vtbl = {
    &clock_QueryInterface, &clock_AddRef, &clock_Release,
    &clock_GetFrequency, &clock_GetPosition, &clock_GetCharacteristics,
};

const AudioClock2Vtbl g_audio_clock2_vtbl = {
    &clock2_QueryInterface, &clock2_AddRef, &clock2_Release,
    &clock2_GetDevicePosition,
};

AudioClock* clock_create(AudioClient* owner) {
    AudioClock* clock = (AudioClock*)calloc(1, sizeof(AudioClock));
    if (!clock)
        return nullptr;
    clock->vtbl = &g_audio_clock_vtbl;
    clock->clock2_vtbl = &g_audio_clock2_vtbl;
    clock->refs = 1;
    clock->owner = owner;
    ac_AddRef(owner);
    return clock;
}


struct SimpleAudioVolumeVtbl {
    i32(MEW4GAPI* QueryInterface)(void*, const GUID*, void**);
    u32(MEW4GAPI* AddRef)(void*);
    u32(MEW4GAPI* Release)(void*);
    i32(MEW4GAPI* SetMasterVolume)(void*, float, const GUID*);
    i32(MEW4GAPI* GetMasterVolume)(void*, float*);
    i32(MEW4GAPI* SetMute)(void*, BOOL, const GUID*);
    i32(MEW4GAPI* GetMute)(void*, BOOL*);
};

struct SimpleAudioVolume {
    const SimpleAudioVolumeVtbl* vtbl;
    u32 refs;
    AudioClient* owner;
};

u32 MEW4GAPI volume_AddRef(void* self) {
    SimpleAudioVolume* volume = (SimpleAudioVolume*)self;
    return __atomic_add_fetch(&volume->refs, 1, __ATOMIC_RELAXED);
}

u32 MEW4GAPI volume_Release(void* self) {
    SimpleAudioVolume* volume = (SimpleAudioVolume*)self;
    u32 refs = __atomic_sub_fetch(&volume->refs, 1, __ATOMIC_ACQ_REL);
    if (refs == 0) {
        AudioClient* owner = volume->owner;
        free(volume);
        ac_Release(owner);
    }
    return refs;
}

i32 MEW4GAPI volume_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_ISimpleAudioVolume_)) {
        *out = self;
        volume_AddRef(self);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

i32 MEW4GAPI volume_SetMasterVolume(void* self, float level, const GUID* event_context) {
    (void)event_context;
    SimpleAudioVolume* volume = (SimpleAudioVolume*)self;
    if (level < 0.0f)
        level = 0.0f;
    if (level > 1.0f)
        level = 1.0f;
    volume->owner->master_volume = level;
    apply_volume(volume->owner);
    return S_OK_;
}

i32 MEW4GAPI volume_GetMasterVolume(void* self, float* level) {
    SimpleAudioVolume* volume = (SimpleAudioVolume*)self;
    if (!level)
        return E_POINTER_;
    *level = volume->owner->master_volume;
    return S_OK_;
}

i32 MEW4GAPI volume_SetMute(void* self, BOOL mute, const GUID* event_context) {
    (void)event_context;
    SimpleAudioVolume* volume = (SimpleAudioVolume*)self;
    volume->owner->muted = mute != 0;
    apply_volume(volume->owner);
    return S_OK_;
}

i32 MEW4GAPI volume_GetMute(void* self, BOOL* mute) {
    SimpleAudioVolume* volume = (SimpleAudioVolume*)self;
    if (!mute)
        return E_POINTER_;
    *mute = volume->owner->muted ? TRUE_ : FALSE_;
    return S_OK_;
}

const SimpleAudioVolumeVtbl g_simple_audio_volume_vtbl = {
    &volume_QueryInterface, &volume_AddRef, &volume_Release,
    &volume_SetMasterVolume, &volume_GetMasterVolume,
    &volume_SetMute, &volume_GetMute,
};

SimpleAudioVolume* volume_create(AudioClient* owner) {
    SimpleAudioVolume* volume = (SimpleAudioVolume*)calloc(1, sizeof(SimpleAudioVolume));
    if (!volume)
        return nullptr;
    volume->vtbl = &g_simple_audio_volume_vtbl;
    volume->refs = 1;
    volume->owner = owner;
    ac_AddRef(owner);
    return volume;
}


struct AudioSessionControlVtbl {
    i32(MEW4GAPI* QueryInterface)(void*, const GUID*, void**);
    u32(MEW4GAPI* AddRef)(void*);
    u32(MEW4GAPI* Release)(void*);
    i32(MEW4GAPI* GetState)(void*, u32*);
    i32(MEW4GAPI* GetDisplayName)(void*, u16**);
    i32(MEW4GAPI* SetDisplayName)(void*, const u16*, const GUID*);
    i32(MEW4GAPI* GetIconPath)(void*, u16**);
    i32(MEW4GAPI* SetIconPath)(void*, const u16*, const GUID*);
    i32(MEW4GAPI* GetGroupingParam)(void*, GUID*);
    i32(MEW4GAPI* SetGroupingParam)(void*, const GUID*, const GUID*);
    i32(MEW4GAPI* RegisterAudioSessionNotification)(void*, void*);
    i32(MEW4GAPI* UnregisterAudioSessionNotification)(void*, void*);
    i32(MEW4GAPI* GetSessionIdentifier)(void*, u16**);
    i32(MEW4GAPI* GetSessionInstanceIdentifier)(void*, u16**);
    i32(MEW4GAPI* GetProcessId)(void*, u32*);
    i32(MEW4GAPI* IsSystemSoundsSession)(void*);
    i32(MEW4GAPI* SetDuckingPreference)(void*, BOOL);
};

struct AudioSessionControl {
    const AudioSessionControlVtbl* vtbl;
    u32 refs;
    AudioClient* owner;
};

u32 MEW4GAPI session_AddRef(void* self) {
    AudioSessionControl* session = (AudioSessionControl*)self;
    return __atomic_add_fetch(&session->refs, 1, __ATOMIC_RELAXED);
}

u32 MEW4GAPI session_Release(void* self) {
    AudioSessionControl* session = (AudioSessionControl*)self;
    u32 refs = __atomic_sub_fetch(&session->refs, 1, __ATOMIC_ACQ_REL);
    if (refs == 0) {
        AudioClient* owner = session->owner;
        free(session);
        ac_Release(owner);
    }
    return refs;
}

i32 MEW4GAPI session_QueryInterface(void* self, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IAudioSessionControl_) ||
        guid_eq(iid, &IID_IAudioSessionControl2_)) {
        *out = self;
        session_AddRef(self);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

i32 MEW4GAPI session_GetState(void* self, u32* state) {
    (void)self;
    if (!state)
        return E_POINTER_;
    *state = 1; // AudioSessionStateActive
    return S_OK_;
}

i32 alloc_empty_wstr(u16** out) {
    if (!out)
        return E_POINTER_;
    u16* s = (u16*)calloc(1, sizeof(u16));
    if (!s) {
        *out = nullptr;
        return E_OUTOFMEMORY_;
    }
    *out = s;
    return S_OK_;
}

i32 MEW4GAPI session_GetDisplayName(void* self, u16** name) {
    (void)self;
    return alloc_empty_wstr(name);
}

i32 MEW4GAPI session_SetDisplayName(void* self, const u16* name, const GUID* event_context) {
    (void)self; (void)name; (void)event_context;
    return S_OK_;
}

i32 MEW4GAPI session_GetIconPath(void* self, u16** path) {
    (void)self;
    return alloc_empty_wstr(path);
}

i32 MEW4GAPI session_SetIconPath(void* self, const u16* path, const GUID* event_context) {
    (void)self; (void)path; (void)event_context;
    return S_OK_;
}

i32 MEW4GAPI session_GetGroupingParam(void* self, GUID* grouping) {
    (void)self;
    if (!grouping)
        return E_POINTER_;
    memset(grouping, 0, sizeof(*grouping));
    return S_OK_;
}

i32 MEW4GAPI session_SetGroupingParam(void* self, const GUID* grouping,
                                    const GUID* event_context) {
    (void)self; (void)grouping; (void)event_context;
    return S_OK_;
}

i32 MEW4GAPI session_RegisterAudioSessionNotification(void* self, void* notifications) {
    (void)self; (void)notifications;
    return S_OK_;
}

i32 MEW4GAPI session_UnregisterAudioSessionNotification(void* self, void* notifications) {
    (void)self; (void)notifications;
    return S_OK_;
}

i32 MEW4GAPI session_GetSessionIdentifier(void* self, u16** identifier) {
    (void)self;
    return alloc_empty_wstr(identifier);
}

i32 MEW4GAPI session_GetSessionInstanceIdentifier(void* self, u16** identifier) {
    (void)self;
    return alloc_empty_wstr(identifier);
}

i32 MEW4GAPI session_GetProcessId(void* self, u32* process_id) {
    (void)self;
    if (!process_id)
        return E_POINTER_;
    *process_id = 0;
    return S_OK_;
}

i32 MEW4GAPI session_IsSystemSoundsSession(void* self) {
    (void)self;
    return S_FALSE_;
}

i32 MEW4GAPI session_SetDuckingPreference(void* self, BOOL enable) {
    (void)self; (void)enable;
    return S_OK_;
}

const AudioSessionControlVtbl g_audio_session_control_vtbl = {
    &session_QueryInterface, &session_AddRef, &session_Release,
    &session_GetState, &session_GetDisplayName, &session_SetDisplayName,
    &session_GetIconPath, &session_SetIconPath, &session_GetGroupingParam,
    &session_SetGroupingParam, &session_RegisterAudioSessionNotification,
    &session_UnregisterAudioSessionNotification, &session_GetSessionIdentifier,
    &session_GetSessionInstanceIdentifier, &session_GetProcessId,
    &session_IsSystemSoundsSession, &session_SetDuckingPreference,
};

AudioSessionControl* session_control_create(AudioClient* owner) {
    AudioSessionControl* session = (AudioSessionControl*)calloc(1, sizeof(AudioSessionControl));
    if (!session)
        return nullptr;
    session->vtbl = &g_audio_session_control_vtbl;
    session->refs = 1;
    session->owner = owner;
    ac_AddRef(owner);
    return session;
}

} // namespace

bool wasapi_is_audio_client_iid(const GUID* iid) {
    return guid_eq(iid, &IID_IAudioClient_);
}

i32 wasapi_create_audio_client(const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    *out = nullptr;
    if (iid && !guid_eq(iid, &IID_IUnknown_) && !guid_eq(iid, &IID_IAudioClient_))
        return E_NOINTERFACE_;
    AudioClient* client = audio_client_create();
    if (!client)
        return E_OUTOFMEMORY_;
    *out = client;
    return S_OK_;
}
