#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Redbook CD-audio playback backed by SDL3_mixer. Every function marshals the
// actual SDL_mixer work to the SDL/main thread through ui_bridge_call().
bool redbook_play_file(const char* host_path, int loops);
void redbook_stop(void);
void redbook_pause(void);
void redbook_resume(void);
bool redbook_is_playing(void);
bool redbook_is_paused(void);
int redbook_position_ms(void);
int redbook_duration_ms(void);
void redbook_set_volume(uint16_t left, uint16_t right);
void redbook_get_volume(uint16_t* left, uint16_t* right);
void redbook_shutdown(void);

#ifdef __cplusplus
}
#endif
