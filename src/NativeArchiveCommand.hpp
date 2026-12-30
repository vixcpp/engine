#ifndef VIX_ENGINE_NATIVE_ARCHIVE_COMMAND_HPP
#define VIX_ENGINE_NATIVE_ARCHIVE_COMMAND_HPP
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace vix::engine::native::detail
{
  struct NativeArchiveCommand
  {
    std::vector<std::string> arguments;
    std::string issue;
    [[nodiscard]] bool valid() const noexcept { return issue.empty() && !arguments.empty(); }
  };
  // Pure command construction. The planner owns tool selection, fingerprints,
  // staging, machine validation and publication through its normal graph.
  inline NativeArchiveCommand make_native_archive_command(const std::filesystem::path &tool,
      const std::filesystem::path &output, const std::vector<std::filesystem::path> &objects,
      std::string_view compilerFamily, bool interprocedural = false)
  {
    NativeArchiveCommand result;
    const bool msvc = compilerFamily == "msvc";
    if (!msvc && compilerFamily != "gcc" && compilerFamily != "clang" && compilerFamily != "apple-clang")
    { result.issue = "unsupported native archive command dialect"; return result; }
    const auto validPath = [](const auto &path) {
      return path.is_absolute() && path.native().find(std::filesystem::path::value_type{}) == std::filesystem::path::string_type::npos;
    };
    if (!validPath(tool) || !validPath(output) || (msvc && objects.empty()))
    { result.issue = "native archive operation requires absolute tool/output paths and MSVC requires at least one object"; return result; }
    const auto text = [](const auto &path) { const auto bytes = path.u8string(); return std::string{bytes.begin(), bytes.end()}; };
    result.arguments = msvc ? std::vector<std::string>{text(tool), "/NOLOGO", "/OUT:" + text(output)} :
        std::vector<std::string>{text(tool), "rcs", text(output)};
    if (msvc && interprocedural) result.arguments.push_back("/LTCG");
    for (const auto &object : objects)
    {
      if (!validPath(object) || object == output)
      { result.arguments.clear(); result.issue = "native archive inputs must be absolute objects distinct from the output"; return result; }
      result.arguments.push_back(text(object));
    }
    return result;
  }
}
#endif
