#include <vix/engine/NativeUsage.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/NativeSdkProject.hpp>
#include "NativeSystemRequirements.hpp"
#include <algorithm>
namespace vix::engine::native
{
  std::optional<SystemRequirement> native_sdk_system_requirement(std::string_view name)
  {
    return parse_native_system_requirement(name == "Threads::Threads" ? "threads" : name,
        UsageVisibility::interface_);
  }
  std::string native_sdk_system_requirement_issue(std::string_view name,
      NativeOperatingSystem platform, bool msvc)
  {
    const auto requirement = native_sdk_system_requirement(name);
    if (!requirement) return "unsupported resolved SDK system requirement: " + std::string{name};
    if (requirement->kind == SystemRequirementKind::threads && platform == NativeOperatingSystem::wasi)
      return "SDK thread requirements need a qualified WASI thread runtime; this backend does not provide one";
    return detail::native_system_requirement_issue(requirement->kind, platform, msvc);
  }
  std::string native_sdk_target_issue(const NativeSdkUsage &usage, const NativeSourcePlatform &target,
      const NativeToolchainIdentity *toolchain)
  {
    const auto &declared = usage.targetPlatform;
    const auto host = native_host_source_platform();
    if (usage.nativeProject && usage.nativeProject->has_binary_libraries() &&
        (!declared.operatingSystem || !declared.architecture || usage.compilerTarget.empty() ||
            usage.cxxStandardLibrary.empty() || (usage.cxxStandardLibrary == "libstdc++" &&
              usage.libstdcxxAbi != "0" && usage.libstdcxxAbi != "1")))
      return "compiled native SDK projects require explicit target, C++ standard-library and applicable ABI facts";
    if (declared.operatingSystem.has_value() != declared.architecture.has_value())
      return "resolved SDK target metadata requires both operating system and architecture";
    if (!target.operatingSystem || !target.architecture)
      return "resolved SDK usage requires a known target operating system and architecture";
    if (!declared.operatingSystem)
    {
      if (target.operatingSystem != host.operatingSystem || target.architecture != host.architecture)
        return "cross-target SDK usage requires target-aware SDK metadata; legacy providers are host-only";
    }
    else if (declared.operatingSystem != target.operatingSystem || declared.architecture != target.architecture)
      return "resolved SDK operating system or architecture contradicts the selected target";
    if (usage.compilerTarget.size() > 4096 || usage.cxxStandardLibrary.size() > 64)
      return "resolved SDK target metadata exceeds its bounded identity limits";
    if (!usage.compilerTarget.empty())
    {
      const auto platform = native_source_platform_from_compiler_target(usage.compilerTarget);
      if (platform.operatingSystem != target.operatingSystem || platform.architecture != target.architecture)
        return "resolved SDK compiler target contradicts its target metadata";
      if (!toolchain || !native_compiler_targets_equivalent(usage.compilerTarget, toolchain->compilerTarget))
        return "resolved SDK compiler target requires the same target, ABI and declared OS/API version as the selected toolchain";
    }
    const bool binary = (usage.nativeProject && usage.nativeProject->has_binary_libraries()) ||
        !usage.managedLibraries.empty() || std::any_of(usage.components.begin(), usage.components.end(),
        [](const auto &entry) { return entry.second.kind != "interface"; });
    if (binary && usage.cxxStandardLibrary.empty() &&
        (target.operatingSystem != host.operatingSystem || target.architecture != host.architecture))
      return "cross-target compiled SDK usage requires declared C++ standard-library facts";
    if (!usage.cxxStandardLibrary.empty())
    {
      if (usage.cxxStandardLibrary != "libstdc++" && usage.cxxStandardLibrary != "libc++" && usage.cxxStandardLibrary != "msvc-stl")
        return "resolved SDK C++ standard library is unsupported";
      if (toolchain && toolchain->cxxStandardLibrary != usage.cxxStandardLibrary &&
          (binary || (!toolchain->cxxStandardLibrary.empty() && toolchain->cxxStandardLibrary != "unknown")))
        return "resolved SDK C++ standard library contradicts the observed toolchain";
      if (!toolchain && binary) return "resolved compiled SDK usage requires observed C++ standard-library facts";
    }
    return {};
  }
  std::string native_sdk_target_identity(const NativeSdkUsage &usage)
  {
    const auto project = usage.nativeProject ? "\nnative-sdk-project:" + usage.nativeProject->identity() : std::string{};
    if (!usage.targetPlatform.operatingSystem && !usage.targetPlatform.architecture &&
        usage.compilerTarget.empty() && usage.cxxStandardLibrary.empty()) return project;
    const auto os = usage.targetPlatform.operatingSystem ? to_string(*usage.targetPlatform.operatingSystem) : std::string_view{"unknown"};
    const auto arch = usage.targetPlatform.architecture ? to_string(*usage.targetPlatform.architecture) : std::string_view{"unknown"};
    return "native-sdk-target-v1:" + std::string{os} + ':' + std::string{arch} + ':' +
        std::to_string(usage.compilerTarget.size()) + ':' + usage.compilerTarget + ':' +
        std::to_string(usage.cxxStandardLibrary.size()) + ':' + usage.cxxStandardLibrary + project;
  }
}
