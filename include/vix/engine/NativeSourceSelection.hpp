#ifndef VIX_ENGINE_NATIVE_SOURCE_SELECTION_HPP
#define VIX_ENGINE_NATIVE_SOURCE_SELECTION_HPP
#include <vix/engine/NativePlatform.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
namespace vix::engine::native
{
  // Explicit target facts, not an inference that the host and target agree.
  // Triple predicates use Engine's existing nominal vendor equivalence, without
  // inferring CPU, OS version, ABI, Android API or WASI-environment compatibility.
  // nullopt means the condition cannot be decided from the supplied facts.
  // A known mismatching axis excludes the group even if another is unknown.
  [[nodiscard]] std::optional<bool> native_source_group_matches(
      const NativeTarget::SourceGroup &group, const NativeSourcePlatform &platform) noexcept;
  struct NativeSourceSelection
  {
    std::vector<std::string> sources;
    std::vector<std::string> issues;
    [[nodiscard]] bool valid() const noexcept { return issues.empty(); }
  };
  // Select declarations without reading source files or invoking tools.
  // Path containment, package trust and availability are separate checks.
  [[nodiscard]] NativeSourceSelection select_native_sources(
      const NativeTarget &target, const NativeSourcePlatform &platform);

  struct NativeRequirementSelection
  {
    std::optional<NativeTarget> target;
    std::vector<std::string> issues;
    [[nodiscard]] bool valid() const noexcept { return target.has_value() && issues.empty(); }
  };
  // Pure owned projection. Unknown required facts fail; conditions are never
  // guessed from paths, compilers or availability of libraries on the host.
  [[nodiscard]] NativeRequirementSelection select_native_requirements(
      const NativeTarget &target, const NativeSourcePlatform &platform,
      std::int64_t format = 2);
  // Select one imported location from known host/target facts. No filesystem
  // access, architecture inspection or provider authentication is performed.
  [[nodiscard]] NativeRequirementSelection select_native_artifact(
      const NativeTarget &target, const NativeSourcePlatform &platform);
  // Resolve optional OS/architecture predicates for one build role. The
  // returned uses are unconditional; source declarations remain unchanged.
  [[nodiscard]] NativeRequirementSelection select_native_artifact_uses(
      const NativeTarget &target, const NativeSourcePlatform &platform);
}
#endif
