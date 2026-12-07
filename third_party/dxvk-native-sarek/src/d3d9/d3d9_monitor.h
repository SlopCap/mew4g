#pragma once

#include "d3d9_include.h"

#include "d3d9_format.h"

#include "../wsi/wsi_window.h"
#include "../wsi/wsi_monitor.h"

namespace dxvk {

  /**
  * \brief Queries bits per pixel for a format
  *
  * The format must be a valid swap chain format.
  * \param [in] Format The D3D9 format to query
  * \returns Bits per pixel for this format
  */
  uint32_t GetMonitorFormatBpp(
    D3D9Format             Format);

  /**
  * \brief Returns if a format is supported for a backbuffer/swapchain.
  *
  * \param [in] Format The D3D9 format to query
  * \returns If it is supported as a swapchain/backbuffer format.
  */
  bool IsSupportedAdapterFormat(
          D3D9Format Format);

  bool IsSupportedBackBufferFormat(
          D3D9Format AdapterFormat,
          D3D9Format BackBufferFormat,
          BOOL       Windowed);

  bool IsSupportedBackBufferFormat(
          D3D9Format BackBufferFormat);

  inline wsi::WsiMode ConvertDisplayMode(const D3DDISPLAYMODEEX& mode) {
    wsi::WsiMode wsiMode = { };
    wsiMode.width        = mode.Width;
    wsiMode.height       = mode.Height;
    wsiMode.refreshRate  = wsi::WsiRational{ mode.RefreshRate, 1 };
    wsiMode.bitsPerPixel = GetMonitorFormatBpp(EnumerateFormat(mode.Format));
    wsiMode.interlaced   = mode.ScanLineOrdering == D3DSCANLINEORDERING_INTERLACED;
    return wsiMode;
  }


  // Named differently from the DXGI helper in dxgi_monitor.h: both used to be
  // dxvk::ConvertDisplayMode(const wsi::WsiMode&), which mangled identically
  // and let the linker pick the 32-byte DXGI_MODE_DESC1 version for D3D9
  // callers, smashing their stack frames.
  inline D3DDISPLAYMODEEX ConvertD3D9DisplayMode(const wsi::WsiMode& wsiMode) {
    D3DDISPLAYMODEEX d3d9Mode = { };
    d3d9Mode.Size             = sizeof(D3DDISPLAYMODEEX);
    d3d9Mode.Width            = wsiMode.width;
    d3d9Mode.Height           = wsiMode.height;
    // Windows reports integral refresh rates: a 59.94 Hz panel is exposed as
    // 60 in DEVMODE/D3D9. Truncating the rational here turned every mode of a
    // 59.94 Hz display into 59 Hz, and Chrome Engine drops modes below 60 Hz
    // from its resolution list.
    d3d9Mode.RefreshRate      = wsiMode.refreshRate.denominator
      ? (wsiMode.refreshRate.numerator + wsiMode.refreshRate.denominator / 2)
          / wsiMode.refreshRate.denominator
      : 0;
    d3d9Mode.Format           = D3DFMT_X8R8G8B8;
    d3d9Mode.ScanLineOrdering = wsiMode.interlaced ? D3DSCANLINEORDERING_INTERLACED : D3DSCANLINEORDERING_PROGRESSIVE;
    return d3d9Mode;
  }
}
