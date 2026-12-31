#ifndef VIX_ENGINE_NATIVE_RUNTIME_NAMES_HPP
#define VIX_ENGINE_NATIVE_RUNTIME_NAMES_HPP
#include <vix/engine/NativePlatform.hpp>
#include <optional>
#include <initializer_list>
#include <string>
#include <string_view>
namespace vix::engine::native::detail
{
  inline std::string runtime_key(std::string name, const NativeSourcePlatform &platform)
  {
    if (platform.operatingSystem == NativeOperatingSystem::windows)
      for (auto &value : name) if (value >= 'A' && value <= 'Z') value = static_cast<char>(value - 'A' + 'a');
    return name;
  }
  inline std::optional<std::string> dependency_key(std::string_view name, const NativeSourcePlatform &platform)
  {
    if (platform.operatingSystem == NativeOperatingSystem::macos)
      for (const auto prefix : {"@rpath/", "@loader_path/", "/usr/lib/"})
        if (name.starts_with(prefix)) { name.remove_prefix(std::string_view{prefix}.size()); break; }
    if (name.empty() || name.find_first_of("/\\:") != name.npos) return std::nullopt;
    return runtime_key(std::string{name}, platform);
  }
}
#endif
