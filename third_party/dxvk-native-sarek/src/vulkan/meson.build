vkcommon_src = files([
  'vulkan_loader.cpp',
  'vulkan_names.cpp',
  'vulkan_presenter.cpp',
])

thread_dep = dependency('threads')

vkcommon_lib = static_library('vkcommon', vkcommon_src,
  dependencies        : [ thread_dep, wsi_dep, lib_dl ],
  include_directories : [ dxvk_include_path ],
  override_options    : ['cpp_std='+dxvk_cpp_std])

vkcommon_dep = declare_dependency(
  link_with           : [ vkcommon_lib ])
