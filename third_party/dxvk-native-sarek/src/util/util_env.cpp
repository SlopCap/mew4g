#include <array>
#include <filesystem>
#include <numeric>

#ifdef __linux__
#include <unistd.h>
#include <limits.h>
#include <sys/prctl.h>
#endif

#include "util_env.h"
#include "util_mew4g.h"

#include "./com/com_include.h"

namespace dxvk::env {

  std::string getExeName() {
    if (!mew4g::exeName().empty())
      return mew4g::exeName();

    const std::string& fullPath = mew4g::exePath();
    auto n = fullPath.find_last_of("/\\");

    return (n != std::string::npos)
      ? fullPath.substr(n + 1)
      : fullPath;
  }


  std::string getExePath() {
    return mew4g::exePath();
  }
  
  
  void setThreadName(const std::string& name) {
#ifdef _WIN32
    using SetThreadDescriptionProc = HRESULT (WINAPI *) (HANDLE, PCWSTR);

    static auto proc = reinterpret_cast<SetThreadDescriptionProc>(
      ::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription"));

    if (proc != nullptr) {
      auto wideName = std::vector<WCHAR>(name.length() + 1);
      str::tows(name.c_str(), wideName.data(), wideName.size());
      (*proc)(::GetCurrentThread(), wideName.data());
    }
#else
    std::array<char, 16> posixName = {};
    dxvk::str::strlcpy(posixName.data(), name.c_str(), 16);
    ::prctl(PR_SET_NAME, posixName.data(), 0, 0, 0);
#endif
  }


  bool createDirectory(const std::string& path) {
#ifdef _WIN32
    WCHAR widePath[MAX_PATH];
    str::tows(path.c_str(), widePath);
    return !!CreateDirectoryW(widePath, nullptr);
#else
    return std::filesystem::is_directory(path) || std::filesystem::create_directories(path);
#endif
  }
  
}
