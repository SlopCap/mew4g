#pragma once

#include "core/common.h"
#include "win32/win32.h"

void xaudio_init(void);
bool xaudio_is_clsid(const GUID* clsid);
// Standard XAPO effect classes exposed through CoCreateInstance.
bool xaudio_is_apo_clsid(const GUID* clsid);
i32 xaudio_create_apo(const GUID* clsid, void** out);
i32 xaudio_create(const GUID* clsid, const GUID* iid, void** out);
void* xaudio_unwrap_engine(void* com);
void* xaudio_unwrap_voice(void* com);
