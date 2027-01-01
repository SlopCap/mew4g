#pragma once

#include "../dxvk/dxvk_include.h"

#include "dxgl_native_gl.h"

#if defined(DXVK_NATIVE) && !defined(__WIN32__)
#define __WIN32__ 1
#define DXGL_UNDEF_WIN32__
#endif
#include <GL/gl.h>
#ifdef DXGL_UNDEF_WIN32__
#undef __WIN32__
#undef DXGL_UNDEF_WIN32__
#endif
#include <GL/glext.h>
#include <GL/wglext.h>

// Newer than some of the glext.h headers mingw ships, values from the
// Khronos registry
#ifndef GL_SR8_EXT
#define GL_SR8_EXT  0x8FBD
#endif

#ifndef GL_SRG8_EXT
#define GL_SRG8_EXT 0x8FBE
#endif

#include "dxgl_gl.h"
