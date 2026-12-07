#pragma once

#include "core/common.h"

enum Mew4gGfxBackend {
    MEW4G_GFX_VULKAN,
    MEW4G_GFX_OPENGL,
};

// Decide once, before any D3D module is registered, which backend the D3D
// family uses:
//   - an accelerated Vulkan device exists -> DXVK (Vulkan)
//   - otherwise                            -> WineD3D (OpenGL), when its
//                                             d3d9.dll/wined3d.dll are present
// With MEW4G_DISABLE_GL_FALLBACK the probe is skipped and DXVK is used even
// when only a CPU Vulkan device (llvmpipe/lavapipe) is available.
//
// MEW4G_FORCE_GL / MEW4G_FORCE_OPENGL and MEW4G_FORCE_VK / MEW4G_FORCE_VULKAN
// skip the probe. MEW4G_FORCE_GL wins if both are set. A build with
// MEW4G_DISABLE_DXVK always selects OpenGL, even if Vulkan is forced.
void gfx_backend_init(const char* exe_path);

// Executable the OpenGL backend should boot instead of the one passed to
// gfx_backend_init(), or nullptr when the same executable is used. Set from
// MEW4G_GL_FALLBACK_EXE whenever WineD3D is used - automatic fallback or
// MEW4G_FORCE_GL. Always nullptr on the Vulkan backend.
const char* gfx_backend_alternate_exe(void);

Mew4gGfxBackend gfx_backend(void);
bool gfx_backend_is_opengl(void);
bool gfx_backend_is_vulkan(void);
