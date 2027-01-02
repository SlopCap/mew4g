#include "util_mew4g.h"

#include "mew4g_dxvk.h"

namespace {

  struct RuntimeConfig {
    std::string exeName;
    std::string exePath;
    std::string logPath;
    std::string stateCachePath;
    std::string config;
    std::string shaderCompilation;
    const void* psoData = nullptr;
    size_t psoSize = 0;
    std::string psoCapturePath;
  };

  RuntimeConfig g_config;

  std::string copyString(const char* value) {
    return value ? std::string(value) : std::string();
  }

}

extern "C" void mew4g_dxvk_configure(const Mew4gDxvkConfig* config) {
  if (!config || config->size < sizeof(Mew4gDxvkConfig))
    return;
  g_config.exeName = copyString(config->exe_name);
  g_config.exePath = copyString(config->exe_path);
  g_config.logPath = copyString(config->log_path);
  g_config.stateCachePath = copyString(config->state_cache_path);
  g_config.config = copyString(config->config);
  g_config.shaderCompilation = copyString(config->shader_compilation);
  g_config.psoData = config->pso_data;
  g_config.psoSize = config->pso_data ? config->pso_size : 0;
  g_config.psoCapturePath = copyString(config->pso_capture_path);
}

namespace dxvk::mew4g {

  const std::string& exeName() {
    return g_config.exeName;
  }

  const std::string& exePath() {
    return g_config.exePath;
  }

  const std::string& logPath() {
    return g_config.logPath;
  }

  const std::string& stateCachePath() {
    return g_config.stateCachePath;
  }

  const std::string& configString() {
    return g_config.config;
  }

  const std::string& shaderCompilation() {
    return g_config.shaderCompilation;
  }

  const void* psoData() {
    return g_config.psoData;
  }

  size_t psoSize() {
    return g_config.psoSize;
  }

  const std::string& psoCapturePath() {
    return g_config.psoCapturePath;
  }

}
