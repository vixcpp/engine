#include <vix/engine/NativeWorkspace.hpp>
#include "PhysicalPath.hpp"
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/NativeFeatures.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/ContentHash.hpp>
#include <algorithm>
#include <array>
#include <fstream>
#include <unordered_set>
#include <utility>
namespace vix::engine::native
{
  namespace fs = std::filesystem;
  namespace
  {
    constexpr std::size_t manifestLimit = 16 * 1024 * 1024;
    constexpr std::size_t totalManifestLimit = 64 * 1024 * 1024;
    constexpr std::size_t memberLimit = 4096;
    constexpr std::size_t targetLimit = 100000;
    constexpr std::size_t edgeLimit = 1000000;

    fs::path manifest_path(std::string_view utf8)
    {
      std::u8string bytes;
      bytes.reserve(utf8.size());
      for (const char byte : utf8) bytes.push_back(static_cast<char8_t>(static_cast<unsigned char>(byte)));
      return fs::path{bytes};
    }
    std::string source_name(const fs::path &path)
    {
      const auto bytes = path.generic_u8string();
      return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
    }

    bool stopped(const process::ObservationOptions *observation)
    {
      return observation && ((observation->stopRequested && observation->stopRequested->load()) ||
          (observation->pollStop && observation->pollStop(observation->stopContext)));
    }
    template <typename T> void fail(NativeSourceLoadResult<T> &result, std::string field, std::string message,
        const fs::path &source, ParseErrorCode code = ParseErrorCode::invalid_value)
    {
      result.issues.push_back({code, std::move(field), std::move(message),
          ManifestLocation{source_name(source), std::nullopt, std::nullopt}});
    }
    template <typename T> std::optional<NativeWorkspaceProject> read_project(const fs::path &root, std::string member,
        NativeSourceLoadResult<T> &result, const process::ObservationOptions *observation)
    {
      if (stopped(observation)) { result.cancelled = true; return std::nullopt; }
      const auto manifest = root / "vix.toml";
      std::error_code error;
      if (!fs::is_regular_file(manifest, error) || error)
      { fail(result, "", "native project manifest is not a regular file: " + source_name(manifest), manifest, ParseErrorCode::io_error); return std::nullopt; }
      std::ifstream input(manifest, std::ios::binary);
      std::string text;
      std::array<char, 8192> buffer{};
      while (input.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) || input.gcount())
      {
        if (stopped(observation)) { result.cancelled = true; return std::nullopt; }
        const auto count = static_cast<std::size_t>(input.gcount());
        if (count > manifestLimit - text.size())
        { fail(result, "", "native project manifest exceeds the 16 MiB limit", manifest); return std::nullopt; }
        text.append(buffer.data(), count);
      }
      if (input.bad() || !input.eof())
      { fail(result, "", "cannot read native project manifest: " + source_name(manifest), manifest, ParseErrorCode::io_error); return std::nullopt; }
      auto parsed = parse_native_manifest_text(text, source_name(manifest));
      if (!parsed.valid()) { result.issues = std::move(parsed.issues); return std::nullopt; }
      return NativeWorkspaceProject{std::move(member), root, std::move(*parsed.value), sha256_hex(text), text.size(), root};
    }

    bool inside_root(const fs::path &member, const fs::path &root)
    {
      return vix::engine::detail::physical_relative_locator(member, root).has_value();
    }
  }

  std::string workspace_qualified_name(std::string_view member, std::string_view name)
  { return member == "." ? std::string{name} : std::string{member} + "::" + std::string{name}; }

  namespace
  {
    NativeProjectDocumentsReadResult collect_documents(NativeWorkspaceProject root,
        const process::ObservationOptions *observation,
        const std::set<std::string> *selectedMembers = nullptr)
    {
      NativeProjectDocumentsReadResult result;
      if (stopped(observation)) { result.cancelled = true; return result; }
      std::error_code error;
      root.declaredRoot = fs::absolute(root.root, error).lexically_normal();
      if (error)
      { fail(result, "", "workspace root is not an accessible directory", root.root); return result; }
      root.root = fs::canonical(root.root, error);
      if (error || !fs::is_directory(root.root, error) || error)
      { fail(result, "", "workspace root is not an accessible directory", root.root); return result; }
      if (root.project.members.size() > memberLimit || root.manifestBytes > totalManifestLimit)
      { fail(result, "workspace.members", "workspace exceeds its loading budget", root.root / "vix.toml"); return result; }
      const auto rootConstraints = validate_native_workspace_members(root.project);
      if (!rootConstraints.valid())
      { fail(result, rootConstraints.issues.front().subject, rootConstraints.issues.front().message, root.root / "vix.toml"); return result; }
      result.value.emplace();
      auto &projects = *result.value;
      projects.reserve(root.project.members.size() + 1);
      projects.push_back(std::move(root));
      std::size_t manifestBytes = projects[0].manifestBytes;
      // reserve() above keeps this document reference stable while adding members.
      const auto &rootProject = projects[0];
      for (const auto &member : rootProject.project.members)
      {
        if (stopped(observation)) { result.cancelled = true; return result; }
        const auto normalized = normalize_project_relative_path(member.path);
        if (normalized.empty())
        { fail(result, "workspace.members", "invalid workspace member path", rootProject.root / "vix.toml"); return result; }
        if (selectedMembers && !selectedMembers->contains(member.name))
        {
          // An inactive component need not exist or have a readable manifest,
          // but it cannot use a symlink to escape the workspace boundary.
          const auto inactiveRoot = fs::weakly_canonical(rootProject.root / manifest_path(normalized), error);
          if (error)
          { fail(result, "workspace.members", "cannot resolve inactive workspace member path: " + member.name, rootProject.root / "vix.toml"); return result; }
          std::error_code aliasError;
          if (!inside_root(inactiveRoot, rootProject.root) || fs::equivalent(inactiveRoot, rootProject.root, aliasError))
          { fail(result, "workspace.members", "inactive workspace member resolves outside the workspace root or to the root itself", rootProject.root / "vix.toml"); return result; }
          continue;
        }
        auto memberRoot = fs::canonical(rootProject.root / manifest_path(normalized), error);
        if (error || !fs::is_directory(memberRoot, error) || error)
        { fail(result, "workspace.members", "workspace member directory is unavailable: " + member.name, rootProject.root / "vix.toml", ParseErrorCode::io_error); return result; }
        if (!inside_root(memberRoot, rootProject.root))
        { fail(result, "workspace.members", "workspace member resolves outside the workspace root", rootProject.root / "vix.toml"); return result; }
        if (fs::equivalent(memberRoot, rootProject.root, error) || error)
        { fail(result, "workspace.members", "workspace member resolves to the workspace root", rootProject.root / "vix.toml"); return result; }
        auto project = read_project(memberRoot, member.name, result, observation);
        if (!project) return result;
        project->declaredRoot = (rootProject.declaredRoot / manifest_path(normalized)).lexically_normal();
        if (!project->project.members.empty())
        { fail(result, "workspace", "nested workspace declarations are not supported", memberRoot / "vix.toml"); return result; }
        if (project->manifestBytes > totalManifestLimit - manifestBytes)
        { fail(result, "workspace.members", "workspace manifests exceed the 64 MiB loading budget", rootProject.root / "vix.toml"); return result; }
        manifestBytes += project->manifestBytes;
        projects.push_back(std::move(*project));
      }
      return result;
    }
  }

  NativeProjectDocumentsReadResult read_native_project_documents(const fs::path &root,
      const process::ObservationOptions *observation)
  {
    NativeProjectDocumentsReadResult result;
    auto project = read_project(root, ".", result, observation);
    if (!project) return result;
    return collect_documents(std::move(*project), observation);
  }

  NativeWorkspaceLoadResult resolve_native_workspace(NativeWorkspaceProject root,
      const process::ObservationOptions *observation, const NativeSourcePlatform *platform, ConditionalInputAvailability conditional)
  {
    NativeWorkspaceLoadResult result;
    if (stopped(observation)) { result.cancelled = true; return result; }
    const auto rootConstraints = validate_native_project(root.project);
    if (!rootConstraints.valid())
    { fail(result, rootConstraints.issues.front().subject, rootConstraints.issues.front().message, root.root / "vix.toml"); return result; }
    const auto rootDeclaredTargets = root.project.targets.size();
    const bool conditionalMembers = std::any_of(root.project.members.begin(), root.project.members.end(),
        [](const auto &member) { return !member.requiresFeatures.empty(); });
    std::optional<NativeProject> configuredRoot;
    std::set<std::string> selectedMembers;
    if (has_native_feature_configuration(root.project))
    {
      auto configured = configure_native_features(root.project);
      if (!configured.valid())
      { fail(result, configured.validation.issues.front().subject, configured.validation.issues.front().message, root.root / "vix.toml"); return result; }
      configuredRoot = std::move(configured.project);
      if (conditionalMembers)
        for (const auto &member : configuredRoot->members) selectedMembers.insert(member.name);
    }
    auto documents = collect_documents(std::move(root), observation, conditionalMembers ? &selectedMembers : nullptr);
    if (!documents.valid())
    { result.issues = std::move(documents.issues); result.cancelled = documents.cancelled; return result; }
    NativeWorkspace workspace;
    workspace.projects = std::move(*documents.value);
    if (configuredRoot) workspace.projects.front().project = std::move(*configuredRoot);
    const auto &rootProject = workspace.projects.front();
    // Keep member selections independent of each member's feature projection.
    std::map<std::string, std::vector<std::string>> memberFeatures;
    for (const auto &member : rootProject.project.members)
      if (member.features) memberFeatures.emplace(member.name, *member.features);
    std::size_t targets = 0, edges = 0;
    std::set<std::string> members;
    for (auto &project : workspace.projects)
    {
      if (stopped(observation)) { result.cancelled = true; return result; }
      if (!members.insert(project.member).second)
      { fail(result, "workspace.members", "duplicate workspace member identity", project.root / "vix.toml"); return result; }
      const auto constraints = project.member == "." ? ProjectValidationResult{} : validate_native_project(project.project);
      if (!constraints.valid())
      { fail(result, constraints.issues.front().subject, constraints.issues.front().message, project.root / "vix.toml"); return result; }
      // Loading budgets cover declarations, including disabled targets.
      const auto declaredTargets = project.member == "." ? rootDeclaredTargets : project.project.targets.size();
      if (declaredTargets > targetLimit - targets)
      { fail(result, "targets", "workspace exceeds the 100000-target loading budget", project.root / "vix.toml"); return result; }
      targets += declaredTargets;
      const auto featureOverride = memberFeatures.find(project.member);
      if (featureOverride != memberFeatures.end())
      {
        if (project.project.format != 2)
        { fail(result, "workspace.members." + project.member + ".features", "member feature overrides require that member's native manifest format 2", rootProject.root / "vix.toml"); return result; }
        project.project.enabledFeatures = featureOverride->second;
      }
      if (project.member != "." && has_native_feature_configuration(project.project))
      {
        auto configured = configure_native_features(project.project);
        if (!configured.valid())
        {
          const auto &constraint = configured.validation.issues.front();
          if (featureOverride != memberFeatures.end())
            fail(result, "workspace.members." + project.member + ".features", "member " + project.member + " (" + constraint.subject + "): " + constraint.message, rootProject.root / "vix.toml");
          else fail(result, constraint.subject, constraint.message, project.root / "vix.toml");
          return result;
        }
        project.project = std::move(*configured.project);
      }
      const auto paths = validate_native_build_paths(project.project, project.root, platform, conditional);
      if (!paths.valid())
      { fail(result, paths.issues.front().subject, paths.issues.front().message, project.root / "vix.toml"); return result; }
      if (!project.project.packages.empty())
      { fail(result, "packages", "local workspace loading requires package-free members; package acquisition and lock policy belong to a dependency provider", project.root / "vix.toml"); return result; }
      for (const auto &test : project.project.tests)
        if (test.name.find("::") != std::string::npos || test.name.find('\0') != std::string::npos)
        { fail(result, "tests.name", "workspace test names cannot contain '::' or NUL", project.root / "vix.toml"); return result; }
      workspace.configurationInputs.push_back({project.declaredRoot / "vix.toml", project.manifestIdentity, false, project.root});
      for (const auto &target : project.project.targets)
      {
        if (!target.packageUses.empty())
        { fail(result, "targets.package-uses", "package target uses require a resolved dependency provider", project.root / "vix.toml"); return result; }
        const auto count = target.uses.size() + target.localUses.size() + target.pathDefinitions.size() + target.artifactUses.size();
        if (count > edgeLimit - edges)
        { fail(result, "targets", "workspace exceeds the dependency-edge loading budget", project.root / "vix.toml"); return result; }
        edges += count;
        if (target.name.find("::") != std::string::npos || target.name.find('\0') != std::string::npos)
        { fail(result, "targets.name", "workspace target names cannot contain '::' or NUL", project.root / "vix.toml"); return result; }
        const auto name = workspace_qualified_name(project.member, target.name);
        const auto identity = "workspace-" + sha256_hex(name);
        if (!workspace.targetIdentities.emplace(name, identity).second)
        { fail(result, "targets.name", "duplicate workspace target identity: " + name, project.root / "vix.toml"); return result; }
        if (target.kind != TargetKind::interface_library && !native_target_is_imported(target) && target.defaultBuild && !target.hostTool) workspace.defaultTargets.insert(identity);
      }
    }
    std::map<std::string, std::shared_ptr<const NativeGenerationCatalog>> generationCatalogs;
    for (const auto &owner : workspace.projects)
    {
      if (owner.project.generators.empty()) continue;
      auto catalog = std::make_shared<NativeGenerationCatalog>(); catalog->generators = owner.project.generators;
      for (const auto &generator : catalog->generators)
        if (!generator.hostTarget.empty())
        {
          const auto member = generator.hostMember.empty() ? owner.member : generator.hostMember;
          const auto found = workspace.targetIdentities.find(workspace_qualified_name(member, generator.hostTarget));
          const auto project = std::find_if(workspace.projects.begin(), workspace.projects.end(), [&](const auto &candidate) { return candidate.member == member; });
          if (found == workspace.targetIdentities.end() || project == workspace.projects.end() ||
              std::none_of(project->project.targets.begin(), project->project.targets.end(), [&](const auto &target) {
                return target.name == generator.hostTarget && target.hostTool && target.kind == TargetKind::executable && !native_target_is_imported(target);
              }))
          { fail(result, "generators." + generator.name + ".tool.host-target", "workspace generator must name a declared host-tool executable", owner.root / "vix.toml"); return result; }
          catalog->hostTargets.emplace(generator.name, found->second);
        }
      generationCatalogs.emplace(owner.member, std::move(catalog));
    }
    workspace.targets.reserve(targets);
    std::vector<NativeTarget> graph;
    graph.reserve(targets);
    for (const auto &project : workspace.projects)
      for (const auto &target : project.project.targets)
      {
        if (stopped(observation)) { result.cancelled = true; return result; }
        ResolvedNativeTarget resolved;
        resolved.packageNodeId = project.member == "." ? "" : "local:" + project.member;
        resolved.localName = target.name;
        resolved.buildName = workspace.targetIdentities.at(workspace_qualified_name(project.member, target.name));
        resolved.sourceRoot = project.root;
        resolved.projectStandard = project.project.cxxStandard;
        resolved.projectCStandard = project.project.cStandard;
        resolved.projectFormat = project.project.format;
        resolved.target = target;
        if (const auto found = generationCatalogs.find(project.member); found != generationCatalogs.end()) resolved.generation = found->second;
        const auto append = [&](std::string_view member, const std::string &dependency, UsageVisibility visibility)
        {
          const auto name = workspace_qualified_name(member, dependency);
          const auto found = workspace.targetIdentities.find(name);
          if (found == workspace.targetIdentities.end())
          { fail(result, "targets.local-uses", "unknown workspace target: " + name, project.root / "vix.toml"); return false; }
          resolved.resolvedUses.push_back({visibility, found->second});
          return true;
        };
        for (const auto &use : target.uses)
          if (!append(project.member, use.target, use.visibility)) return result;
        for (const auto &use : target.localUses)
          if (!append(use.member, use.target, use.visibility)) return result;
        for (const auto &reference : target.pathDefinitions)
        {
          if (reference.target.empty()) continue;
          const auto producer = workspace.targetIdentities.find(workspace_qualified_name(project.member, reference.target));
          if (producer == workspace.targetIdentities.end())
          { fail(result, "targets.path-definitions.target", "unknown owning-project artifact target: " + reference.target, project.root / "vix.toml"); return result; }
          resolved.resolvedArtifactTargets.push_back(producer->second);
        }
        for (const auto &use : target.artifactUses)
        {
          const auto producer = workspace.targetIdentities.find(workspace_qualified_name(project.member, use.target));
          if (producer == workspace.targetIdentities.end())
          { fail(result, "targets.artifact-uses.target", "unknown owning-project artifact producer", project.root / "vix.toml"); return result; }
          resolved.resolvedArtifactTargets.push_back(producer->second);
        }
        resolved.target.localUses.clear();
        auto node = resolved.target;
        node.name = resolved.buildName; node.uses = resolved.resolvedUses;
        std::size_t binding = 0;
        for (auto &reference : node.pathDefinitions)
          if (!reference.target.empty()) reference.target = resolved.resolvedArtifactTargets[binding++];
        for (auto &use : node.artifactUses) use.target = resolved.resolvedArtifactTargets[binding++];
        std::erase_if(node.artifactUses, [](const auto &use) { return !use.operatingSystems.empty() || !use.architectures.empty(); });
        graph.push_back(std::move(node));
        workspace.targets.push_back(std::move(resolved));
      }
    std::vector<std::string> roots;
    for (const auto &[name, identity] : workspace.targetIdentities) { (void)name; roots.push_back(identity); }
    const auto closure = resolve_target_closure(graph, roots);
    if (!closure.valid())
    { fail(result, "targets.local-uses", closure.issues.front(), rootProject.root / "vix.toml"); return result; }
    result.value = std::move(workspace);
    return result;
  }

  NativeWorkspaceLoadResult load_native_workspace(const fs::path &root,
      const process::ObservationOptions *observation, const NativeSourcePlatform *platform, ConditionalInputAvailability conditional)
  {
    NativeWorkspaceLoadResult result;
    auto project = read_project(root, ".", result, observation);
    if (!project) return result;
    return resolve_native_workspace(std::move(*project), observation, platform, conditional);
  }

  NativeProjectReadResult read_native_project(const fs::path &root,
      const process::ObservationOptions *observation)
  {
    NativeProjectReadResult result;
    result.value = read_project(root, ".", result, observation);
    return result;
  }

  void name_workspace_artifacts(NativeBuildPlan &plan, const NativeWorkspace &workspace,
      const std::optional<std::string> &requested)
  {
    std::unordered_set<std::string_view> selected;
    for (const auto &artifact : plan.artifacts) selected.insert(artifact.target);
    for (const auto &header : plan.configuredHeaders) selected.insert(header.target);
    for (const auto &source : plan.configuredSources) selected.insert(source.target);
    for (const auto &emitted : plan.emittedArtifacts) selected.insert(emitted.target);
    for (const auto &[name, identity] : workspace.targetIdentities)
      if (selected.contains(identity)) plan.targetNames.emplace(identity, name);
    for (auto &artifact : plan.artifacts)
      if (const auto found = plan.targetNames.find(artifact.target); found != plan.targetNames.end())
        artifact.target = found->second;
    for (auto &header : plan.configuredHeaders)
      if (const auto found = plan.targetNames.find(header.target); found != plan.targetNames.end())
        header.target = found->second;
    for (auto &source : plan.configuredSources)
      if (const auto found = plan.targetNames.find(source.target); found != plan.targetNames.end())
        source.target = found->second;
    for (auto &emitted : plan.emittedArtifacts)
      if (const auto found = plan.targetNames.find(emitted.target); found != plan.targetNames.end())
        emitted.target = found->second;
    for (auto &inspection : plan.inspections)
      if (const auto found = plan.targetNames.find(inspection.artifact.target); found != plan.targetNames.end())
        inspection.artifact.target = found->second;
    plan.requestedTarget = requested.value_or("");
  }
}
