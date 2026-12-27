#ifndef VIX_ENGINE_NATIVE_TARGET_RESOLUTION_HPP
#define VIX_ENGINE_NATIVE_TARGET_RESOLUTION_HPP

#include <vix/engine/NativeProject.hpp>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace vix::engine::native
{
  struct TargetSelection
  {
    std::set<std::string> selected;
    std::vector<std::string> dependencyOrder;
    std::vector<std::string> issues;
    [[nodiscard]] bool valid() const noexcept { return issues.empty(); }
  };

  // Structural closure accepts interface-only graphs and explicit roots.
  // An empty root list is a valid empty closure, not a build selection.
  [[nodiscard]] TargetSelection resolve_target_closure(
      const std::vector<NativeTarget> &targets,
      const std::vector<std::string> &roots);

  // Input edges must already name local or provider-resolved target identities.
  // This function performs no package acquisition and certifies no provenance.
  [[nodiscard]] TargetSelection resolve_targets(
      const std::vector<NativeTarget> &targets,
      const std::optional<std::string> &requested = std::nullopt,
      const std::set<std::string> &defaultTargets = {});
}
#endif
