#pragma once

// Registers dsoal-aldrv.dll (and openal32.dll) as built-in modules. The entry
// points are the vendored OpenAL Soft symbols, which CMake links statically into
// the runtime, so no dynamic loading is involved.
void openal_driver_init(void);
