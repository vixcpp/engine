#include <vix/engine/NativeSdkProject.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include "NativeSdkProjectProjection.hpp"
#include "NativeEnvironmentValue.hpp"
#include "NativeCompileCommand.hpp"
#include "PortableOutputPath.hpp"

#include <algorithm>
#include <set>

namespace vix::engine::native
{
  bool NativeSdkProject::has_binary_libraries() const noexcept
  {
    return std::any_of(project_.targets.begin(), project_.targets.end(),
        [](const auto &target) { return native_target_is_imported(target); });
  }

  NativeSdkProjectLoadResult load_native_sdk_project(const std::filesystem::path &prefix,
      std::map<std::string, std::string> exports, const process::ObservationOptions *observation)
  { return load_native_sdk_project(prefix, std::move(exports), {}, observation); }

  NativeSdkProjectLoadResult load_native_sdk_project(const std::filesystem::path &prefix,
      std::map<std::string, std::string> exports, const std::map<std::string, std::string> &expectedArtifacts,
      const process::ObservationOptions *observation)
  {
    NativeSdkProjectLoadResult result;
    const auto reject = [&](std::string reason) {
      result.issues.push_back("native SDK project: " + std::move(reason));
    };
    if (prefix.empty())
    { reject("an explicit SDK prefix is required"); return result; }
    if (exports.empty() || exports.size() > 256)
    { reject("exports require 1 to 256 explicit component mappings"); return result; }
    if (expectedArtifacts.size() > 65536)
    { reject("artifact identities exceed the 65536-file budget"); return result; }
    std::size_t artifactNames = 0;
    for (const auto &[file, digest] : expectedArtifacts)
    {
      if (file.size() > 4096 || file.size() > 16u * 1024u * 1024u - artifactNames ||
          detail::portable_output_path_issue(file) || digest.size() != 64 ||
          !std::all_of(digest.begin(), digest.end(), [](unsigned char byte) {
            return (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f'); }))
      { reject("artifact identities require bounded portable file names and lowercase SHA-256 values"); return result; }
      artifactNames += file.size();
    }
    for (const auto &[component, target] : exports)
      if (component.empty() || component.size() > 64 || target.empty() || target.size() > 4096 ||
          !std::all_of(component.begin(), component.end(), [](unsigned char ch) {
            return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                (ch >= '0' && ch <= '9') || ch == '_'; }))
      { reject("export components require bounded identifiers and local target names"); return result; }
    auto read = read_native_project(prefix, observation);
    if (!read.valid())
    {
      result.cancelled = read.cancelled;
      for (const auto &issue : read.issues) reject(issue.fieldPath + ": " + issue.message);
      return result;
    }
    const auto &project = read.value->project;
    if (project.format != 2 || !project.packages.empty() || !project.members.empty() ||
        !project.generators.empty() || !project.tests.empty() || !project.features.empty() ||
        !project.enabledFeatures.empty() || project.targets.empty() || project.targets.size() > 4096)
    { reject("format 2 requires 1 to 4096 imported/interface targets without packages, workspaces, generators, features or tests"); return result; }
    std::set<std::string> names;
    for (const auto &target : project.targets)
    {
      names.insert(target.name);
      if ((target.kind != TargetKind::interface_library && !native_target_is_imported(target)) ||
          target.hostTool || target.artifactRole != NativeBuildRole::target ||
          !target.sdkRequirements.empty() || !target.localUses.empty() || !target.packageUses.empty() ||
          !target.featureUses.empty() || !target.requiresFeatures.empty() || !target.artifactUses.empty() ||
          !target.pathDefinitions.empty())
      { reject("target must be an independent interface or target-role library import: " + target.name); return result; }
    }
    for (const auto &[component, target] : exports)
      if (!names.contains(target))
      { reject("export " + component + " names an unknown local target: " + target); return result; }
    // Reuse the ordinary semantic, path, cycle and locator validation. Admission
    // above excludes procedural declarations before workspace resolution.
    auto resolved = resolve_native_workspace(std::move(*read.value), observation, nullptr,
        ConditionalInputAvailability::deferred_to_native_plan);
    if (!resolved.valid())
    {
      result.cancelled = resolved.cancelled;
      for (const auto &issue : resolved.issues) reject(issue.fieldPath + ": " + issue.message);
      return result;
    }
    auto value = std::shared_ptr<NativeSdkProject>{new NativeSdkProject{}};
    auto &owner = resolved.value->projects.front();
    value->project_ = std::move(owner.project);
    value->sourceRoot_ = std::move(owner.root);
    value->declaredRoot_ = std::move(owner.declaredRoot);
    value->manifestIdentity_ = std::move(owner.manifestIdentity);
    std::string identity = "native-sdk-project-v1\n" + value->manifestIdentity_;
    for (const auto &[component, target] : exports)
      identity += "\n" + std::to_string(component.size()) + ":" + component +
          std::to_string(target.size()) + ":" + target;
    for (const auto &[file, digest] : expectedArtifacts)
      identity += "\nartifact:" + std::to_string(file.size()) + ':' + file + ':' + digest;
    value->identity_ = sha256_hex(identity);
    value->exports_ = std::move(exports);
    value->artifactDigests_ = expectedArtifacts;
    result.value = std::move(value);
    return result;
  }
}

namespace vix::engine::native::detail
{
  NativeSdkProjectProjection project_native_sdk_project(const NativeProject &project,
      const NativeSdkUsage &usage, const std::optional<std::string> &requested,
      const std::set<std::string> &roots, bool produceFinal, const NativeSourcePlatform &platform)
  {
    NativeSdkProjectProjection result;
    const auto reject = [&](std::string reason) { result.issues.push_back("native SDK project: " + std::move(reason)); };
    if (!usage.nativeProject || !usage.components.empty() || !usage.managedLibraries.empty() ||
        !usage.managedLibraryDigests.empty() || !usage.managedRuntimeNames.empty() || !usage.managedRuntimes.empty())
    { reject("native project and legacy flattened usage descriptors cannot be mixed"); return result; }
    const auto &sdk = *usage.nativeProject;
    std::error_code error;
    const auto prefix = std::filesystem::absolute(usage.prefix, error).lexically_normal();
    if (error || prefix != sdk.declared_root())
    { reject("usage prefix differs from the observed SDK source locator"); return result; }
    if (std::filesystem::canonical(prefix, error) != sdk.source_root() || error)
    { reject("SDK source locator changed after loading"); return result; }
    const auto paths = validate_native_build_paths(sdk.project(), prefix, &platform,
        ConditionalInputAvailability::deferred_to_native_plan);
    if (!paths.valid())
    {
      for (const auto &issue : paths.issues) reject(issue.subject + ": " + issue.message);
      return result;
    }
    const auto selected = native_sdk_components(project.targets, requested, roots, produceFinal);
    if (!selected.valid()) { result.issues = selected.issues; return result; }
    std::set<std::string> required(selected.components.begin(), selected.components.end());
    std::vector<std::string> sdkRoots;
    for (const auto &component : selected.components)
    {
      const auto found = sdk.exports().find(component);
      if (found == sdk.exports().end())
      { reject("selected SDK does not provide component " + component); return result; }
      sdkRoots.push_back(found->second);
    }
    const auto closure = resolve_target_closure(sdk.project().targets, sdkRoots, false);
    if (!closure.valid()) { result.issues = closure.issues; return result; }
    std::map<std::string, std::string> identities;
    for (const auto &name : closure.selected)
      identities.emplace(name, "native-sdk-" + sha256_hex(native_command_path(prefix) +
          '\n' + std::to_string(name.size()) + ':' + name));
    result.project = project;
    for (auto &target : result.project->targets)
    {
      for (const auto &requirement : target.sdkRequirements)
        if (required.contains(requirement.component))
          target.uses.push_back({requirement.visibility, identities.at(sdk.exports().at(requirement.component))});
      std::erase_if(target.sdkRequirements, [&](const auto &requirement) { return required.contains(requirement.component); });
    }
    for (const auto &declaration : sdk.project().targets)
    {
      if (!closure.selected.contains(declaration.name)) continue;
      auto projected = select_native_requirements(declaration, platform, sdk.project().format);
      if (!projected.valid()) { result.issues = std::move(projected.issues); result.project.reset(); return result; }
      auto target = std::move(*projected.target);
      target.name = identities.at(declaration.name);
      target.defaultBuild = false;
      for (auto &use : target.uses) use.target = identities.at(use.target);
      const auto relocate = [&](std::string &path) { path = native_command_path(prefix / native_environment_path(path)); };
      for (auto &group : target.includes) for (auto &path : group.paths) relocate(path);
      if (target.artifact) relocate(*target.artifact);
      for (auto &candidate : target.platformArtifacts) relocate(candidate.file);
      if (target.runtime && target.runtime->file) relocate(*target.runtime->file);
      // These inventories describe SDK publication, not compilation inputs.
      // The immutable SDK document retains them for metadata consumers.
      target.publicHeaders.clear();
      if (target.kind == TargetKind::interface_library)
      {
        if (!target.cxxStandard) target.cxxStandard = sdk.project().cxxStandard;
        if (!target.cStandard) target.cStandard = sdk.project().cStandard;
      }
      else result.binaryTargets.insert(target.name);
      result.project->targets.push_back(std::move(target));
    }
    return result;
  }
}
