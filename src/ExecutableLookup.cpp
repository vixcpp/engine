#include <vix/engine/ExecutableLookup.hpp>
#include "NativeEnvironmentValue.hpp"
#include <algorithm>
#include <string_view>
#include <vector>
#include <utility>
#ifndef _WIN32
#include <unistd.h>
#endif
namespace vix::engine
{
  namespace fs = std::filesystem;
  namespace
  {
#ifndef _WIN32
    std::string default_executable_path()
    {
      const auto length = ::confstr(_CS_PATH, nullptr, 0);
      if (length == 0) return "/bin:/usr/bin";
      std::string value(length, '\0');
      if (::confstr(_CS_PATH, value.data(), length) == 0) return "/bin:/usr/bin";
      value.resize(length - 1);
      return value;
    }
#endif

    bool executable_candidate(const fs::path &path)
    {
      std::error_code ec;
      if (!fs::is_regular_file(path, ec) || ec) return false;
#ifdef _WIN32
      return true;
#else
      return ::access(path.c_str(), X_OK) == 0;
#endif
    }

    std::vector<fs::path> executable_candidates(const fs::path &name, const ExecutableSearchEnvironment &environment)
    {
#ifdef _WIN32
      if (name.has_extension()) return {name};
      std::vector<fs::path> names;
      const std::string extensions = environment.pathExtensions.value_or(".COM;.EXE;.BAT;.CMD");
      std::size_t start = 0;
      while (start < extensions.size())
      {
        const auto end = extensions.find(';', start);
        const auto extension = extensions.substr(start, end == std::string::npos
            ? std::string::npos : end - start);
        if (!extension.empty())
        { auto candidate = name; candidate += native::detail::native_environment_path(extension); names.push_back(std::move(candidate)); }
        if (end == std::string::npos) break;
        start = end + 1;
      }
#endif
#ifndef _WIN32
      (void)environment;
      std::vector<fs::path> names{name};
#endif
      return names;
    }
  }

  std::optional<fs::path> resolve_executable_on_path(const fs::path &name, const fs::path &workingDirectory)
  {
    ExecutableSearchEnvironment environment;
    environment.path = native::detail::inherited_environment_value("PATH");
#ifdef _WIN32
    environment.pathExtensions = native::detail::inherited_environment_value("PATHEXT");
#endif
    return resolve_executable_on_path(name, workingDirectory, environment);
  }

  std::optional<fs::path> resolve_executable_on_path(const fs::path &name, const fs::path &workingDirectory,
      const ExecutableSearchEnvironment &environment)
  {
    if (name.empty() || name.native().find(fs::path::value_type{}) != fs::path::string_type::npos ||
        workingDirectory.native().find(fs::path::value_type{}) != fs::path::string_type::npos ||
        (environment.path && environment.path->find('\0') != std::string::npos) ||
        (environment.pathExtensions && environment.pathExtensions->find('\0') != std::string::npos))
      return std::nullopt;
    const auto names = executable_candidates(name, environment);
    auto selected = [&](const fs::path &directory) -> std::optional<fs::path>
    {
      for (const auto &candidateName : names)
      {
        auto candidate = directory / candidateName;
        if (candidate.is_relative() && !workingDirectory.empty()) candidate = workingDirectory / candidate;
        if (!executable_candidate(candidate)) continue;
        std::error_code ec;
        const auto absolute = fs::absolute(candidate, ec);
        if (!ec)
        {
          const auto normalized = absolute.lexically_normal();
          if (normalized == absolute) return normalized;
          // A directory symlink followed by '..' can name a different parent
          // after lexical normalization. Preserve the actual selection, and
          // never erase the final basename used by compiler driver modes.
          std::error_code parentError;
          if (fs::equivalent(absolute.parent_path(), normalized.parent_path(), parentError) && !parentError)
            return normalized;
          return absolute;
        }
      }
      return std::nullopt;
    };
    if (name.has_parent_path()) return selected({});

    const auto &path = environment.path;
#ifdef _WIN32
    if (!path) return std::nullopt;
    constexpr char separator = ';';
#else
    // execvp uses the system default search path when PATH is absent. An
    // explicitly empty PATH entry selects the current directory.
    const std::string value = path ? path.value() : default_executable_path();
    constexpr char separator = ':';
#endif
    const std::string_view entries{
#ifdef _WIN32
        path.value()
#else
        value
#endif
    };
    std::size_t start = 0;
    while (start <= entries.size())
    {
      const auto end = entries.find(separator, start);
      const auto part = entries.substr(start, end == std::string_view::npos
          ? std::string_view::npos : end - start);
      if (auto found = selected(part.empty() ? fs::path{"."} : native::detail::native_environment_path(part)))
        return found;
      if (end == std::string_view::npos) break;
      start = end + 1;
    }
    return std::nullopt;
  }

  // Preserve the full file-clock representation, including libc++'s
  // extended-width count, in cache and compiler identity material.
  std::string file_time_ticks_decimal(fs::file_time_type time)
  {
    auto ticks = time.time_since_epoch().count();
    const bool negative = ticks < 0;
    std::string result;
    do
    {
      const auto digit = ticks % 10;
      result.push_back(static_cast<char>('0' + static_cast<int>(negative ? -digit : digit)));
      ticks /= 10;
    } while (ticks != 0);
    if (negative)
      result.push_back('-');
    std::reverse(result.begin(), result.end());
    return result;
  }

  namespace detail
  {
    bool is_executable_file(const fs::path &path) { return executable_candidate(path); }
  }
}
