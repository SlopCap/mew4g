#pragma once

// Registers dsound.dll as a built-in module backed by the vendored dsoal
// sources (DirectSound/EAX translated to OpenAL). Must be called after the VFS
// is initialized and before guest images resolve imports.
void dsound_init(void);
