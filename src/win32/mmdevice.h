#pragma once

#include "core/common.h"
#include "win32/win32.h"

// A single virtual playback endpoint exposed through the MMDevice COM API so
// DirectSound implementations (and other guests) can enumerate and open a
// "default" audio device. The endpoint's PKEY_AudioEndpoint_GUID value is the
// device id that dsoal passes to alcOpenDevice(); the OpenAL driver maps any
// GUID-shaped name to the host's default device.
void mmdevice_init(void);

// Returns S_OK and fills *out when clsid is CLSID_MMDeviceEnumerator, or
// E_NOINTERFACE when the requested IID is not implemented.
i32 mmdevice_create_enumerator(const GUID* iid, void** out);

bool mmdevice_is_enumerator_clsid(const GUID* clsid);
