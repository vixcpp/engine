#ifndef VIX_ENGINE_NATIVE_IMPORTED_RUNTIME_HPP
#define VIX_ENGINE_NATIVE_IMPORTED_RUNTIME_HPP
#include <vix/engine/NativeBuildPlanner.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <vix/engine/ElfDynamicInfo.hpp>
#include <vix/engine/NativeRuntime.hpp>
namespace vix::engine::native::detail
{
  struct ImportedRuntimeLibrary
  {
    std::filesystem::path source;
    std::string sha256;
    NativeImportedRuntime declaration;
    NativeRuntimeInfo dynamic;
    std::set<std::string> directoryAliases{};
  };
  using ImportedRuntimeLibraries = std::map<std::string, ImportedRuntimeLibrary>;
  // Adapt provider-resolved SDK inputs into the same runtime graph as native
  // imports. The original build graph and public target selection stay intact.
  bool append_sdk_runtime_targets(NativeBuildPlan &plan,
      std::map<std::string, NativeTarget> &runtimeTargets, std::set<std::string> &sdkProviders,
      NativeBuildRole role, InputFingerprintSession &observations, const NativeSourcePlatform &platform);
  // No downloads, process execution or SDK directory inventory. Inspect only
  // selected declarations and their named SDK stubs; retain lookup witnesses.
  // The caller has already validated imported-source ownership.
  ImportedRuntimeLibraries inspect_imported_runtimes(NativeBuildPlan &plan,
      const std::map<std::string, const NativeTarget *> &targets,
      const std::set<std::string> &selected, NativeBuildRole role,
      InputFingerprintSession &observations, const NativeSourcePlatform &platform,
      const NativeToolchainIdentity *toolchain, std::map<std::filesystem::path, std::string> &toolObservations,
      const std::set<std::string> &sdkProviders = {},
      const std::map<std::string, std::shared_ptr<const NativePreparedLibrary>> &prepared = {});
  // Materialize the selected consumer's declared closure through the existing
  // runtime publisher, retaining inputs through process execution/publication.
  std::filesystem::path prepare_imported_runtime(NativeBuildPlan &plan,
      const std::string &consumer, const ImportedRuntimeLibraries &libraries,
      const std::map<std::string, const NativeTarget *> &targets,
      bool retainSnapshot, const NativeSourcePlatform &platform);
}
#endif
