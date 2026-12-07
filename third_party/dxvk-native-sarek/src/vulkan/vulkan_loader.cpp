#include "vulkan_loader.h"
#include "../wsi/sdl3/mew4g_main_thread.h"

#include <SDL3/SDL_vulkan.h>

namespace dxvk::vk {

  // SDL3 owns the Vulkan loader. mew4g does not link against libvulkan and
  // never calls dlopen() on it; SDL locates the loader, gives us the entry
  // point and unloads it again at shutdown. The calls are marshalled to the
  // SDL main thread because the runtime's guest runs on its own thread.
  static bool loadVulkanLibrary() {
    return wsi::wsiOnMainThread([] { return SDL_Vulkan_LoadLibrary(nullptr); });
  }

  // mew4g's static-musl runtime replaces the returned entry points with
  // wrappers that switch to the host thread pointer before every Vulkan call.
  // Absent in ordinary builds.
  extern "C" void* mew4g_vk_wrap_get_instance_proc_addr(void*)
      __attribute__((weak));

  static PFN_vkGetInstanceProcAddr loadGetInstanceProcAddr(bool loaded) {
    if (!loaded)
      return nullptr;
    void* real = reinterpret_cast<void*>(
        wsi::wsiOnMainThread([] { return SDL_Vulkan_GetVkGetInstanceProcAddr(); }));
    if (mew4g_vk_wrap_get_instance_proc_addr)
      return reinterpret_cast<PFN_vkGetInstanceProcAddr>(
          mew4g_vk_wrap_get_instance_proc_addr(real));
    return reinterpret_cast<PFN_vkGetInstanceProcAddr>(real);
  }

  LibraryLoader::LibraryLoader()
  : m_loaded(loadVulkanLibrary())
  , m_getInstanceProcAddr(loadGetInstanceProcAddr(m_loaded)) {
  }

  LibraryLoader::~LibraryLoader() {
    if (m_loaded)
      wsi::wsiOnMainThread([] { SDL_Vulkan_UnloadLibrary(); });
  }

  PFN_vkVoidFunction LibraryLoader::sym(VkInstance instance, const char* name) const {
    return m_getInstanceProcAddr ? m_getInstanceProcAddr(instance, name) : nullptr;
  }

  PFN_vkVoidFunction LibraryLoader::sym(const char* name) const {
    return sym(nullptr, name);
  }

  bool LibraryLoader::valid() const {
    return m_getInstanceProcAddr != nullptr;
  }


  InstanceLoader::InstanceLoader(const Rc<LibraryLoader>& library, bool owned, VkInstance instance)
  : m_library(library), m_instance(instance), m_owned(owned) { }


  PFN_vkVoidFunction InstanceLoader::sym(const char* name) const {
    return m_library->sym(m_instance, name);
  }


  DeviceLoader::DeviceLoader(const Rc<InstanceLoader>& library, bool owned, VkDevice device)
  : m_library(library)
  , m_getDeviceProcAddr(reinterpret_cast<PFN_vkGetDeviceProcAddr>(
      m_library->sym("vkGetDeviceProcAddr")))
  , m_device(device), m_owned(owned) { }


  PFN_vkVoidFunction DeviceLoader::sym(const char* name) const {
    return m_getDeviceProcAddr ? m_getDeviceProcAddr(m_device, name) : nullptr;
  }


  LibraryFn::LibraryFn()
  : LibraryLoader() { }


  LibraryFn::~LibraryFn() { }


  InstanceFn::InstanceFn(const Rc<LibraryLoader>& library, bool owned, VkInstance instance)
  : InstanceLoader(library, owned, instance) { }


  InstanceFn::~InstanceFn() {
    if (m_owned)
      this->vkDestroyInstance(m_instance, nullptr);
  }


  DeviceFn::DeviceFn(const Rc<InstanceLoader>& library, bool owned, VkDevice device)
  : DeviceLoader(library, owned, device) { }


  DeviceFn::~DeviceFn() {
    if (m_owned)
      this->vkDestroyDevice(m_device, nullptr);
  }

}
