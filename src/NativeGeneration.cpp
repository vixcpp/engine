#include <vix/engine/NativeGeneration.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include "GeneratedFilesOperation.hpp"
#include "NativePathDefinitions.hpp"
#include "NativeFeatureNames.hpp"
#include "NativeSourceSelectionInternal.hpp"
#include <algorithm>
#include <map>
#include <set>
namespace vix::engine::native
{
  bool has_native_generation(const NativeProject &project) noexcept
  {
    return !project.generators.empty() || std::any_of(project.targets.begin(), project.targets.end(), [](const auto &target) {
      return target.hostTool || !target.generatedSources.empty() || !target.generatedIncludes.empty() || !target.generatorUses.empty();
    });
  }
  ProjectValidationResult validate_native_generation_declarations(const NativeProject &project)
  {
    ProjectValidationResult result;
    if (!has_native_generation(project)) return result;
    const auto issue = [&](std::string field, std::string message) {
      result.issues.push_back({ProjectValidationCode::invalid_generator, std::move(field), std::move(message)});
    };
    if (project.format != 2) issue("generators", "native generators and host tools require format 2");
    if (project.generators.size() > 256) { issue("generators", "a project supports at most 256 generators"); return result; }
    std::map<std::string, const NativeGenerator *> generators;
    std::map<std::string, const NativeTarget *> targets;
    for (const auto &target : project.targets) targets.emplace(target.name, &target);
    for (const auto &generator : project.generators)
      if (!detail::valid_feature_name(generator.name) || !generators.emplace(generator.name, &generator).second)
        issue("generators.name", "generator names must be unique ASCII identifiers of 1 to 128 bytes");
    if (!result.valid()) return result;
    const auto producer = [&](const std::string &name, const std::string &field) -> const NativeGenerator * {
      const auto found = generators.find(name);
      if (found == generators.end()) { issue(field, "unknown generator: " + name); return nullptr; }
      return found->second;
    };
    std::vector<NativeTarget> graph;
    std::vector<std::string> roots;
    for (const auto &generator : project.generators)
    {
      const auto field = "generators." + generator.name;
      NativeTarget node; node.name = "generator:" + generator.name;
      BuildTask task; task.kind = BuildTaskKind::Generate; task.inheritEnvironment = false;
      // Absolute sentinels supply syntax-only roots; no filesystem is observed.
#ifdef _WIN32
      task.workingDirectory = "C:/vix-declaration";
#else
      task.workingDirectory = "/vix-declaration";
#endif
      auto recipe = std::make_shared<GeneratedFilesTask>(); recipe->stateRoot = task.workingDirectory / "state";
      recipe->outputs = generator.outputs; recipe->stdoutOutput = generator.stdoutOutput; recipe->workingSubdirectory = generator.workingDirectory;
      task.environment = generator.environment; task.command = {generator.executable.empty() ? "host-tool" : generator.executable};
      task.command.insert(task.command.end(), generator.arguments.begin(), generator.arguments.end());
      std::set<std::string> dependencies;
      for (const auto &name : generator.dependencies)
      {
        if (!dependencies.insert(name).second) issue(field + ".depends-on", "duplicate generator dependency: " + name);
        (void)producer(name, field + ".depends-on");
      }
      if (generator.executable.empty() == generator.hostTarget.empty() || (!generator.hostMember.empty() && generator.hostTarget.empty()))
        issue(field + ".tool", "declare exactly one executable or host-target; member qualifies only a host-target");
      if (generator.executable.find('\0') != std::string::npos || generator.hostTarget.find('\0') != std::string::npos)
        issue(field + ".tool", "generator tool identities cannot contain NUL");
      if (!generator.hostTarget.empty())
      {
        if (generator.hostMember.empty())
        {
          const auto found = targets.find(generator.hostTarget);
          if (found == targets.end() || !found->second->hostTool)
            issue(field + ".tool.host-target", "host-target must name a declared host-tool executable");
          else node.uses.push_back({UsageVisibility::private_, "host:" + generator.hostTarget});
        }
        else if (generator.hostMember != "." && !detail::valid_feature_name(generator.hostMember))
          issue(field + ".tool.member", "host-target member must be a workspace identifier or '.'");
      }
      for (const auto &input : generator.inputs)
      {
        if (!input.path.empty())
        {
          const auto normalized = normalize_project_relative_path(input.path);
          auto first = normalized.substr(0, normalized.find('/'));
          for (auto &c : first) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
          if (normalized.empty() || normalized == "." || first == ".vix")
            issue(field + ".inputs", "generator source inputs must be project-relative files outside build state");
          recipe->inputs.push_back({std::filesystem::path{input.path}, input.generator, input.output});
        }
        else
        {
          const auto *source = producer(input.generator, field + ".inputs.generator");
          if (source && std::find(source->outputs.begin(), source->outputs.end(), input.output) == source->outputs.end())
            issue(field + ".inputs.output", "input must name a declared generator output: " + input.output);
          dependencies.insert(input.generator); recipe->inputs.push_back({{}, input.generator, input.output});
        }
      }
      for (const auto &name : dependencies)
      { node.uses.push_back({UsageVisibility::private_, "generator:" + name}); task.deps.push_back(name); }
      task.generation = recipe;
      if (!generator.stdoutOutput.empty() && std::find(generator.outputs.begin(), generator.outputs.end(), generator.stdoutOutput) == generator.outputs.end())
        issue(field + ".stdout-output", "stdout-output must name one declared generator output");
      else if (const auto reason = vix::engine::detail::generated_files_task_issue(task); !reason.empty()) issue(field, reason);
      if (generator.timeout.count() < 0) issue(field + ".timeout-ms", "generator time limit must not be negative");
      if (!generator.operatingSystems.empty() || !generator.architectures.empty())
      {
        NativeTarget::SourceGroup condition{{}, generator.operatingSystems, generator.architectures};
        if (!detail::valid_source_group_condition(condition)) issue(field + ".when", "invalid generator platform condition");
      }
      if (generator.inheritedEnvironment.size() > 256 || generator.inheritedEnvironment.size() + generator.environment.size() > 256)
        issue(field + ".inherit-environment", "a generator supports at most 256 combined environment entries");
      std::set<std::string> environment;
      const auto environmentName = [](std::string name) {
#ifdef _WIN32
        for (auto &c : name) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
#endif
        return name;
      };
      for (const auto &[name, value] : generator.environment) { (void)value; environment.insert(environmentName(name)); }
      for (const auto &name : generator.inheritedEnvironment)
        if (name.empty() || name.find('=') != std::string::npos || name.find('\0') != std::string::npos || !environment.insert(environmentName(name)).second)
          issue(field + ".inherit-environment", "inherited environment names must be valid and distinct from explicit overrides");
      roots.push_back(node.name); graph.push_back(std::move(node));
    }
    for (const auto &target : project.targets)
    {
      if (target.hostTool && (target.kind != TargetKind::executable || native_target_is_imported(target)))
        issue(target.name + ".host-tool", "a host tool must be a locally compiled executable");
      if (target.generatedSources.size() > 256 || target.generatedIncludes.size() > 256 || target.generatorUses.size() > 256)
      { issue(target.name + ".generators", "a target supports at most 256 entries per generated-reference list"); continue; }
      if (!target.generatedSources.empty() && (target.kind == TargetKind::interface_library || native_target_is_imported(target)))
        issue(target.name + ".generated-sources", "generated sources require a locally compiled target");
      std::set<std::string> dependencies, sources;
      for (const auto &name : target.generatorUses)
      {
        (void)producer(name, target.name + ".generators");
        if (!dependencies.insert(name).second) issue(target.name + ".generators", "duplicate generator use: " + name);
      }
      for (const auto &source : target.generatedSources)
      {
        const auto *found = producer(source.generator, target.name + ".generated-sources.generator");
        if (found && std::find(found->outputs.begin(), found->outputs.end(), source.output) == found->outputs.end())
          issue(target.name + ".generated-sources.output", "source must name a declared generator output: " + source.output);
        const auto dot = source.output.find_last_of('.');
        const auto extension = dot == std::string::npos ? std::string_view{} : std::string_view{source.output}.substr(dot);
        if (!target.language && extension != ".c" && extension != ".cpp" && extension != ".cc" && extension != ".cxx" &&
            extension != ".cp" && extension != ".c++" && extension != ".C" && extension != ".CPP")
          issue(target.name + ".generated-sources.output", "generated sources require a C/C++ translation-unit extension or an explicit target language");
        if (!sources.insert(source.generator + "/" + source.output).second)
          issue(target.name + ".generated-sources", "a generated source cannot be compiled more than once by its owner");
        dependencies.insert(source.generator);
      }
      for (const auto &include : target.generatedIncludes)
      {
        const auto *found = producer(include.generator, target.name + ".generated-includes.generator");
        if (!visibility_allowed(target.kind, include.visibility) ||
            (native_target_is_imported(target) && include.visibility == UsageVisibility::private_))
          issue(target.name + ".generated-includes.visibility", "generated include visibility is invalid for this target");
        if (include.path != "." && !vix::engine::detail::valid_generated_file_name(include.path))
          issue(target.name + ".generated-includes.path", "generated include path must stay inside its producer output set");
        else if (found && include.path != "." && std::none_of(found->outputs.begin(), found->outputs.end(), [&](const auto &output) {
              return output.starts_with(include.path + "/"); }))
          issue(target.name + ".generated-includes.path", "generated include directory contains no declared output");
        dependencies.insert(include.generator);
      }
      for (const auto role : {"target:", "host:"})
      {
        NativeTarget node; node.name = std::string{role} + target.name;
        for (const auto &use : target.uses) node.uses.push_back({use.visibility, std::string{role} + use.target});
        for (const auto &use : target.featureUses) node.uses.push_back({use.visibility, std::string{role} + use.target});
        for (const auto &name : dependencies) node.uses.push_back({UsageVisibility::private_, "generator:" + name});
        roots.push_back(node.name); graph.push_back(std::move(node));
      }
    }
    if (result.valid())
      for (const auto &reason : resolve_target_closure(graph, roots).issues) issue("generators.dependencies", reason);
    return result;
  }
}

namespace vix::engine::native
{
  NativeGenerationPlan plan_native_generation(const NativeProject &project,
      const std::vector<ResolvedNativeTarget> &resolved, const std::filesystem::path &root,
      const std::optional<std::string> &requested, const std::set<std::string> &defaultTargets)
  { return plan_native_generation(project, resolved, root, requested, defaultTargets, true); }

  NativeGenerationPlan plan_native_generation(const NativeProject &project,
      const std::vector<ResolvedNativeTarget> &resolved, const std::filesystem::path &root,
      const std::optional<std::string> &requested, const std::set<std::string> &defaultTargets,
      bool materializeTargetArtifacts)
  {
    return plan_native_generation(project, resolved, root, requested, defaultTargets, materializeTargetArtifacts, nullptr);
  }
  NativeGenerationPlan plan_native_generation(const NativeProject &project,
      const std::vector<ResolvedNativeTarget> &resolved, const std::filesystem::path &root,
      const std::optional<std::string> &requested, const std::set<std::string> &defaultTargets,
      bool materializeTargetArtifacts, const NativeSourcePlatform *targetPlatform)
  {
    NativeGenerationPlan result;
    const auto fail = [&](std::string reason) { result.selection.issues.push_back(std::move(reason)); };
    result.targets = resolved;
    if (resolved.empty())
    {
      const auto constraints = validate_native_project(project);
      if (!constraints.valid())
      { for (const auto &issue : constraints.issues) fail(issue.subject + ": " + issue.message); return result; }
      if (!project.members.empty()) { fail("workspace targets must be resolved before generation planning"); return result; }
      auto catalog = std::make_shared<NativeGenerationCatalog>(); catalog->generators = project.generators;
      for (const auto &generator : project.generators)
        if (!generator.hostTarget.empty())
        {
          if (!generator.hostMember.empty() && generator.hostMember != ".")
          { fail("generator host member requires a resolved local workspace: " + generator.hostMember); return result; }
          catalog->hostTargets.emplace(generator.name, generator.hostTarget);
        }
      for (const auto &target : project.targets)
      {
        ResolvedNativeTarget entry;
        entry.localName = entry.buildName = target.name; entry.sourceRoot = root;
        entry.target = target; entry.resolvedUses = target.uses;
        for (const auto &reference : target.pathDefinitions) if (!reference.target.empty()) entry.resolvedArtifactTargets.push_back(reference.target);
        for (const auto &use : target.artifactUses) entry.resolvedArtifactTargets.push_back(use.target);
        entry.projectStandard = project.cxxStandard; entry.projectCStandard = project.cStandard; entry.projectFormat = project.format;
        if (!catalog->generators.empty()) entry.generation = catalog;
        result.targets.push_back(std::move(entry));
      }
    }
    if (result.targets.size() > 100000) { fail("native generation graph exceeds 100000 targets"); return result; }
    std::vector<NativeTarget> selectionTargets;
    std::map<std::string, const ResolvedNativeTarget *> targets;
    using Owner = std::pair<std::string, std::filesystem::path>;
    std::map<Owner, std::shared_ptr<const NativeGenerationCatalog>> catalogs;
    detail::NativeArtifactTargetBindings artifactBindings(result.targets);
    for (const auto &entry : result.targets)
    {
      if (entry.buildName.empty() || !targets.emplace(entry.buildName, &entry).second)
        fail("duplicate or empty native target identity in generation graph");
      if (!entry.sourceRoot.is_absolute()) fail("generation source roots must be absolute");
      if (entry.generation)
      {
        const auto [found, inserted] = catalogs.emplace(Owner{entry.packageNodeId, entry.sourceRoot}, entry.generation);
        if (!inserted && found->second != entry.generation)
          fail("native targets of one source owner must share one immutable generation catalog");
      }
      else if (!entry.target.generatedSources.empty() || !entry.target.generatedIncludes.empty() || !entry.target.generatorUses.empty())
        fail("native target has generated references without its source owner's catalog: " + entry.buildName);
      auto target = entry.target; target.name = entry.buildName; target.uses = entry.resolvedUses;
      if (!artifactBindings.apply(entry, target, result.selection.issues)) return result;
      if (entry.preparedLibrary) { target.pathDefinitions.clear(); target.artifactUses.clear(); }
      if (!target.artifactUses.empty())
      {
        auto projected = select_native_artifact_uses(target, targetPlatform ? *targetPlatform : native_host_source_platform());
        if (!projected.valid()) { result.selection.issues = std::move(projected.issues); return result; }
        target = std::move(*projected.target);
      }
      selectionTargets.push_back(std::move(target));
    }
    if (!result.valid()) return result;
    if (!resolved.empty())
    {
      std::map<Owner, NativeProject> owners;
      for (const auto &entry : result.targets)
      {
        const Owner identity{entry.packageNodeId, entry.sourceRoot};
        auto &owner = owners[identity];
        if (owner.name.empty())
        {
          owner.name = "resolved-generation-owner"; owner.format = entry.projectFormat;
          owner.cxxStandard = entry.projectStandard; owner.cStandard = entry.projectCStandard;
          if (const auto catalog = catalogs.find(identity); catalog != catalogs.end()) owner.generators = catalog->second->generators;
        }
        else if (owner.format != entry.projectFormat || owner.cxxStandard != entry.projectStandard || owner.cStandard != entry.projectCStandard)
        { fail("inconsistent resolved native generation owner metadata"); return result; }
        auto target = entry.target; target.packageUses.clear();
        if (!target.localUses.empty()) { fail("native generation requires resolved local target references"); return result; }
        owner.targets.push_back(std::move(target));
      }
      for (const auto &[name, owner] : owners)
      {
        (void)name;
        for (const auto &issue : validate_native_project(owner).issues) fail(issue.subject + ": " + issue.message);
      }
      if (!result.valid()) return result;
    }
    auto selectionRoots = defaultTargets;
    if (!resolved.empty() && selectionRoots.empty())
      for (const auto &target : project.targets)
        if (target.defaultBuild && !target.hostTool && !native_target_is_imported(target) && target.kind != TargetKind::interface_library)
          selectionRoots.insert(target.name);
    if (!resolved.empty() && !requested && selectionRoots.empty())
    { fail("native project has no default buildable targets"); return result; }
    const auto selected = resolve_targets(selectionTargets, requested, selectionRoots, materializeTargetArtifacts);
    if (!selected.valid()) { result.selection = selected; return result; }
    // IDs are opaque and domain-separated; a source-level spelling never
    // aliases a target, producer, or opposite-role compilation context.
    const auto targetId = [](NativeBuildRole role, const std::string &name) {
      return std::string{role == NativeBuildRole::host ? "host-target:" : "target:"} + name;
    };
    const auto generatorId = [](NativeBuildRole role, const Owner &owner, const std::string &name) {
      const auto bytes = owner.second.generic_u8string();
      const std::string path{bytes.begin(), bytes.end()};
      return std::string{role == NativeBuildRole::host ? "host-generator:" : "generator:"} +
          sha256_hex(std::to_string(owner.first.size()) + ":" + owner.first + std::to_string(path.size()) + ":" + path) + ":" + name;
    };
    std::vector<NativeTarget> graph;
    std::size_t edges = 0;
    const auto append = [&](NativeTarget node) {
      if (node.uses.size() > 1000000 - edges || graph.size() >= 400000)
      { fail("native generation graph exceeds its node/edge budget"); return false; }
      edges += node.uses.size();
      auto &dependencies = result.dependencies[node.name];
      for (const auto &use : node.uses) dependencies.push_back(use.target);
      graph.push_back(std::move(node)); return true;
    };
    for (const auto &[owner, catalog] : catalogs)
    {
      if (catalog->generators.size() > 256) { fail("source owner exceeds 256 generators"); return result; }
      for (const auto role : {NativeBuildRole::target, NativeBuildRole::host})
        for (const auto &generator : catalog->generators)
        {
          NativeTarget node; node.name = generatorId(role, owner, generator.name);
          ResolvedNativeGenerator resolvedGenerator{role, owner.second, generator, {}, {}};
          std::set<std::string> dependencies(generator.dependencies.begin(), generator.dependencies.end());
          for (const auto &input : generator.inputs) if (!input.generator.empty()) dependencies.insert(input.generator);
          for (const auto &name : dependencies)
          {
            const auto dependency = generatorId(role, owner, name);
            resolvedGenerator.dependencies.push_back(dependency);
            node.uses.push_back({UsageVisibility::private_, dependency});
          }
          if (!generator.hostTarget.empty())
          {
            const auto binding = catalog->hostTargets.find(generator.name);
            if (binding == catalog->hostTargets.end() || !targets.contains(binding->second) ||
                !targets.at(binding->second)->target.hostTool ||
                targets.at(binding->second)->target.kind != TargetKind::executable || native_target_is_imported(targets.at(binding->second)->target))
            { fail("generator host-target is not bound to a declared host-tool executable: " + generator.name); return result; }
            resolvedGenerator.hostTarget = binding->second;
            node.uses.push_back({UsageVisibility::private_, targetId(NativeBuildRole::host, binding->second)});
          }
          if (!result.generators.emplace(node.name, std::move(resolvedGenerator)).second)
          { fail("duplicate generator identity in native source owner"); return result; }
          if (!append(std::move(node))) return result;
        }
    }
    for (const auto &entry : result.targets)
      for (const auto role : {NativeBuildRole::target, NativeBuildRole::host})
      {
        NativeTarget node; node.name = targetId(role, entry.buildName);
        (role == NativeBuildRole::host ? result.hostNodes : result.targetNodes).emplace(node.name, entry.buildName);
        for (const auto &use : entry.resolvedUses)
        {
          if (targets.contains(use.target) && targets.at(use.target)->target.hostTool)
          { fail("host executables cannot be consumed as linkage dependencies: " + use.target); return result; }
          node.uses.push_back({use.visibility, targetId(role, use.target)});
        }
        if (role == NativeBuildRole::host || (materializeTargetArtifacts && !entry.preparedLibrary))
        {
          const auto pathCount = static_cast<std::size_t>(std::count_if(entry.target.pathDefinitions.begin(), entry.target.pathDefinitions.end(),
              [](const auto &reference) { return !reference.target.empty(); }));
          for (std::size_t index = 0; index < pathCount; ++index)
            node.uses.push_back({UsageVisibility::private_, targetId(role, entry.resolvedArtifactTargets[index])});
          if (!entry.target.artifactUses.empty())
          {
            auto target = entry.target;
            if (!artifactBindings.apply(entry, target, result.selection.issues)) return result;
            const auto platform = role == NativeBuildRole::host || !targetPlatform ? native_host_source_platform() : *targetPlatform;
            auto projected = select_native_artifact_uses(target, platform);
            if (!projected.valid()) { result.selection.issues = std::move(projected.issues); return result; }
            for (const auto &use : projected.target->artifactUses)
              node.uses.push_back({UsageVisibility::private_, targetId(role, use.target)});
          }
        }
        const Owner owner{entry.packageNodeId, entry.sourceRoot};
        const auto useGenerator = [&](const std::string &name) {
          const auto identity = generatorId(role, owner, name);
          result.targetGenerators[node.name].emplace(name, identity);
          node.uses.push_back({UsageVisibility::private_, identity});
        };
        if (role == NativeBuildRole::host || !entry.preparedLibrary)
        {
          for (const auto &source : entry.target.generatedSources) useGenerator(source.generator);
          for (const auto &include : entry.target.generatedIncludes) useGenerator(include.generator);
          for (const auto &name : entry.target.generatorUses) useGenerator(name);
        }
        if (!append(std::move(node))) return result;
      }
    std::vector<std::string> roots;
    for (const auto &name : selected.selected)
    {
      if (targets.at(name)->target.hostTool)
      { fail("a host-tool executable is built through a generator host-target reference: " + name); return result; }
      roots.push_back(targetId(NativeBuildRole::target, name));
    }
    std::vector<std::string> allNodes;
    allNodes.reserve(graph.size());
    for (const auto &node : graph) allNodes.push_back(node.name);
    const auto structure = resolve_target_closure(graph, allNodes);
    if (!structure.valid()) { result.selection = structure; return result; }
    result.selection = resolve_target_closure(graph, roots);
    return result;
  }
}
