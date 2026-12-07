#include "../dxvk_platform_exts.h"
#include "../../wsi/sdl3/mew4g_main_thread.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

namespace dxvk {

  DxvkPlatformExts DxvkPlatformExts::s_instance;

  std::string_view DxvkPlatformExts::getName() {
    return "SDL3 WSI";
  }


  DxvkNameSet DxvkPlatformExts::getInstanceExtensions() {
    if (!wsi::wsiOnMainThread([] { return SDL_Vulkan_LoadLibrary(nullptr); }))
      throw DxvkError(str::format("SDL3 WSI: Failed to load Vulkan. ", SDL_GetError()));

    uint32_t extensionCount = 0;
    const char* const* extensionNames = wsi::wsiOnMainThread([&] {
      const char* const* result = SDL_Vulkan_GetInstanceExtensions(&extensionCount);
      if (!result)
        Logger::err(str::format("SDL3 WSI: Failed to get instance extensions. ", SDL_GetError()));
      return result;
    });
    if (!extensionNames)
      throw DxvkError("SDL3 WSI: Failed to get instance extensions.");

    DxvkNameSet names;
    for (uint32_t i = 0; i < extensionCount; i++)
      names.add(extensionNames[i]);

    return names;
  }


  DxvkNameSet DxvkPlatformExts::getDeviceExtensions(
          uint32_t      adapterId) {
    return DxvkNameSet();
  }
  

  void DxvkPlatformExts::initInstanceExtensions() {

  }


  void DxvkPlatformExts::initDeviceExtensions(
    const DxvkInstance* instance) {

  }

}