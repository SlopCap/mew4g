#pragma once

#include "core/common.h"
#include "win32/win32.h"

// Creates an IAudioClient for the virtual render endpoint. The client pushes
// guest PCM/float frames into an SDL audio device queue.
i32 wasapi_create_audio_client(const GUID* iid, void** out);

bool wasapi_is_audio_client_iid(const GUID* iid);
