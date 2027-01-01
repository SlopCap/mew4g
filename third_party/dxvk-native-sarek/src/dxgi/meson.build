dxgi_res = wrc_generator.process('version.rc')

dxgi_src = [
  'dxgi_adapter.cpp',
  'dxgi_enums.cpp',
  'dxgi_factory.cpp',
  'dxgi_format.cpp',
  'dxgi_main.cpp',
  'dxgi_monitor.cpp',
  'dxgi_options.cpp',
  'dxgi_output.cpp',
  'dxgi_swapchain.cpp',
]

dxgi_dll = shared_library('dxgi'+dll_ext, dxgi_src, dxgi_res,
  name_prefix         : '',
  dependencies        : [ dxvk_dep, loader_dep, wsi_dep ],
  include_directories : dxvk_include_path,
  install             : true,
  vs_module_defs      : 'dxgi'+def_spec_ext,
)

dxgi_dep = declare_dependency(
  link_with           : [ dxgi_dll ],
  include_directories : [ dxvk_include_path ],
)

dxgi_static = static_library(so_prefix+'dxgi_static', dxgi_src, dxgi_res,
  name_prefix         : '',
  dependencies        : [ dxvk_dep, loader_dep, wsi_dep ],
  include_directories : dxvk_include_path,
  override_options    : ['cpp_std='+dxvk_cpp_std])

dxgi_static_dep = declare_dependency(
  link_with           : [ dxgi_static ],
  include_directories : [ dxvk_include_path ])

if get_option('enable_gl')
  dxgi_gl_dll = shared_library('dxgi_gl'+dll_ext, dxgi_src, dxgi_res,
    name_prefix         : '',
    dependencies        : [ dxgl_dep ],
    include_directories : dxvk_include_path,
    install             : true,
    vs_module_defs      : 'dxgi_gl'+def_spec_ext,
  )

  dxgi_gl_static = static_library(so_prefix+'dxgi_gl_static', dxgi_src, dxgi_res,
    name_prefix         : '',
    dependencies        : [ dxgl_dep ],
    include_directories : dxvk_include_path,
    override_options    : ['cpp_std='+dxvk_cpp_std, 'b_lto=false'])
endif
