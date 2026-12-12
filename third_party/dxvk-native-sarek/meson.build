project('dxvk', ['c', 'cpp'], version : 'v1.14.1', meson_version : '>= 0.58',
  default_options : [ 'cpp_std=c++17', 'warning_level=0' ])

cpu_family = target_machine.cpu_family()
platform   = target_machine.system()
fs = import('fs')

cpp = meson.get_compiler('cpp')
cc = meson.get_compiler('c')
dxvk_is_msvc = cpp.get_argument_syntax() == 'msvc'
dxvk_native = not dxvk_is_msvc

dxvk_cpp_std = 'c++17'
dxvk_platform = platform
dxvk_wsi = 'sdl3'
so_prefix = 'libdxvk_'
dll_ext = ''
def_spec_ext = '.def'
res_ext = ''

compiler_args = [
  '-msse', '-msse2', '-mfpmath=sse',
  '-fshort-wchar',
  '-DNOMINMAX',
  '-D_WIN32_WINNT=0xa00',
  '-DDXVK_NATIVE',
  '-DDXVK_WSI_SDL3',
  '-DDXVK_PLATFORM_' + platform.to_upper(),
  '-Wimplicit-fallthrough',
  '-Wno-missing-field-initializers',
  '-Wno-unused-parameter',
  '-Wno-misleading-indentation',
  '-Wno-cast-function-type',
  '-Wno-unused-private-field',
  '-Wno-microsoft-exception-spec',
  '-Wno-extern-c-compat',
  '-Wno-unused-const-variable',
  '-Wno-missing-braces',
]

dxvk_include_dirs = [
  './include',
  './include/native/',
  './include/native/windows',
  './include/native/directx',
]

dxvk_include_path = include_directories(dxvk_include_dirs)

add_project_arguments(cpp.get_supported_arguments(compiler_args), language : 'cpp')
add_project_arguments(cc.get_supported_arguments(compiler_args), language : 'c')

# Fingerprint the DXVK sources, not the selected compilation mode, so recipes
# cannot be replayed against a changed implementation.
mew4g_pso_revision = run_command('sh', '-c',
  'find src include -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum | sha256sum | cut -d " " -f 1',
  check : true).stdout().strip()

# mew4g selects the shader compilation method at build time. DXVK reads it as
# its user configuration, without using DXVK_CONFIG or the environment.
add_project_arguments(
  '-DMEW4G_DXVK_SHADER_COMPILATION="' +
    get_option('mew4g_shader_compilation') + '"',
  '-DMEW4G_PSO_REVISION="' + mew4g_pso_revision + '"',
  language : 'cpp')

# In mew4g's static-musl build the SDL entry points come from the runtime's
# generated wrappers; the normal build links SDL as usual.
lib_sdl3 = get_option('mew4g_static') ? [] : cpp.find_library('SDL3')
lib_dl   = cpp.find_library('dl', required : false)
lib_vulkan = []
dxvk_extradep = []

wrc = find_program('echo')
wrc_generator = generator(wrc,
  output    : [ '@BASENAME@_ignored.h' ],
  arguments : [ 'Ignoring: ', '@INPUT@' ])

glsl_compiler = find_program('glslang', 'glslangValidator')
glsl_args = [
  '-V', '--quiet', '--vn', '@BASENAME@', '@INPUT@', '-o', '@OUTPUT@',
]
glsl_generator = generator(glsl_compiler,
  output    : [ '@BASENAME@.h' ],
  arguments : glsl_args)

dxvk_version = vcs_tag(
  command: ['git', 'describe', '--dirty=+'],
  input:  'version.h.in',
  output: 'version.h')

subdir('src')
