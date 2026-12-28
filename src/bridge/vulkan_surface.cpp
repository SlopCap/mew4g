#include "bridge/vulkan_surface.h"
#include "bridge/ui_bridge.h"
#include "core/log.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.h>

struct SurfaceArgs {
    void* window;
    void* instance;
    void* surface;
    int result;
};

static void* create_surface_main(void* p) {
    SurfaceArgs* a = (SurfaceArgs*)p;
    // Give the window a Wayland surface role and apply its requested mode
    // before creating the Vulkan surface. The swap chain is sized from the
    // surface's current extent right after this call; creating it while the
    // window is still hidden/windowed left D3D9 fullscreen swap chains at the
    // old windowed size.
    ui_bridge_reveal_swapchain_window(a->window);
    a->result = SDL_Vulkan_CreateSurface((SDL_Window*)a->window,
                                         (VkInstance)a->instance,
                                         nullptr,
                                         (VkSurfaceKHR*)a->surface) ? 1 : 0;
    return (void*)(uptr)a->result;
}

int vulkan_surface_create(void* sdl_window, void* instance, void* surface) {
    if (!sdl_window || !instance || !surface)
        return 0;
    SurfaceArgs a = {sdl_window, instance, surface, 0};
    if (ui_bridge_is_main_thread())
        create_surface_main(&a);
    else
        ui_bridge_call(create_surface_main, &a);
    return a.result;
}
