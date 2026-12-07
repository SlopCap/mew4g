wsi_src = files([
  'wsi_platform.cpp',
  'sdl3/wsi_platform_sdl3.cpp',
  'sdl3/mew4g_shim.cpp',
])

wsi_dep = declare_dependency()

wsi_lib = static_library('wsi', wsi_src,
  dependencies        : [ lib_sdl3, lib_vulkan ],
  include_directories : [ dxvk_include_path ],
  override_options    : ['cpp_std='+dxvk_cpp_std])

wsi_dep = declare_dependency(
  link_with           : [ wsi_lib ])
