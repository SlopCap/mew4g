#pragma once

#include "core/common.h"

constexpr u32 kGamepadMaxSlots = 4;

struct GamepadSnapshot {
    u16 buttons;
    u8 left_trigger;
    u8 right_trigger;
    i16 lx;
    i16 ly;
    i16 rx;
    i16 ry;
    bool connected;
    u32 packet;
    char name[128];
};

// All SDL gamecontroller access is main-thread-only. gamepad_update and
// gamepad_rumble assert this hard constraint.
void gamepad_update(void);
// SDL hotplug notification (main thread, from the event pump). SDL gamepad
// add/remove events force an immediate rescan instead of waiting for the
// periodic poll, so a pad that is unplugged stops being reported at once.
void gamepad_on_sdl_event(void* sdl_event);
bool gamepad_rumble(u32 slot, u16 left, u16 right);
// Same, with the duration DirectInput force-feedback effects need (the plain
// call above uses a fixed 10 s window for XInput vibration).
// One-shot effect: stops after duration_ms, even when it is long.
bool gamepad_rumble_for(u32 slot, u16 left, u16 right, u32 duration_ms);
// Effect that keeps running until the caller stops it (XInput vibration and
// DirectInput's infinite effects).
bool gamepad_rumble_continuous(u32 slot, u16 left, u16 right);
bool gamepad_get_snapshot(u32 slot, GamepadSnapshot* out);
