#pragma once

#include "core/common.h"

struct GamepadSnapshot;
void xinput_init(void);
// Called when the host publishes a controller snapshot for `slot` (0..3).
void xinput_gamepad_update(u32 slot, const GamepadSnapshot* snapshot);
