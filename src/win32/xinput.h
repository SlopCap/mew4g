#pragma once

#include "core/common.h"

struct GamepadSnapshot;
void xinput_init(void);
// Called when the host publishes a controller snapshot.
void xinput_gamepad_update(const GamepadSnapshot* snapshot);
