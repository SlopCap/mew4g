#pragma once

#include "core/common.h"

void dinput8_init(void);
struct GUID;
extern "C" i32 dinput8_create_object(const GUID* iid, void** out);
// Store one buffered input transition (DIDEVICEOBJECTDATA) in every acquired
// device of `kind` (1 keyboard, 2 mouse) and signal that device's
// SetEventNotification event. Devices of the same class keep separate queues.
// `ofs` is the standard device offset from user32; GetDeviceData translates it
// through the guest's installed data format.
void dinput8_queue_event(u32 kind, u32 ofs, u32 data, u32 time);
