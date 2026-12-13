// Weak fallbacks so dxvk-native's shared libraries link standalone. When the
// libraries are loaded by mew4g, the executable's strong definitions take
// precedence and route these operations through the SDL main-thread bridge.
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.h>

extern "C" __attribute__((weak)) void* mew4g_sdl_window_from_hwnd(void* hwnd) {
    return hwnd;
}

extern "C" __attribute__((weak)) int mew4g_sdl_vulkan_create_surface(
    void* window, void* instance, void* surface) {
    return SDL_Vulkan_CreateSurface((SDL_Window*)window, (VkInstance)instance,
                                   nullptr, (VkSurfaceKHR*)surface) ? 1 : 0;
}

extern "C" __attribute__((weak)) uint32_t mew4g_sdl_primary_display(void) {
    return SDL_GetPrimaryDisplay();
}

extern "C" __attribute__((weak)) int mew4g_sdl_primary_override(void) {
    return 0;
}

extern "C" __attribute__((weak)) void mew4g_sdl_run_on_main(
    void (*fn)(void*), void* arg) {
    if (fn)
        fn(arg);
}

// Swap chains report the guest backbuffer size while switching windowed and
// fullscreen modes; the runtime's definition (user32.cpp) resizes the SDL
// window. Without this fallback the standalone shared libraries failed to link
// (undefined reference) even though the symbol is always provided at runtime.
extern "C" __attribute__((weak)) void mew4g_dxvk_window_mode(
    void* window, int32_t width, int32_t height) {
    (void)window;
    (void)width;
    (void)height;
}

extern "C" __attribute__((weak)) int mew4g_sdl_set_window_fullscreen(
    void* window, int fullscreen) {
    return SDL_SetWindowFullscreen((SDL_Window*)window, fullscreen != 0) ? 1 : 0;
}

extern "C" __attribute__((weak)) int mew4g_sdl_display_mode(
    uint32_t display_id, uint32_t index, int32_t* width, int32_t* height,
    uint32_t* refresh_num, uint32_t* refresh_den, uint32_t* bpp) {
    (void)display_id; (void)index; (void)width; (void)height;
    (void)refresh_num; (void)refresh_den; (void)bpp;
    return -1;
}
