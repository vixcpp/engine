#ifndef VIX_ENGINE_FILE_REPLACEMENT_HPP
#define VIX_ENGINE_FILE_REPLACEMENT_HPP
#include <filesystem>
#include <system_error>
#include <cerrno>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif
namespace vix::engine::detail
{
  // Retire a declared artifact slot without ever removing a directory, even
  // if its type changes after admission. Absence is already the desired state.
  inline bool retire_artifact_file(const std::filesystem::path &path, std::error_code &error)
  {
    if (path.empty() || path.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos)
    { error = std::make_error_code(std::errc::invalid_argument); return false; }
#ifdef _WIN32
    if (DeleteFileW(path.c_str())) { error.clear(); return true; }
    const auto status = GetLastError();
    if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) { error.clear(); return true; }
    error = std::error_code(static_cast<int>(status), std::system_category());
#else
    if (::unlink(path.c_str()) == 0 || errno == ENOENT) { error.clear(); return true; }
    error = std::error_code(errno, std::generic_category());
#endif
    return false;
  }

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
