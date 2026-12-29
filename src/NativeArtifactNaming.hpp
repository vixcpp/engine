#ifndef VIX_ENGINE_NATIVE_ARTIFACT_NAMING_HPP
#define VIX_ENGINE_NATIVE_ARTIFACT_NAMING_HPP
#include <vix/engine/NativeProject.hpp>
#include <filesystem>
#include <set>
#include <string>
#include <vector>
namespace vix::engine::native::detail
{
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
    const auto primary = root / names.primary;
    if (!destinations.insert(primary).second || !destinations.insert(primary.string() + ".vix-signature").second) return false;
    for (const auto &alias : names.aliases)
      if (!destinations.insert(root / alias).second) return false;
    return true;
  }
}
#endif
