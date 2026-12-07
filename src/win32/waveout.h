#pragma once

// Win32 waveform audio output (winmm waveOut*) on top of the SDL backend.
// Registered into the builtin winmm module by winmm_init().
void waveout_install(void* winmm_module);
void waveout_shutdown(void);
