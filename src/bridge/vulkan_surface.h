#pragma once

#include "core/common.h"

// Main-thread SDL Vulkan surface creation. Returns 1 on success.
int vulkan_surface_create(void* sdl_window, void* instance, void* surface);
