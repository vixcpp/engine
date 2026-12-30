#ifndef VIX_ENGINE_NATIVE_GENERATION_HPP
#define VIX_ENGINE_NATIVE_GENERATION_HPP
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include <map>
namespace vix::engine::native
{
  struct ResolvedNativeGenerator
  {
    NativeBuildRole role{NativeBuildRole::target};
    std::filesystem::path sourceRoot;
    NativeGenerator declaration;
    std::string hostTarget; // Graph target identity, never a target executable path.
    std::vector<std::string> dependencies; // Resolved generator node identities.
  };
  struct NativeGenerationPlan
  {
    std::vector<ResolvedNativeTarget> targets;
    std::map<std::string, ResolvedNativeGenerator> generators;
    std::map<std::string, std::string> targetNodes;
    std::map<std::string, std::string> hostNodes;
    // Role-specific target node -> local producer name -> generator node.
    std::map<std::string, std::map<std::string, std::string>> targetGenerators;
    std::map<std::string, std::vector<std::string>> dependencies;
    TargetSelection selection;
    [[nodiscard]] bool valid() const noexcept { return selection.valid(); }
  };
  // Resolve the combined producer/consumer graph using the ordinary target
  // closure implementation. This does not execute generators or build tools.
  [[nodiscard]] NativeGenerationPlan plan_native_generation(
      const NativeProject &project, const std::vector<ResolvedNativeTarget> &graph,
      const std::filesystem::path &projectRoot,
      const std::optional<std::string> &requested = std::nullopt,
      const std::set<std::string> &defaultTargets = {});

  [[nodiscard]] NativeGenerationPlan plan_native_generation(
      const NativeProject &project, const std::vector<ResolvedNativeTarget> &graph,
      const std::filesystem::path &projectRoot, const std::optional<std::string> &requested,
      const std::set<std::string> &defaultTargets, bool materializeTargetArtifacts);
  [[nodiscard]] NativeGenerationPlan plan_native_generation(
      const NativeProject &project, const std::vector<ResolvedNativeTarget> &graph,
      const std::filesystem::path &projectRoot, const std::optional<std::string> &requested,
      const std::set<std::string> &defaultTargets, bool materializeTargetArtifacts,
      const NativeSourcePlatform *targetPlatform);

  [[nodiscard]] bool has_native_generation(const NativeProject &project) noexcept;
  // Pure declaration validation: no source reads, process execution or package
  // acquisition. Workspace host-target references are resolved by the workspace.
  [[nodiscard]] ProjectValidationResult validate_native_generation_declarations(const NativeProject &project);
}
#endif
