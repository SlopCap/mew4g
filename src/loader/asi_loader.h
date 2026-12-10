#pragma once

#include "core/common.h"

// Built-in Ultimate-ASI-Loader style plugin loader, enabled with
// MEW4G_ASI_LOADER in config.h. Like the Windows proxy DLL it replaces, plugin
// loading starts the first time the guest loads the configured proxy DLL
// (MEW4G_ASI_TRIGGER_DLLS), or right after the executable when that list
// contains "*".

// Record the game root and the executable's directory to scan for .asi files.
// Called once before the guest starts.
void asi_loader_init(const char* game_dir, const char* exe_dir);

// Called by the loader whenever a DLL has been resolved for the guest, whether
// it is a builtin or a PE file. Starts the plugin scan when `module_name`
// matches a configured trigger.
void asi_loader_notify_loaded(const char* module_name);

// Called after the guest executable is fully loaded; handles the "*" trigger,
// which does not wait for a proxy DLL.
void asi_loader_process_ready(void);
