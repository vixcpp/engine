#ifndef VIX_ENGINE_NATIVE_TARGET_RESOLUTION_HPP
#define VIX_ENGINE_NATIVE_TARGET_RESOLUTION_HPP

#include <vix/engine/NativeProject.hpp>
#include <vix/engine/NativeBuildGraph.hpp>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace vix::engine::native
{
  struct NativeSourcePlatform;
  struct NativeTargetBindings
  {
    std::vector<NativeTarget> targets;
    std::vector<std::string> issues;
    [[nodiscard]] bool valid() const noexcept { return issues.empty(); }
  };
  // Bind provider-owned target identities and availability references. Returned
  // paths remain owner-relative. This neither plans tasks nor authenticates a
  // provider; mandatory acquisition/trust checks precede this projection.
  [[nodiscard]] NativeTargetBindings resolve_native_target_bindings(
      const std::vector<ResolvedNativeTarget> &graph);
  struct TargetSelection
  {
    std::set<std::string> selected;
    std::vector<std::string> dependencyOrder;
    std::vector<std::string> issues;
    [[nodiscard]] bool valid() const noexcept { return issues.empty(); }
  };

  struct NativeSdkSelection
  {
    std::vector<std::string> components;
    std::vector<std::string> issues;
    [[nodiscard]] bool valid() const noexcept { return issues.empty(); }
  };
  // Select provider requirements for the requested operation. Intermediate
  // emission needs the compiled roots' own and inherited compile requirements;
  // it does not require private SDKs of dependencies whose artifacts are unused.
  // Input targets must already have platform/feature/provider edges resolved.
  // No SDK acquisition, filesystem access or provenance validation occurs here.
  [[nodiscard]] NativeSdkSelection native_sdk_components(
      const std::vector<NativeTarget> &targets,
      const std::optional<std::string> &requested = std::nullopt,
      const std::set<std::string> &defaultTargets = {}, bool produceFinal = true);

  [[nodiscard]] NativeLanguage source_language(const NativeTarget &target, std::string_view source);
  struct NativeSourceLanguages
  {
    bool c{false};
    bool cxx{false};
    std::vector<std::string> issues;
    // A selected executable/shared-library operation requires a target runtime;
    // producing a self-contained archive or compiler intermediates does not.
    bool linkRequired{false};
    [[nodiscard]] bool valid() const noexcept { return issues.empty(); }
  };
  // Inspect the selected closure, including provider-resolved local targets.
  // This observes declarations only; it neither reads nor authenticates sources.
  [[nodiscard]] NativeSourceLanguages native_source_languages(const NativeProject &project,
      const std::vector<ResolvedNativeTarget> &resolved,
      const std::optional<std::string> &requested = std::nullopt,
      const std::set<std::string> &defaultTargets = {},
      bool compileSelectedOnly = false, const NativeSourcePlatform *targetPlatform = nullptr);

  // Structural closure accepts interface-only graphs and explicit roots.
  // An empty root list is a valid empty closure, not a build selection.
  [[nodiscard]] TargetSelection resolve_target_closure(
      const std::vector<NativeTarget> &targets,
      const std::vector<std::string> &roots);

  // Explicit stage selection: omit artifact availability edges for
  // intermediate compiler outputs while retaining ordinary usage dependencies.
  [[nodiscard]] TargetSelection resolve_target_closure(const std::vector<NativeTarget> &targets,
      const std::vector<std::string> &roots, bool includeArtifactReferences);

  // Input edges must already name local or provider-resolved target identities.
  // This function performs no package acquisition and certifies no provenance.
  [[nodiscard]] TargetSelection resolve_targets(
      const std::vector<NativeTarget> &targets,
      const std::optional<std::string> &requested = std::nullopt,
      const std::set<std::string> &defaultTargets = {});
  [[nodiscard]] TargetSelection resolve_targets(const std::vector<NativeTarget> &targets,
      const std::optional<std::string> &requested, const std::set<std::string> &defaultTargets,
      bool includeArtifactReferences);
}
#endif
