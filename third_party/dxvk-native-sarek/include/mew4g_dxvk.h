#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Runtime configuration supplied by mew4g before any DXVK device is created.
// DXVK does not read its configuration or paths from the host environment.
typedef struct Mew4gDxvkConfig {
  uint32_t size;                 // sizeof(Mew4gDxvkConfig)
  uint32_t flags;                // reserved, must be zero
  const char* exe_name;          // guest executable basename, e.g. "game.exe"
  const char* exe_path;          // guest executable path, or NULL
  const char* log_path;          // directory for DXVK log files, or NULL
  const char* state_cache_path;  // directory for shader caches, or NULL
  const char* config;            // dxvk.conf-style options, or NULL
  const char* shader_compilation; // dyasync, async or none, or NULL
  const void* pso_data;          // embedded PSO capture, or NULL
  size_t pso_size;
  const char* pso_capture_path;  // output path while capturing, or NULL
} Mew4gDxvkConfig;

// Implemented by DXVK's shared util library. Values are copied; the caller's
// strings and buffers only need to remain valid for the duration of the call.
void mew4g_dxvk_configure(const Mew4gDxvkConfig* config);

#ifdef __cplusplus
}
#endif
