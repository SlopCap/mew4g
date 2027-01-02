#pragma once

#include <cstddef>
#include <string>

namespace dxvk::mew4g {

  // Runtime values installed by mew4g_dxvk_configure(). They return empty /
  // null until the runtime configures DXVK (standalone builds).
  const std::string& exeName();
  const std::string& exePath();
  const std::string& logPath();
  const std::string& stateCachePath();
  const std::string& configString();
  const std::string& shaderCompilation();
  const void* psoData();
  size_t psoSize();
  const std::string& psoCapturePath();

}
