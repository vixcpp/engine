#ifndef VIX_ENGINE_NATIVE_WORKSPACE_HPP
#define VIX_ENGINE_NATIVE_WORKSPACE_HPP
#include <vix/engine/NativeBuildPlanner.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <map>
#include <set>
#include <vector>
namespace vix::engine::native
{
  struct NativeWorkspaceProject
  {
    std::string member; // "." identifies the root project.
    std::filesystem::path root;
    NativeProject project;
    std::string manifestIdentity;
    std::size_t manifestBytes{0};
    // Original locator; collected root is physical. Retain both so replacing a
    // member/root alias cannot certify a build against another source tree.
    std::filesystem::path declaredRoot{};
  };

  // Owned observations from one load operation, not source authentication.
  // Package providers retain their own mandatory trust and lock policies.
  struct NativeWorkspace
  {
    std::vector<NativeWorkspaceProject> projects;
    std::vector<ResolvedNativeTarget> targets;
    // Public root names and member::target names map to safe internal IDs.
    std::map<std::string, std::string> targetIdentities;
    std::set<std::string> defaultTargets;
    std::vector<NativeConfigurationInput> configurationInputs;
  };

  template <typename T> struct NativeSourceLoadResult
  {
    std::optional<T> value;
    std::vector<ParseIssue> issues;
    bool cancelled{false};
    [[nodiscard]] bool valid() const noexcept
    { return value.has_value() && issues.empty() && !cancelled; }
  };
  using NativeWorkspaceLoadResult = NativeSourceLoadResult<NativeWorkspace>;
  using NativeProjectReadResult = NativeSourceLoadResult<NativeWorkspaceProject>;
  using NativeProjectDocumentsReadResult = NativeSourceLoadResult<std::vector<NativeWorkspaceProject>>;

  // Reads bounded root/member declarations without resolving target edges,
  // acquiring packages or requiring compilation inputs to exist. This is
  // metadata for consumers such as input watchers, not a validated build graph.
  // A missing/invalid member can retain already read declarations in value,
  // with issues and valid()==false. They may describe inputs to watch for repair;
  // they must never be executed as a successfully resolved workspace.
  [[nodiscard]] NativeProjectDocumentsReadResult read_native_project_documents(
      const std::filesystem::path &root,
      const process::ObservationOptions *observation = nullptr);


  [[nodiscard]] std::string workspace_qualified_name(std::string_view member, std::string_view name);

  // Reads one bounded document, preserving its exact byte identity and parsed
  // declarations. Does not acquire dependencies or resolve workspace members.
  [[nodiscard]] NativeProjectReadResult read_native_project(
      const std::filesystem::path &root,
      const process::ObservationOptions *observation = nullptr);

  // root must be the unmodified observation from read_native_project. Takes
  // ownership to keep its parsed data stable during member resolution.
  // An optional explicit platform selects conditional source-path checks;
  // it is caller evidence, not authentication of a compiler or target SDK.
  [[nodiscard]] NativeWorkspaceLoadResult resolve_native_workspace(NativeWorkspaceProject root,
      const process::ObservationOptions *observation = nullptr,
      const NativeSourcePlatform *platform = nullptr,
      ConditionalInputAvailability conditional = ConditionalInputAvailability::selected_platform);

  // Loads a flat, local, package-free workspace without processes or network.
  // Members must remain physically inside its root. The caller owns returned
  // models and must bind configurationInputs to any subsequent build plan.
  [[nodiscard]] NativeWorkspaceLoadResult load_native_workspace(
      const std::filesystem::path &root,
      const process::ObservationOptions *observation = nullptr,
      const NativeSourcePlatform *platform = nullptr,
      ConditionalInputAvailability conditional = ConditionalInputAvailability::selected_platform);

  // Task and publication IDs remain internal. Artifact identities and the
  // selected-target label expose source-level names to all frontends.
  void name_workspace_artifacts(NativeBuildPlan &plan, const NativeWorkspace &workspace,
      const std::optional<std::string> &requested);
}
#endif
