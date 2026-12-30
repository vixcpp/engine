#ifndef VIX_ENGINE_NATIVE_ARTIFACT_NAMING_HPP
#define VIX_ENGINE_NATIVE_ARTIFACT_NAMING_HPP
#include <vix/engine/NativeProject.hpp>
#include <filesystem>
#include <charconv>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>
namespace vix::engine::native::detail
{
  inline std::optional<std::uint32_t> native_apple_library_version(std::string_view text)
  {
    std::uint32_t packed = 0;
    for (unsigned index = 0; index < 3; ++index)
    {
      const auto dot = text.find('.'); const auto part = text.substr(0, dot);
      if (part.empty() || (part.size() > 1 && part.front() == '0')) return std::nullopt;
      std::uint32_t value = 0;
      const auto parsed = std::from_chars(part.data(), part.data() + part.size(), value);
      if (parsed.ec != std::errc{} || parsed.ptr != part.data() + part.size() || value > (index == 0 ? 65535u : 255u)) return std::nullopt;
      packed |= value << (index == 0 ? 16 : index == 1 ? 8 : 0);
      if (dot == text.npos) return packed;
      text.remove_prefix(dot + 1);
    }
    return std::nullopt;
  }

  struct NativeArtifactNames
  {
    std::string primary;
    std::string runtime;
    std::vector<std::string> aliases;
  };
  // ELF naming policy of the current Linux backend. Other formats must supply
  // their own naming/runtime contract rather than receiving GNU suffixes.
  inline NativeArtifactNames linux_native_artifact_names(const NativeTarget &target, std::string_view resolvedName = {})
  {
    NativeArtifactNames names;
    names.primary = target.outputName ? *target.outputName : std::string{resolvedName.empty() ? std::string_view{target.name} : resolvedName};
    if (target.kind == TargetKind::static_library || target.kind == TargetKind::shared_library)
      names.primary = target.libraryPrefix.value_or("lib") + names.primary +
          (target.kind == TargetKind::static_library ? ".a" : ".so");
    names.runtime = names.primary;
    if (target.kind == TargetKind::shared_library && target.sharedVersion)
    {
      const auto base = names.primary;
      names.primary += "." + target.sharedVersion->version;
      names.runtime += "." + target.sharedVersion->abi;
      if (names.runtime != names.primary) names.aliases.push_back(names.runtime);
      if (base != names.primary) names.aliases.push_back(base);
    }
    return names;
  }

  inline NativeArtifactNames native_artifact_names(const NativeTarget &target, NativeOperatingSystem platform, std::string_view resolvedName = {})
  {
    if (platform == NativeOperatingSystem::windows)
    {
      auto stem = target.outputName.value_or(std::string{resolvedName.empty() ? std::string_view{target.name} : resolvedName});
      if (target.kind != TargetKind::executable) stem = target.libraryPrefix.value_or("") + stem;
      const auto suffix = target.kind == TargetKind::static_library ? ".lib" : target.kind == TargetKind::shared_library ? ".dll" : ".exe";
      return {stem + suffix, stem + suffix, {}};
    }
    if (platform == NativeOperatingSystem::macos && target.kind == TargetKind::shared_library)
    {
      const auto stem = target.libraryPrefix.value_or("lib") +
          target.outputName.value_or(std::string{resolvedName.empty() ? std::string_view{target.name} : resolvedName});
      NativeArtifactNames names{stem + ".dylib", stem + ".dylib", {}};
      if (target.sharedVersion)
      {
        names.primary = stem + "." + target.sharedVersion->version + ".dylib";
        names.runtime = stem + "." + target.sharedVersion->abi + ".dylib";
        if (names.runtime != names.primary) names.aliases.push_back(names.runtime);
        if (stem + ".dylib" != names.primary) names.aliases.push_back(stem + ".dylib");
      }
      return names;
    }
    auto names = linux_native_artifact_names(target, resolvedName);
    if (platform == NativeOperatingSystem::wasi && target.kind == TargetKind::executable)
    { names.primary += ".wasm"; names.runtime = names.primary; }
    return names;
  }

  // Reserve one producer's primary file, receipt and all aliases in a context.
  // A caller aborts its admission transaction if any reservation conflicts.
  inline bool reserve_native_artifact_names(const NativeArtifactNames &names,
      const std::filesystem::path &root, std::set<std::filesystem::path> &destinations)
  {
    const auto nativePath = [](const std::string &value) { return std::filesystem::path{std::u8string{value.begin(), value.end()}}; };
    const auto primary = root / nativePath(names.primary);
    if (!destinations.insert(primary).second || !destinations.insert(std::filesystem::path{primary}.concat(".vix-signature")).second) return false;
    for (const auto &alias : names.aliases)
      if (!destinations.insert(root / nativePath(alias)).second) return false;
    return true;
  }
}
#endif
