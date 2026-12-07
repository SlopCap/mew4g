#pragma once

// Returns a vkGetInstanceProcAddr replacement that wraps every function the
// host loader hands out so the call switches %gs to the host TCB. `real` is the
// pointer returned by SDL_Vulkan_GetVkGetInstanceProcAddr().
extern "C" void* mew4g_vk_wrap_get_instance_proc_addr(void* real);
