util_src = files([
  'util_env.cpp',
  'util_fps_limiter.cpp',
  'util_matrix.cpp',
  'util_mew4g.cpp',
  'util_shared_res.cpp',
  'thread.cpp',
  'util_luid.cpp',

  'com/com_guid.cpp',
  'com/com_private_data.cpp',

  'config/config.cpp',

  'log/log.cpp',
  'log/log_debug.cpp',

  'sha1/sha1.c',
  'sha1/sha1_util.cpp',

  'sync/sync_recursive.cpp',
  'sync/sync_scoped.cpp',

  'platform/util_string_linux.cpp',
])

util_lib = static_library('util', util_src,
  include_directories : [ dxvk_include_path ],
  dependencies        : [ lib_dl ],
  override_options    : ['cpp_std='+dxvk_cpp_std])

util_dep = declare_dependency(
  link_with           : [ util_lib ])
