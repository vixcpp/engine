#ifndef VIX_ENGINE_EXECUTABLE_LOOKUP_PUBLIC_HPP
#define VIX_ENGINE_EXECUTABLE_LOOKUP_PUBLIC_HPP
#include <filesystem>
#include <optional>
#include <string>
namespace vix::engine
{
  // Explicit Windows values use UTF-8; POSIX values retain native bytes.
  struct ExecutableSearchEnvironment
  {
    std::optional<std::string> path;
    std::optional<std::string> pathExtensions;
  };
  // Resolve using an explicit environment without consulting or mutating the
  // parent environment. Absent PATH retains the platform's existing policy.
  [[nodiscard]] std::optional<std::filesystem::path> resolve_executable_on_path(
      const std::filesystem::path &name, const std::filesystem::path &workingDirectory,
      const ExecutableSearchEnvironment &environment);
  // Preserve the selected spelling: compiler drivers may inspect argv[0].
  [[nodiscard]] std::optional<std::filesystem::path> resolve_executable_on_path(
      const std::filesystem::path &name,
      const std::filesystem::path &workingDirectory = {});
  [[nodiscard]] std::string file_time_ticks_decimal(std::filesystem::file_time_type time);
}
#endif
