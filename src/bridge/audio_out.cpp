#include "bridge/audio_out.h"
#include "bridge/ui_bridge.h"
#include "core/fp_state.h"
#include "core/log.h"
#include "core/sdl_thread.h"
#include "core/sync.h"

#include <SDL3/SDL.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static mew4g_mutex_t g_audio_init_lock = MEW4G_MUTEX_INITIALIZER;
static bool g_audio_inited = false;
static bool g_silent_logged = false;

static u64 audio_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec;
}

static u64 audio_now_us(void) {
    return audio_now_ns() / 1000ull;
}

static void audio_sleep_until_ns(u64 deadline_ns) {
    struct timespec ts;
    ts.tv_sec = (time_t)(deadline_ns / 1000000000ull);
    ts.tv_nsec = (long)(deadline_ns % 1000000000ull);
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {}
}

static void* audio_run_main(void* (*fn)(void*), void* arg) {
    if (ui_bridge_is_main_thread())
        return fn(arg);
    return ui_bridge_call(fn, arg);
}

static void* init_audio_main(void* p) {
    ui_bridge_assert_main_thread("ensure_sdl_audio_init");
    HostCallFp fp;
    bool* ok = (bool*)p;
    *ok = SDL_WasInit(SDL_INIT_AUDIO) != 0;
    if (!*ok) {
        *ok = SDL_InitSubSystem(SDL_INIT_AUDIO);
        if (!*ok)
            LOG_WARN("audio: SDL_InitSubSystem(AUDIO) failed: %s", SDL_GetError());
    }
    return nullptr;
}

static bool ensure_sdl_audio_init(void) {
    if (__atomic_load_n(&g_audio_inited, __ATOMIC_ACQUIRE))
        return true;
    mew4g_mutex_lock(&g_audio_init_lock);
    if (__atomic_load_n(&g_audio_inited, __ATOMIC_RELAXED)) {
        mew4g_mutex_unlock(&g_audio_init_lock);
        return true;
    }
    bool ok = false;
    audio_run_main(init_audio_main, &ok);
    if (ok)
        __atomic_store_n(&g_audio_inited, true, __ATOMIC_RELEASE);
    mew4g_mutex_unlock(&g_audio_init_lock);
    return ok;
}

struct AudioOut {
    SDL_AudioStream* stream;
    SDL_AudioSpec source_spec;
    u32 source_frame_size;

    // Silent fallback used when no physical default playback device exists.
    bool silent;
    mew4g_mutex_t silent_lock;
    u64 silent_queued_bytes;
    u64 silent_last_us;
    bool silent_paused;
};

struct AudioOutStream {
    SDL_AudioStream* stream;
    SDL_AudioSpec source_spec;
    u32 source_frame_size;
    AudioOutFillCallback fill;
    void* user;
    u8* buffer;
    u32 buffer_size;
    u32 update_size;
    u32 device_update_size;

    // Dedicated host pull/mix thread. Lifecycle operations (open/close/pause)
    // run on the SDL main thread; steady-state mixing and stream feeding run
    // directly on this host thread using SDL3's thread-safe AudioStream API
    // paced by CLOCK_MONOTONIC so main-thread stalls cannot cause underruns.
    bool silent;
    mew4g_mutex_t lock;
    mew4g_cond_t cond;
    Mew4gThread* thread;
    bool running;
    bool device_active;
    bool stop;
};

static void silent_drain_locked(AudioOut* out) {
    u64 now = audio_now_us();
    if (out->silent_paused || !out->silent_queued_bytes || !out->source_frame_size ||
        out->source_spec.freq <= 0) {
        out->silent_last_us = now;
        return;
    }
    if (now <= out->silent_last_us)
        return;
    u64 elapsed = now - out->silent_last_us;
    u64 bps = (u64)(u32)out->source_spec.freq * (u64)out->source_frame_size;
    u64 drained = (elapsed * bps) / 1000000ull;
    if (!drained)
        return;
    if (drained >= out->silent_queued_bytes) {
        out->silent_queued_bytes = 0;
        out->silent_last_us = now;
    } else {
        out->silent_queued_bytes -= drained;
        out->silent_last_us += (drained * 1000000ull) / bps;
    }
}

struct QueuedMainArgs {
    SDL_AudioStream* stream;
    int queued;
};

static void* get_queued_main(void* p) {
    ui_bridge_assert_main_thread("audio_out_queued_frames");
    HostCallFp fp;
    QueuedMainArgs* a = (QueuedMainArgs*)p;
    a->queued = SDL_GetAudioStreamQueued(a->stream);
    return nullptr;
}

struct PutDataMainArgs {
    SDL_AudioStream* stream;
    const void* data;
    int bytes;
    bool ok;
};

static void* put_data_main(void* p) {
    ui_bridge_assert_main_thread("audio_out_queue");
    HostCallFp fp;
    PutDataMainArgs* a = (PutDataMainArgs*)p;
    a->ok = SDL_PutAudioStreamData(a->stream, a->data, a->bytes);
    return nullptr;
}

struct PauseMainArgs {
    SDL_AudioStream* stream;
    bool pause;
};

static void* pause_stream_main(void* p) {
    ui_bridge_assert_main_thread("audio_out_pause");
    HostCallFp fp;
    PauseMainArgs* a = (PauseMainArgs*)p;
    if (a->pause)
        SDL_PauseAudioStreamDevice(a->stream);
    else
        SDL_ResumeAudioStreamDevice(a->stream);
    return nullptr;
}

static void* resume_stream_if_running_main(void* p) {
    ui_bridge_assert_main_thread("audio_out_resume_stream");
    HostCallFp fp;
    AudioOutStream* out = (AudioOutStream*)p;
    mew4g_mutex_lock(&out->lock);
    bool should_resume = out->running && !out->stop;
    if (should_resume)
        out->device_active = true;
    mew4g_mutex_unlock(&out->lock);
    if (should_resume && out->stream)
        SDL_ResumeAudioStreamDevice(out->stream);
    return nullptr;
}

static int stream_queued_direct(SDL_AudioStream* stream) {
    HostCallFp fp;
    return SDL_GetAudioStreamQueued(stream);
}

static bool stream_put_direct(SDL_AudioStream* stream, const void* data, int bytes) {
    HostCallFp fp;
    return SDL_PutAudioStreamData(stream, data, bytes);
}

static void* audio_stream_thread(void* arg) {
    AudioOutStream* out = (AudioOutStream*)arg;
    u32 rate = out->source_spec.freq > 0 ? (u32)out->source_spec.freq : 48000u;
    u32 period_frames = out->update_size ? out->update_size : 480u;
    u32 period_bytes = period_frames * out->source_frame_size;
    u32 target_frames = period_frames * 5u;
    u32 dev_target_frames = out->device_update_size ? out->device_update_size * 3u : 0u;
    if (dev_target_frames > target_frames)
        target_frames = dev_target_frames;
    u32 target_bytes = target_frames * out->source_frame_size;
    u64 period_ns = ((u64)period_frames * 1000000000ull) / (u64)rate;
    if (period_ns < 2000000ull)
        period_ns = 2000000ull;

    u64 next_tick_ns = 0;

    for (;;) {
        mew4g_mutex_lock(&out->lock);
        while (!out->running && !out->stop) {
            next_tick_ns = 0;
            mew4g_cond_wait(&out->cond, &out->lock);
        }
        bool stop = out->stop;
        bool need_prefill = !out->device_active;
        mew4g_mutex_unlock(&out->lock);
        if (stop)
            break;

        if (out->silent) {
            if (!next_tick_ns)
                next_tick_ns = audio_now_ns();
            if (out->fill && out->buffer && period_bytes)
                out->fill(out->user, out->buffer, period_bytes);
            next_tick_ns += period_ns;
            u64 now = audio_now_ns();
            if (now > next_tick_ns + period_ns * 4u)
                next_tick_ns = now + period_ns;
            audio_sleep_until_ns(next_tick_ns);
            continue;
        }

        if (!out->stream || !out->fill || !out->buffer || !period_bytes) {
            audio_sleep_until_ns(audio_now_ns() + period_ns);
            continue;
        }

        // Prefill the SDL AudioStream before resuming the playback device so
        // playback never starts with an immediate underrun/pop.
        if (need_prefill) {
            int queued = stream_queued_direct(out->stream);
            while (queued >= 0 && (u32)queued < target_bytes) {
                mew4g_mutex_lock(&out->lock);
                bool keep_going = out->running && !out->stop;
                mew4g_mutex_unlock(&out->lock);
                if (!keep_going)
                    break;
                out->fill(out->user, out->buffer, period_bytes);
                if (!stream_put_direct(out->stream, out->buffer, (int)period_bytes))
                    break;
                queued += (int)period_bytes;
            }
            audio_run_main(resume_stream_if_running_main, out);
            next_tick_ns = audio_now_ns() + period_ns;
            audio_sleep_until_ns(next_tick_ns);
            continue;
        }

        int queued = stream_queued_direct(out->stream);
        if (queued >= 0) {
            if (queued == 0) {
                // Hard underrun (e.g. host suspend/resume): refill cleanly.
                while ((u32)queued < target_bytes) {
                    mew4g_mutex_lock(&out->lock);
                    bool keep_going = out->running && !out->stop;
                    mew4g_mutex_unlock(&out->lock);
                    if (!keep_going)
                        break;
                    out->fill(out->user, out->buffer, period_bytes);
                    if (!stream_put_direct(out->stream, out->buffer, (int)period_bytes))
                        break;
                    queued += (int)period_bytes;
                }
                next_tick_ns = audio_now_ns() + period_ns;
            } else if ((u32)queued < target_bytes + period_bytes) {
                // Steady state: strictly 1 mixer period per tick so OpenAL /
                // DSOAL / FAudio play cursors advance smoothly at real-time.
                out->fill(out->user, out->buffer, period_bytes);
                if (stream_put_direct(out->stream, out->buffer, (int)period_bytes))
                    queued += (int)period_bytes;
                // Gentle PLL against the audio hardware clock: trim sleep to
                // 75% when below target so we stay centered without bursting.
                u64 step = ((u32)queued + period_bytes < target_bytes)
                               ? ((period_ns * 3u) / 4u)
                               : period_ns;
                next_tick_ns += step;
            } else {
                // Slightly ahead of hardware clock: skip one mix tick.
                next_tick_ns += period_ns;
            }
        } else {
            next_tick_ns += period_ns;
        }

        u64 now = audio_now_ns();
        if (!next_tick_ns || now > next_tick_ns + period_ns * 4u)
            next_tick_ns = now + period_ns;
        if (next_tick_ns > now)
            audio_sleep_until_ns(next_tick_ns);
    }
    return nullptr;
}

static SDL_AudioFormat to_sdl_format(uint16_t format) {
    switch (format) {
    case AUDIO_OUT_U8: return SDL_AUDIO_U8;
    case AUDIO_OUT_S8: return SDL_AUDIO_S8;
    case AUDIO_OUT_S16LSB: return SDL_AUDIO_S16LE;
    case AUDIO_OUT_S32LSB: return SDL_AUDIO_S32LE;
    case AUDIO_OUT_F32LSB: return SDL_AUDIO_F32LE;
    default: return SDL_AUDIO_UNKNOWN;
    }
}

struct OpenStreamMainArgs {
    const SDL_AudioSpec* spec;
    SDL_AudioStreamCallback callback;
    void* userdata;
    SDL_AudioStream* stream;
};

static void* open_audio_stream_main(void* p) {
    ui_bridge_assert_main_thread("open_default_audio_stream");
    HostCallFp fp;
    OpenStreamMainArgs* a = (OpenStreamMainArgs*)p;
    a->stream = SDL_OpenAudioDeviceStream(
        SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, a->spec, a->callback, a->userdata);
    if (!a->stream && !g_silent_logged) {
        g_silent_logged = true;
        LOG_INFO("audio: no physical default playback device (%s); using silent stereo device",
                 SDL_GetError());
    }
    return nullptr;
}

// Open the default playback device once, falling back to the silent bridge
// device if no physical device is available.
static SDL_AudioStream* open_default_audio_stream(const SDL_AudioSpec* spec,
                                                  SDL_AudioStreamCallback callback,
                                                  void* userdata) {
    if (!ensure_sdl_audio_init())
        return nullptr;
    OpenStreamMainArgs args = {spec, callback, userdata, nullptr};
    audio_run_main(open_audio_stream_main, &args);
    return args.stream;
}

static void* destroy_stream_main(void* p) {
    ui_bridge_assert_main_thread("audio_out_close");
    HostCallFp fp;
    SDL_DestroyAudioStream((SDL_AudioStream*)p);
    return nullptr;
}

static void* clear_stream_main(void* p) {
    ui_bridge_assert_main_thread("audio_out_clear");
    HostCallFp fp;
    SDL_ClearAudioStream((SDL_AudioStream*)p);
    return nullptr;
}

struct FlushMainArgs {
    SDL_AudioStream* stream;
    bool ok;
};

static void* flush_stream_main(void* p) {
    ui_bridge_assert_main_thread("audio_out_flush");
    HostCallFp fp;
    FlushMainArgs* a = (FlushMainArgs*)p;
    a->ok = SDL_FlushAudioStream(a->stream);
    return nullptr;
}

struct GainMainArgs {
    SDL_AudioStream* stream;
    float gain;
};

static void* set_gain_main(void* p) {
    ui_bridge_assert_main_thread("audio_out_set_gain");
    HostCallFp fp;
    GainMainArgs* a = (GainMainArgs*)p;
    SDL_SetAudioStreamGain(a->stream, a->gain);
    return nullptr;
}

static void* default_rate_main(void* p) {
    ui_bridge_assert_main_thread("audio_out_default_format");
    HostCallFp fp;
    uint32_t* out_rate = (uint32_t*)p;
    if (SDL_WasInit(SDL_INIT_AUDIO)) {
        SDL_AudioSpec spec = {};
        if (SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr) &&
            spec.freq > 0)
            *out_rate = (uint32_t)spec.freq;
    }
    return nullptr;
}

struct StreamFormatMainArgs {
    SDL_AudioStream* stream;
    SDL_AudioSpec have;
    bool ok;
};

static void* stream_format_main(void* p) {
    ui_bridge_assert_main_thread("audio_out_stream_format");
    HostCallFp fp;
    StreamFormatMainArgs* a = (StreamFormatMainArgs*)p;
    a->ok = SDL_GetAudioStreamFormat(a->stream, &a->have, nullptr);
    return nullptr;
}

struct StreamUpdateMainArgs {
    SDL_AudioStream* stream;
    SDL_AudioSpec have;
    int update;
    bool ok;
};

static void* stream_update_main(void* p) {
    ui_bridge_assert_main_thread("audio_out_stream_update_size");
    HostCallFp fp;
    StreamUpdateMainArgs* a = (StreamUpdateMainArgs*)p;
    a->ok = SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(a->stream), &a->have, &a->update);
    return nullptr;
}

AudioOut* audio_out_open(uint16_t format, uint32_t channels, uint32_t rate, uint32_t frames) {
    (void)frames;
    SDL_AudioFormat sdl_format = to_sdl_format(format);
    if (sdl_format == SDL_AUDIO_UNKNOWN || !channels ||
        channels > (u32)INT_MAX / SDL_AUDIO_BYTESIZE(sdl_format) || !rate || rate > INT_MAX)
        return nullptr;

    SDL_AudioSpec spec = {};
    spec.format = sdl_format;
    spec.channels = (int)channels;
    spec.freq = (int)rate;

    AudioOut* out = (AudioOut*)calloc(1, sizeof(AudioOut));
    if (!out)
        return nullptr;
    out->source_spec = spec;
    out->source_frame_size = SDL_AUDIO_FRAMESIZE(spec);

    SDL_AudioStream* stream = open_default_audio_stream(&spec, nullptr, nullptr);
    if (stream) {
        out->stream = stream;
    } else {
        out->silent = true;
        mew4g_mutex_init(&out->silent_lock, 0);
        out->silent_paused = true;
        out->silent_last_us = audio_now_us();
    }
    return out;
}

void audio_out_close(AudioOut* out) {
    if (!out)
        return;
    if (out->stream)
        audio_run_main(destroy_stream_main, out->stream);
    if (out->silent)
        mew4g_mutex_destroy(&out->silent_lock);
    free(out);
}

uint32_t audio_out_queued_frames(AudioOut* out, uint32_t source_rate) {
    if (!out || !out->source_frame_size)
        return 0;
    if (out->silent) {
        mew4g_mutex_lock(&out->silent_lock);
        silent_drain_locked(out);
        u64 queued = out->silent_queued_bytes;
        mew4g_mutex_unlock(&out->silent_lock);
        u64 frames = queued / out->source_frame_size;
        uint32_t src_rate = out->source_spec.freq > 0 ? (uint32_t)out->source_spec.freq : 0;
        if (source_rate && src_rate && source_rate != src_rate)
            frames = (frames * source_rate) / src_rate;
        return frames > UINT32_MAX ? UINT32_MAX : (uint32_t)frames;
    }
    if (!out->stream)
        return 0;
    QueuedMainArgs args = {out->stream, 0};
    audio_run_main(get_queued_main, &args);
    int queued = args.queued;
    if (queued <= 0)
        return 0;
    uint32_t frames = (uint32_t)queued / out->source_frame_size;
    // SDL queues source bytes; when the device runs at a different rate the
    // guest-visible padding/position must be in the guest (source) domain.
    // Scale only when the caller reports a rate mismatch.
    uint32_t src_rate = out->source_spec.freq > 0 ? (uint32_t)out->source_spec.freq : 0;
    if (source_rate && src_rate && source_rate != src_rate)
        frames = (uint32_t)(((uint64_t)frames * source_rate) / src_rate);
    return frames;
}

void audio_out_pause(AudioOut* out, bool pause) {
    if (!out)
        return;
    if (out->silent) {
        mew4g_mutex_lock(&out->silent_lock);
        silent_drain_locked(out);
        out->silent_paused = pause;
        out->silent_last_us = audio_now_us();
        mew4g_mutex_unlock(&out->silent_lock);
        return;
    }
    if (!out->stream)
        return;
    PauseMainArgs args = {out->stream, pause};
    audio_run_main(pause_stream_main, &args);
}

void audio_out_clear(AudioOut* out) {
    if (!out)
        return;
    if (out->silent) {
        mew4g_mutex_lock(&out->silent_lock);
        out->silent_queued_bytes = 0;
        out->silent_last_us = audio_now_us();
        mew4g_mutex_unlock(&out->silent_lock);
        return;
    }
    if (out->stream)
        audio_run_main(clear_stream_main, out->stream);
}

bool audio_out_queue(AudioOut* out, const void* data, uint32_t bytes) {
    if (!out || !data || !bytes || bytes > INT_MAX)
        return false;
    if (out->silent) {
        mew4g_mutex_lock(&out->silent_lock);
        silent_drain_locked(out);
        out->silent_queued_bytes += bytes;
        mew4g_mutex_unlock(&out->silent_lock);
        return true;
    }
    if (!out->stream)
        return false;
    PutDataMainArgs args = {out->stream, data, (int)bytes, false};
    audio_run_main(put_data_main, &args);
    return args.ok;
}

bool audio_out_flush(AudioOut* out) {
    if (!out)
        return false;
    if (out->silent)
        return true;
    if (!out->stream)
        return false;
    FlushMainArgs args = {out->stream, false};
    audio_run_main(flush_stream_main, &args);
    return args.ok;
}

void audio_out_set_gain(AudioOut* out, float gain) {
    if (!out || out->silent || !out->stream)
        return;
    if (gain < 0.0f)
        gain = 0.0f;
    if (gain > 1.0f)
        gain = 1.0f;
    GainMainArgs args = {out->stream, gain};
    audio_run_main(set_gain_main, &args);
}

void audio_out_init(void) {
    ensure_sdl_audio_init();
}

const char* audio_out_driver_name(void) {
    // Single generic output: never expose the host SDL backend name.
    return "audiobackend";
}

uint32_t audio_out_device_count(void) {
    // Always expose a single stereo playback device (backed by the silent
    // device if no physical default playback device is available).
    return 1u;
}

const char* audio_out_device_name(void) {
    return "audiobackend";
}

bool audio_out_default_format(uint16_t* format, uint32_t* channels, uint32_t* rate) {
    audio_out_init();
    uint32_t out_rate = 48000;
    audio_run_main(default_rate_main, &out_rate);
    // Always expose a single stereo playback device.
    if (format) *format = AUDIO_OUT_F32LSB;
    if (channels) *channels = 2;
    if (rate) *rate = out_rate;
    return true;
}

AudioOutStream* audio_out_open_stream(uint16_t format, uint32_t channels, uint32_t rate,
                                      AudioOutFillCallback fill, void* user) {
    SDL_AudioFormat sdl_format = to_sdl_format(format);
    if (sdl_format == SDL_AUDIO_UNKNOWN || !channels ||
        channels > (u32)INT_MAX / SDL_AUDIO_BYTESIZE(sdl_format) || !rate || rate > INT_MAX ||
        !fill)
        return nullptr;

    SDL_AudioSpec spec = {};
    spec.format = sdl_format;
    spec.channels = (int)channels;
    spec.freq = (int)rate;

    AudioOutStream* out = (AudioOutStream*)calloc(1, sizeof(AudioOutStream));
    if (!out)
        return nullptr;
    out->fill = fill;
    out->user = user;
    out->source_spec = spec;
    out->source_frame_size = SDL_AUDIO_FRAMESIZE(spec);

    SDL_AudioStream* stream = open_default_audio_stream(&spec, nullptr, nullptr);
    if (stream) {
        out->stream = stream;
        out->device_update_size = audio_out_stream_update_size(out);
    } else {
        // No physical default device: expose a silent pull stream so mixers
        // (FAudio/OpenAL) keep advancing clocks and callbacks without playback.
        out->silent = true;
    }
    // Keep the mixer quantum at ~10 ms (480 frames at 48 kHz), matching
    // Windows DirectSound's 10 ms mix period.
    u32 target_mix = (rate + 99u) / 100u;
    if (out->device_update_size && out->device_update_size < target_mix)
        out->update_size = out->device_update_size;
    else
        out->update_size = target_mix;
    if (out->update_size < 128u)
        out->update_size = 128u;
    out->buffer_size = out->update_size * out->source_frame_size;
    LOG_DEBUG("audio: stream rate=%u ch=%u mix_period=%u dev_period=%u",
              rate, channels, out->update_size, out->device_update_size);
    out->buffer = (u8*)calloc(1, out->buffer_size);
    if (!out->buffer) {
        if (out->stream)
            audio_run_main(destroy_stream_main, out->stream);
        free(out);
        return nullptr;
    }
    mew4g_mutex_init(&out->lock, 0);
    mew4g_cond_init(&out->cond);
    return out;
}

void audio_out_close_stream(AudioOutStream* out) {
    if (!out)
        return;
    mew4g_mutex_lock(&out->lock);
    out->stop = true;
    out->running = false;
    mew4g_cond_signal(&out->cond);
    mew4g_mutex_unlock(&out->lock);
    if (out->thread) {
        mew4g_thread_join(out->thread, nullptr);
        out->thread = nullptr;
    }
    mew4g_cond_destroy(&out->cond);
    mew4g_mutex_destroy(&out->lock);
    if (out->stream)
        audio_run_main(destroy_stream_main, out->stream);
    free(out->buffer);
    free(out);
}

void audio_out_start_stream(AudioOutStream* out) {
    if (!out)
        return;
    mew4g_mutex_lock(&out->lock);
    out->running = true;
    // audio_stream_thread prefills target_bytes and resumes the SDL device
    // once the initial buffer is queued, avoiding a startup underrun.
    if (!out->thread && !out->stop)
        out->thread = mew4g_thread_create("mew4g-audio-mix",
                                          audio_stream_thread, out, 0, 0);
    mew4g_cond_signal(&out->cond);
    mew4g_mutex_unlock(&out->lock);
}

void audio_out_stop_stream(AudioOutStream* out) {
    if (!out)
        return;
    mew4g_mutex_lock(&out->lock);
    out->running = false;
    out->device_active = false;
    mew4g_cond_signal(&out->cond);
    mew4g_mutex_unlock(&out->lock);
    if (out->stream) {
        PauseMainArgs args = {out->stream, true};
        audio_run_main(pause_stream_main, &args);
    }
}

bool audio_out_stream_format(AudioOutStream* out, uint16_t* format, uint32_t* channels,
                             uint32_t* rate) {
    if (!out)
        return false;
    SDL_AudioSpec have = {};
    if (out->silent) {
        have = out->source_spec;
    } else {
        if (!out->stream)
            return false;
        StreamFormatMainArgs args = {out->stream, {}, false};
        audio_run_main(stream_format_main, &args);
        if (!args.ok)
            return false;
        have = args.have;
    }

    uint16_t f = AUDIO_OUT_S16LSB;
    switch (have.format) {
    case SDL_AUDIO_U8: f = AUDIO_OUT_U8; break;
    case SDL_AUDIO_S8: f = AUDIO_OUT_S8; break;
    case SDL_AUDIO_S16LE: f = AUDIO_OUT_S16LSB; break;
    case SDL_AUDIO_S32LE: f = AUDIO_OUT_S32LSB; break;
    case SDL_AUDIO_F32LE: f = AUDIO_OUT_F32LSB; break;
    default: return false;
    }
    if (format) *format = f;
    if (channels) *channels = (uint32_t)have.channels;
    if (rate) *rate = (uint32_t)have.freq;
    return true;
}

uint32_t audio_out_stream_update_size(AudioOutStream* out) {
    if (!out)
        return 0;
    if (out->update_size)
        return out->update_size;
    if (out->silent)
        return out->update_size;
    if (!out->stream)
        return 0;
    StreamUpdateMainArgs args = {out->stream, {}, 0, false};
    audio_run_main(stream_update_main, &args);
    if (!args.ok)
        return 0;
    int update = args.update;
    SDL_AudioSpec have = args.have;
    if (update <= 0 || have.freq <= 0 || out->source_spec.freq <= 0)
        return 0;
    // Device period is in device frames, but the mixer consumes source frames.
    u64 frames = ((u64)update * (u32)out->source_spec.freq + (u32)have.freq - 1) /
                 (u32)have.freq;
    return frames > UINT32_MAX ? UINT32_MAX : (u32)frames;
}
