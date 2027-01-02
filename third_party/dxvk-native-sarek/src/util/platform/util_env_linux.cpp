#include "util_env.h"

#include <filesystem>

#include "../util_mew4g.h"

namespace dxvk::env {

  std::string getExePath() {
    return mew4g::exePath();
  }
  
  
  void setThreadName(const std::string& name) {
  }


  bool createDirectory(const std::string& path) {
    return std::filesystem::create_directories(path);
  }

}