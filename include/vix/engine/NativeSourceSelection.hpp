#ifndef VIX_ENGINE_NATIVE_SOURCE_SELECTION_HPP
#define VIX_ENGINE_NATIVE_SOURCE_SELECTION_HPP
#include <vix/engine/NativeProject.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
namespace vix::engine::native
{
  // Explicit target facts, not an inference that the host and target agree.
  struct NativeSourcePlatform
  {
    std::optional<NativeOperatingSystem> operatingSystem;
    std::optional<NativeArchitecture> architecture;
  };
  // Host convenience for the currently host-only native build path. Analysis
  // tools and future cross toolchains supply their target facts explicitly.
  [[nodiscard]] NativeSourcePlatform native_host_source_platform();
  // Decode Engine's architecture-OS[-ABI] identity, not a compiler triple.
  [[nodiscard]] NativeSourcePlatform native_source_platform_from_identity(std::string_view identity);
  [[nodiscard]] std::optional<NativeOperatingSystem> parse_native_operating_system(std::string_view value) noexcept;
  [[nodiscard]] std::optional<NativeArchitecture> parse_native_architecture(std::string_view value) noexcept;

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
}
#endif
