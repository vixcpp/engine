#ifndef VIX_ENGINE_FILE_REPLACEMENT_HPP
#define VIX_ENGINE_FILE_REPLACEMENT_HPP
#include <filesystem>
#include <system_error>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
namespace vix::engine::detail
{
  // Existing Engine publication semantics: replace within one filesystem,
  // never remove the final file before the replacement is ready.
  inline bool replace_file(const std::filesystem::path &from,
      const std::filesystem::path &to, std::error_code &error)
  {
#ifdef _WIN32
    if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    { error.clear(); return true; }
    error = std::error_code(static_cast<int>(GetLastError()), std::system_category());
    return false;
#else
    std::filesystem::rename(from, to, error);
    return !error;
#endif
  }
}
#endif
