#include "bridge/redbook.h"
#include "config.h"

#ifdef MEW4G_NO_REDBOOK

// Redbook CD audio is disabled at build time (MEW4G_ENABLE_REDBOOK=OFF).
// winmm still calls these entry points; they report "nothing playing".
extern "C" {
bool redbook_play_file(const char* host_path, int loops) {
    (void)host_path;
    (void)loops;
    return false;
}
void redbook_stop(void) {}
void redbook_pause(void) {}
void redbook_resume(void) {}
bool redbook_is_playing(void) { return false; }
bool redbook_is_paused(void) { return false; }
int redbook_position_ms(void) { return 0; }
int redbook_duration_ms(void) { return 0; }
void redbook_set_volume(uint16_t left, uint16_t right) {
    (void)left;
    (void)right;
}
void redbook_get_volume(uint16_t* left, uint16_t* right) {
    if (left)
        *left = 0;
    if (right)
        *right = 0;
}
void redbook_shutdown(void) {}
}

#else // !MEW4G_NO_REDBOOK

#include "bridge/ui_bridge.h"
#include "core/log.h"

#include <SDL3/SDL.h>
#include <SDL3_mixer/SDL_mixer.h>

#include <string.h>

struct RedbookState {
    MIX_Mixer* mixer;
    MIX_Track* track;
    MIX_Audio* audio;
    bool mix_inited;
    bool paused;
    uint16_t left;
    uint16_t right;
};

static RedbookState g_redbook = {
    nullptr, nullptr, nullptr, false, false, 0xffff, 0xffff,
};

struct RedbookResult {
    bool playing;
    bool paused;
    int position_ms;
    int duration_ms;
};

struct RedbookCall {
    enum Op {
        PLAY,
        STOP,
        PAUSE,
        RESUME,
        STATUS,
        SET_VOLUME,
        GET_VOLUME,
        SHUTDOWN,
    } op;

    char path[1024];
    int loops;
    uint16_t left;
    uint16_t right;
    bool ok;
    RedbookResult result;
};

static float volume_gain(uint16_t left, uint16_t right) {
    return ((float)left + (float)right) * 0.5f / 65535.0f;
}

static bool ensure_mixer(void) {
    if (g_redbook.mixer)
        return true;

    if (!MIX_Init()) {
        LOG_WARN("redbook: MIX_Init failed: %s", SDL_GetError());
        return false;
    }

    g_redbook.mixer = MIX_CreateMixerDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr);
    if (!g_redbook.mixer) {
        LOG_WARN("redbook: MIX_CreateMixerDevice failed: %s", SDL_GetError());
        MIX_Quit();
        return false;
    }

    g_redbook.mix_inited = true;
    MIX_SetMixerGain(g_redbook.mixer,
                     volume_gain(g_redbook.left, g_redbook.right));
    return true;
}

static void* redbook_main(void* p) {
    ui_bridge_assert_main_thread("redbook_main");
    RedbookCall* call = (RedbookCall*)p;

    switch (call->op) {
    case RedbookCall::PLAY: {
        if (!ensure_mixer())
            break;
        if (!g_redbook.track)
            g_redbook.track = MIX_CreateTrack(g_redbook.mixer);
        if (!g_redbook.track)
            break;

        MIX_StopTrack(g_redbook.track, 0);
        g_redbook.paused = false;

        if (g_redbook.audio) {
            MIX_SetTrackAudio(g_redbook.track, nullptr);
            MIX_DestroyAudio(g_redbook.audio);
            g_redbook.audio = nullptr;
        }

        MIX_Audio* audio = MIX_LoadAudio(g_redbook.mixer, call->path, false);
        if (!audio) {
            LOG_WARN("redbook: cannot load %s: %s", call->path, SDL_GetError());
            break;
        }
        g_redbook.audio = audio;

        if (!MIX_SetTrackAudio(g_redbook.track, audio))
            break;

        SDL_PropertiesID props = SDL_CreateProperties();
        if (props) {
            if (call->loops < 0)
                SDL_SetNumberProperty(props, MIX_PROP_PLAY_LOOPS_NUMBER, -1);
            else if (call->loops > 0)
                SDL_SetNumberProperty(props, MIX_PROP_PLAY_LOOPS_NUMBER, call->loops);
        }

        call->ok = MIX_PlayTrack(g_redbook.track, props);
        if (props)
            SDL_DestroyProperties(props);
        if (call->ok)
            g_redbook.paused = false;
        break;
    }

    case RedbookCall::STOP:
        if (g_redbook.track)
            MIX_StopTrack(g_redbook.track, 0);
        g_redbook.paused = false;
        call->ok = true;
        break;

    case RedbookCall::PAUSE:
        if (g_redbook.track && MIX_TrackPlaying(g_redbook.track)) {
            MIX_PauseTrack(g_redbook.track);
            g_redbook.paused = MIX_TrackPaused(g_redbook.track);
        }
        call->ok = g_redbook.track != nullptr;
        break;

    case RedbookCall::RESUME:
        if (g_redbook.track) {
            if (MIX_TrackPaused(g_redbook.track))
                MIX_ResumeTrack(g_redbook.track);
            g_redbook.paused = false;
        }
        call->ok = g_redbook.track != nullptr;
        break;

    case RedbookCall::STATUS:
        call->result.playing = g_redbook.track && MIX_TrackPlaying(g_redbook.track);
        call->result.paused = g_redbook.track && MIX_TrackPaused(g_redbook.track);
        if (g_redbook.track) {
            Sint64 frames = MIX_GetTrackPlaybackPosition(g_redbook.track);
            if (frames >= 0)
                call->result.position_ms = (int)MIX_TrackFramesToMS(g_redbook.track, frames);
            if (g_redbook.audio) {
                Sint64 duration = MIX_GetAudioDuration(g_redbook.audio);
                if (duration >= 0)
                    call->result.duration_ms =
                        (int)MIX_TrackFramesToMS(g_redbook.track, duration);
            }
        }
        call->ok = true;
        break;

    case RedbookCall::SET_VOLUME:
        g_redbook.left = call->left;
        g_redbook.right = call->right;
        if (g_redbook.mixer)
            MIX_SetMixerGain(g_redbook.mixer, volume_gain(call->left, call->right));
        call->ok = true;
        break;

    case RedbookCall::GET_VOLUME:
        call->left = g_redbook.left;
        call->right = g_redbook.right;
        call->ok = true;
        break;

    case RedbookCall::SHUTDOWN:
        if (g_redbook.track) {
            MIX_StopTrack(g_redbook.track, 0);
            g_redbook.track = nullptr;
        }
        if (g_redbook.mixer) {
            MIX_DestroyMixer(g_redbook.mixer);
            g_redbook.mixer = nullptr;
        }
        if (g_redbook.audio) {
            MIX_DestroyAudio(g_redbook.audio);
            g_redbook.audio = nullptr;
        }
        if (g_redbook.mix_inited) {
            MIX_Quit();
            g_redbook.mix_inited = false;
        }
        g_redbook.paused = false;
        call->ok = true;
        break;
    }

    return (void*)(uintptr_t)(call->ok ? 1 : 0);
}

static bool submit(RedbookCall* call) {
    ui_bridge_call(redbook_main, call);
    return call->ok;
}

extern "C" {

bool redbook_play_file(const char* host_path, int loops) {
    if (!host_path || !*host_path)
        return false;
    RedbookCall call = {};
    call.op = RedbookCall::PLAY;
    strncpy(call.path, host_path, sizeof(call.path) - 1);
    call.loops = loops;
    return submit(&call);
}

void redbook_stop(void) {
    RedbookCall call = {};
    call.op = RedbookCall::STOP;
    submit(&call);
}

void redbook_pause(void) {
    RedbookCall call = {};
    call.op = RedbookCall::PAUSE;
    submit(&call);
}

void redbook_resume(void) {
    RedbookCall call = {};
    call.op = RedbookCall::RESUME;
    submit(&call);
}

bool redbook_is_playing(void) {
    RedbookCall call = {};
    call.op = RedbookCall::STATUS;
    submit(&call);
    return call.result.playing;
}

bool redbook_is_paused(void) {
    RedbookCall call = {};
    call.op = RedbookCall::STATUS;
    submit(&call);
    return call.result.paused;
}

int redbook_position_ms(void) {
    RedbookCall call = {};
    call.op = RedbookCall::STATUS;
    submit(&call);
    return call.result.position_ms;
}

int redbook_duration_ms(void) {
    RedbookCall call = {};
    call.op = RedbookCall::STATUS;
    submit(&call);
    return call.result.duration_ms;
}

void redbook_set_volume(uint16_t left, uint16_t right) {
    RedbookCall call = {};
    call.op = RedbookCall::SET_VOLUME;
    call.left = left;
    call.right = right;
    submit(&call);
}

void redbook_get_volume(uint16_t* left, uint16_t* right) {
    RedbookCall call = {};
    call.op = RedbookCall::GET_VOLUME;
    submit(&call);
    if (left)
        *left = call.left;
    if (right)
        *right = call.right;
}

void redbook_shutdown(void) {
    RedbookCall call = {};
    call.op = RedbookCall::SHUTDOWN;
    submit(&call);
}

} // extern "C"

#endif // MEW4G_NO_REDBOOK
