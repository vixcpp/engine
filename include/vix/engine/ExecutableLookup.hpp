#ifndef VIX_ENGINE_EXECUTABLE_LOOKUP_PUBLIC_HPP
#define VIX_ENGINE_EXECUTABLE_LOOKUP_PUBLIC_HPP
#include <filesystem>
#include <optional>
#include <string>
namespace vix::engine
{
  // Preserve the selected spelling: compiler drivers may inspect argv[0].
  [[nodiscard]] std::optional<std::filesystem::path> resolve_executable_on_path(
      const std::filesystem::path &name,
      const std::filesystem::path &workingDirectory = {});
  [[nodiscard]] std::string file_time_ticks_decimal(std::filesystem::file_time_type time);
}
#endif
