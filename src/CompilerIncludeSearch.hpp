#ifndef VIX_ENGINE_COMPILER_INCLUDE_SEARCH_HPP
#define VIX_ENGINE_COMPILER_INCLUDE_SEARCH_HPP

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vix::engine::native::detail
{
  inline constexpr std::string_view compiler_include_search_schema = "compiler-include-search-evidence-v1";
  struct CompilerIncludeSearch
  {
    std::vector<std::filesystem::path> directories;
    std::vector<std::filesystem::path> ignoredDirectories;
  };

  // GCC/Clang verbose preprocessor evidence only, never arbitrary program
  // output. Lookup, authorization and observations remain with the caller.
  inline std::optional<CompilerIncludeSearch> compiler_include_search(std::string_view output)
  {
    if (output.size() > 1024 * 1024) return std::nullopt;
    CompilerIncludeSearch result;
    bool includes = false, complete = false;
    const auto path = [](std::string_view value) -> std::optional<std::filesystem::path> {
      if (value.empty() || value.size() > 4096) return std::nullopt;
      for (const char c : value)
      {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 32 || byte == 127) return std::nullopt;
      }
      try { return std::filesystem::path{std::u8string{value.begin(), value.end()}}; }
      catch (const std::filesystem::filesystem_error &) { return std::nullopt; }
    };
    for (std::size_t begin = 0; begin < output.size();)
    {
      const auto end = output.find('\n', begin);
      auto line = output.substr(begin, end == output.npos ? output.size() - begin : end - begin);
      if (line.ends_with('\r')) line.remove_suffix(1);
      constexpr std::string_view missing = "ignoring nonexistent directory \"";
      if (line.starts_with(missing))
      {
        line.remove_prefix(missing.size());
        if (!line.ends_with('"') || result.ignoredDirectories.size() >= 64) return std::nullopt;
        line.remove_suffix(1);
        const auto directory = path(line);
        if (!directory) return std::nullopt;
        result.ignoredDirectories.push_back(*directory);
      }
      else if (line == "#include <...> search starts here:" || line == "#include \"...\" search starts here:") includes = true;
      else if (line == "End of search list.") { complete = includes; includes = false; }
      else if (includes && !line.empty() && line.front() == ' ')
      {
        line.remove_prefix(1);
        if (line.ends_with(" (framework directory)")) line.remove_suffix(std::string_view{" (framework directory)"}.size());
        if (result.directories.size() >= 63) return std::nullopt;
        const auto directory = path(line);
        if (!directory) return std::nullopt;
        result.directories.push_back(*directory);
      }
      if (end == output.npos) break;
      begin = end + 1;
    }
    if (!complete || includes) return std::nullopt;
    return result;
  }
}
#endif
