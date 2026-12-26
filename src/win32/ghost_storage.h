#pragma once

// Return the host function that should replace GHOST_API.DLL!GhostRemoteStorage
// when an import is bound. Returns nullptr when the shim is disabled.
void* ghost_remote_storage_fn(void);
