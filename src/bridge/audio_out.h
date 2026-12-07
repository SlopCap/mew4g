#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    AUDIO_OUT_U8     = 0x0008,
    AUDIO_OUT_S8     = 0x8008,
    AUDIO_OUT_S16LSB = 0x8010,
    AUDIO_OUT_S32LSB = 0x8020,
    AUDIO_OUT_F32LSB = 0x8120,
};

typedef struct AudioOut AudioOut;

AudioOut* audio_out_open(uint16_t format, uint32_t channels, uint32_t rate, uint32_t frames);
void audio_out_close(AudioOut* out);
uint32_t audio_out_queued_frames(AudioOut* out, uint32_t source_rate);
void audio_out_pause(AudioOut* out, bool pause);
void audio_out_clear(AudioOut* out);
// Linear gain applied to the device stream (waveOut/DSound volume controls).
void audio_out_set_gain(AudioOut* out, float gain);
bool audio_out_queue(AudioOut* out, const void* data, uint32_t bytes);
bool audio_out_flush(AudioOut* out);

typedef struct AudioOutStream AudioOutStream;
typedef void (*AudioOutFillCallback)(void* user, void* data, uint32_t bytes);

void audio_out_init(void);
const char* audio_out_driver_name(void);
uint32_t audio_out_device_count(void);
const char* audio_out_device_name(void);
bool audio_out_default_format(uint16_t* format, uint32_t* channels, uint32_t* rate);
AudioOutStream* audio_out_open_stream(uint16_t format, uint32_t channels, uint32_t rate,
                                      AudioOutFillCallback fill, void* user);
void audio_out_close_stream(AudioOutStream* stream);
void audio_out_start_stream(AudioOutStream* stream);
void audio_out_stop_stream(AudioOutStream* stream);
bool audio_out_stream_format(AudioOutStream* stream, uint16_t* format, uint32_t* channels,
                             uint32_t* rate);
uint32_t audio_out_stream_update_size(AudioOutStream* stream);

#ifdef __cplusplus
}
#endif
