#ifndef VIX_ENGINE_NATIVE_PREPARED_LIBRARY_PROJECTION_HPP
#define VIX_ENGINE_NATIVE_PREPARED_LIBRARY_PROJECTION_HPP
#include <vix/engine/NativePreparedLibrary.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include "NativeCompileCommand.hpp"
#include <algorithm>

namespace vix::engine::native::detail
{
  // This is an internal execution view, after validating the unchanged source
  // declarations. It retains their public requirements and static LTO linkage
  // policy; it does not reinterpret a public manifest as a prebuilt import.
  inline bool project_prepared_native_library(const ResolvedNativeTarget &entry,
      NativeTarget &target, std::string_view profile, SanitizerMode diagnosticMode,
      const NativeToolchainIdentity *tools, const NativeToolchainIdentity *cTools,
      const std::optional<NativeSdkUsage> &usage, const NativeToolchainEnvironment *environment,
      std::vector<std::string> &issues)
  {
    if (!entry.preparedLibrary) return true;
    const auto &data = entry.preparedLibrary->data();
    const auto fail = [&](std::string reason) {
      issues.push_back("prepared native library " + entry.buildName + ": " + std::move(reason)); return false;
    };
    if (data.sourceRoot.lexically_normal() != entry.sourceRoot.lexically_normal() ||
        data.localName != entry.localName || data.artifact.kind != entry.target.kind ||
        native_target_is_imported(entry.target) ||
        (target.kind != TargetKind::static_library && target.kind != TargetKind::shared_library))
      return fail("publication does not belong to this source target");
    if (data.profile != profile || data.diagnosticMode != diagnosticMode || data.artifact.role != NativeBuildRole::target)
      return fail("publication profile, sanitizer or host/target role differs");
    const auto *selected = tools && tools->compilerPath == data.toolchain.compilerPath ? tools :
        cTools && cTools->compilerPath == data.toolchain.compilerPath ? cTools : nullptr;
    if (!selected || !tools || selected->dataLayout != data.toolchain.dataLayout ||
        selected->compilerFamily != data.toolchain.compilerFamily ||
        selected->compilerVersion != data.toolchain.compilerVersion ||
        selected->executableContentIdentity != data.toolchain.executableContentIdentity ||
        selected->predefinedMacrosIdentity != data.toolchain.predefinedMacrosIdentity ||
        selected->compilerProgramsIdentity != data.toolchain.compilerProgramsIdentity ||
        !native_compiler_targets_equivalent(selected->compilerTarget, data.toolchain.compilerTarget) ||
        selected->sysroot != data.toolchain.sysroot || selected->observedSysroot != data.toolchain.observedSysroot ||
        selected->resolvedSysroot != data.toolchain.resolvedSysroot ||
        (data.language == NativeLanguage::cxx && (selected->cxxStandardLibrary != data.toolchain.cxxStandardLibrary ||
            selected->libstdcxxAbi != data.toolchain.libstdcxxAbi)))
      return fail("publication requires matching observed compilers, target layout, SDK and C++ runtime");
    if (data.inputs.empty() || !data.linkFile.is_absolute() || !data.artifact.path.is_absolute())
      return fail("publication lacks owned input observations or absolute artifact locators");
    const auto closed = environment ? std::optional{environment->identity()} : std::nullopt;
    if (closed != data.closedEnvironmentIdentity)
      return fail("closed target-tool environment differs");
    if (data.sdkUsage)
    {
      const auto &sdk = *data.sdkUsage;
      if (!usage || usage->prefix != sdk.prefix || usage->distribution != sdk.distribution ||
          usage->fingerprint != sdk.fingerprint || usage->libstdcxxAbi != sdk.libstdcxxAbi ||
          usage->targetPlatform != sdk.targetPlatform || usage->compilerTarget != sdk.compilerTarget ||
          usage->cxxStandardLibrary != sdk.cxxStandardLibrary)
        return fail("publication requires the same resolved SDK identity and target facts");
      // A consumer may require additional components. Every producer-used
      // descriptor must remain identical, including ordered options/edges and
      // physical locators; a provider fingerprint alone is insufficient.
      const auto contains = [](const auto &available, const auto &required) {
        return std::all_of(required.begin(), required.end(), [&](const auto &requirement) {
          const auto found = available.find(requirement.first);
          return found != available.end() && found->second == requirement.second;
        });
      };
      if (!contains(usage->components, sdk.components) || !contains(usage->managedLibraries, sdk.managedLibraries) ||
          !contains(usage->managedRuntimeNames, sdk.managedRuntimeNames) || !contains(usage->managedLibraryDigests, sdk.managedLibraryDigests) ||
          !contains(usage->managedRuntimes, sdk.managedRuntimes))
        return fail("publication SDK usage requirements differ");
    }
    target.sources.clear(); target.sourceGroups.clear(); target.configuredSources.clear();
    target.configuredHeaders.clear(); target.generatedSources.clear(); target.generatedIncludes.clear(); target.generatorUses.clear();
    target.artifact = native_command_path(data.linkFile); target.platformArtifacts.clear();
    target.language = data.language; target.runtime = data.runtime; target.artifactRole = data.artifact.role;
    target.outputName.reset(); target.libraryPrefix.reset(); target.sharedVersion.reset();
    target.includes.insert(target.includes.end(), data.generatedIncludes.begin(), data.generatedIncludes.end());
    return true;
  }
}
#endif
