#pragma once

// Return the host function that should replace GHOST_API.DLL!GhostRemoteStorage
// when an import is bound. Returns nullptr when the shim is disabled.
void* ghost_remote_storage_fn(void);

// Register a builtin ghost_api.dll exporting GhostRemoteStorage. Used as a
// fallback when the game's own GHOST_API.DLL cannot be found or loaded.
void ghost_api_register_builtin(void);
