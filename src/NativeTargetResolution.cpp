#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include "NativePathDefinitions.hpp"

#include <algorithm>
#include <map>
#include <utility>

namespace vix::engine::native
{
  NativeLanguage source_language(const NativeTarget &target, std::string_view source)
  {
    return target.language.value_or(std::filesystem::path{source}.extension() == ".c"
        ? NativeLanguage::c : NativeLanguage::cxx);
  }

  NativeSdkSelection native_sdk_components(const std::vector<NativeTarget> &targets,
      const std::optional<std::string> &requested, const std::set<std::string> &defaultTargets,
      bool produceFinal)
  {
    NativeSdkSelection result;
    const auto selection = resolve_targets(targets, requested, defaultTargets, produceFinal);
    if (!selection.valid()) { result.issues = selection.issues; return result; }
    std::map<std::string, const NativeTarget *> byName;
    for (const auto &target : targets) byName.emplace(target.name, &target);
    std::set<std::string> seenComponents;
    const auto append = [&](const SdkRequirement &requirement) {
      if (seenComponents.insert(requirement.component).second)
        result.components.push_back(requirement.component);
    };
    if (produceFinal)
    {
      for (const auto &name : selection.selected)
        for (const auto &requirement : byName.at(name)->sdkRequirements) append(requirement);
      return result;
    }
    std::set<std::string> inherited;
    std::vector<const NativeTarget *> pending;
    for (const auto &target : targets)
    {
      const bool root = requested ? target.name == *requested : !defaultTargets.empty()
          ? defaultTargets.contains(target.name) : target.defaultBuild && !target.hostTool;
      if (!root || native_target_is_imported(target) || target.kind == TargetKind::interface_library) continue;
      for (const auto &requirement : target.sdkRequirements)
        if (requirement.visibility != UsageVisibility::interface_) append(requirement);
      for (const auto &use : target.uses)
        if (use.visibility != UsageVisibility::interface_) pending.push_back(byName.at(use.target));
    }
    while (!pending.empty())
    {
      const auto *target = pending.back(); pending.pop_back();
      if (!inherited.insert(target->name).second) continue;
      for (const auto &requirement : target->sdkRequirements)
        if (requirement.visibility != UsageVisibility::private_) append(requirement);
      for (const auto &use : target->uses)
        if (use.visibility != UsageVisibility::private_) pending.push_back(byName.at(use.target));
    }
    return result;
  }

  NativeTargetBindings resolve_native_target_bindings(const std::vector<ResolvedNativeTarget> &graph)
  {
    NativeTargetBindings result;
    result.targets.reserve(graph.size());
    detail::NativeArtifactTargetBindings bindings(graph);
    for (const auto &entry : graph)
    {
      if (!entry.target.localUses.empty())
      { result.issues.push_back("native target bindings require resolved local target uses: " + entry.buildName); return result; }
      auto target = entry.target; target.name = entry.buildName; target.uses = entry.resolvedUses;
      if (!bindings.apply(entry, target, result.issues)) return result;
      result.targets.push_back(std::move(target));
    }
    return result;
  }
  NativeSourceLanguages native_source_languages(const NativeProject &project,
      const std::vector<ResolvedNativeTarget> &resolved,
      const std::optional<std::string> &requested, const std::set<std::string> &defaultTargets,
      bool compileSelectedOnly, const NativeSourcePlatform *targetPlatform)
  {
    NativeSourceLanguages languages;
    std::vector<NativeTarget> adapted;
    std::set<std::string> roots;
    const auto *targets = &project.targets;
    if (!resolved.empty())
    {
      for (const auto &target : project.targets) if (target.defaultBuild && !target.hostTool && !native_target_is_imported(target) && target.kind != TargetKind::interface_library) roots.insert(target.name);
      auto bound = resolve_native_target_bindings(resolved);
      if (!bound.valid()) { languages.issues = std::move(bound.issues); return languages; }
      adapted = std::move(bound.targets);
      for (auto &target : adapted)
      {
        if (!target.artifactUses.empty())
        {
          auto projected = select_native_artifact_uses(target, targetPlatform ? *targetPlatform : native_host_source_platform());
          if (!projected.valid()) { languages.issues = std::move(projected.issues); return languages; }
          target = std::move(*projected.target);
          if (compileSelectedOnly) target.artifactUses.clear();
        }
      }
      targets = &adapted;
    }
    else if (std::any_of(project.targets.begin(), project.targets.end(), [](const auto &target) { return !target.artifactUses.empty(); }))
    {
      adapted.reserve(project.targets.size());
      for (const auto &target : project.targets)
      {
        auto projected = select_native_artifact_uses(target, targetPlatform ? *targetPlatform : native_host_source_platform());
        if (!projected.valid()) { languages.issues = std::move(projected.issues); return languages; }
        if (compileSelectedOnly) projected.target->artifactUses.clear();
        adapted.push_back(std::move(*projected.target));
      }
      targets = &adapted;
    }
    if (!resolved.empty() && !requested && defaultTargets.empty() && roots.empty())
    { languages.issues.emplace_back("native project has no buildable targets"); return languages; }
    const auto selection = resolve_targets(*targets, requested, defaultTargets.empty() ? roots : defaultTargets);
    if (!selection.valid()) { languages.issues = selection.issues; return languages; }
    // Path-valued definitions name artifacts in the complete build context.
    // Resolve that context's tool identities even when only compiling inputs.
    const bool artifactReferences = std::any_of(targets->begin(), targets->end(), [&](const auto &target) {
      return selection.selected.contains(target.name) && std::any_of(target.pathDefinitions.begin(), target.pathDefinitions.end(), [](const auto &reference) { return !reference.target.empty(); }); });
    const bool availabilityReferences = std::any_of(targets->begin(), targets->end(), [&](const auto &target) {
      return selection.selected.contains(target.name) && !target.artifactUses.empty(); });
    const bool artifactRoots = std::any_of(targets->begin(), targets->end(), [&](const auto &target) {
      return native_target_is_imported(target) && selection.selected.contains(target.name) &&
          ((requested && *requested == target.name) || defaultTargets.contains(target.name));
    });
    std::optional<TargetSelection> linkInputs;
    if (artifactReferences || availabilityReferences || artifactRoots)
    {
      std::vector<std::string> compiledRoots;
      for (const auto &target : *targets)
        if (selection.selected.contains(target.name) && !native_target_is_imported(target) && target.kind != TargetKind::interface_library)
          compiledRoots.push_back(target.name);
      linkInputs = resolve_target_closure(*targets, compiledRoots, false);
      if (!linkInputs->valid()) { languages.issues = linkInputs->issues; return languages; }
      if (artifactReferences) compileSelectedOnly = false;
    }
    if (compileSelectedOnly)
    {
      if (requested) roots = {*requested};
      else if (!defaultTargets.empty()) roots = defaultTargets;
      else if (resolved.empty())
        for (const auto &target : project.targets)
          if (target.defaultBuild && !target.hostTool && !native_target_is_imported(target) && target.kind != TargetKind::interface_library)
            roots.insert(target.name);
    }
    std::optional<NativeSourcePlatform> platform;
    for (const auto &target : *targets)
      if (selection.selected.contains(target.name))
      {
        for (const auto &reference : target.pathDefinitions)
        {
          if (reference.tool == "c") languages.c = true;
          if (reference.tool == "c++") languages.cxx = true;
        }
        if (compileSelectedOnly && !roots.contains(target.name)) continue;
        if (!compileSelectedOnly && !native_target_is_imported(target) &&
            (target.kind == TargetKind::executable || target.kind == TargetKind::shared_library)) languages.linkRequired = true;
        NativeSourceSelection conditional;
        const auto *sources = &target.sources;
        if (!target.sourceGroups.empty())
        {
          if (!platform) platform = targetPlatform ? *targetPlatform : native_host_source_platform();
          conditional = select_native_sources(target, *platform);
          if (!conditional.valid()) { languages.issues = std::move(conditional.issues); return languages; }
          if (conditional.sources.empty() && target.configuredSources.empty() && target.generatedSources.empty() && target.kind != TargetKind::interface_library && !native_target_is_imported(target))
          { languages.issues.push_back("native target has no sources for the selected platform: " + target.name); return languages; }
          sources = &conditional.sources;
        }
        for (const auto &source : *sources)
          if (source_language(target, source) == NativeLanguage::c) languages.c = true;
          else languages.cxx = true;
        for (const auto &source : target.configuredSources)
          if (source_language(target, source.output) == NativeLanguage::c) languages.c = true;
          else languages.cxx = true;
        for (const auto &source : target.generatedSources)
          if (source_language(target, source.output) == NativeLanguage::c) languages.c = true;
          else languages.cxx = true;
        if (native_target_is_imported(target) && (!linkInputs || linkInputs->selected.contains(target.name)) &&
            target.language.value_or(NativeLanguage::cxx) == NativeLanguage::cxx)
          languages.cxx = true;
        // The existing SDK usage metadata describes C++ components.
        if ((!linkInputs || linkInputs->selected.contains(target.name)) && !target.sdkRequirements.empty()) languages.cxx = true;
      }
    return languages;
  }

  TargetSelection resolve_target_closure(const std::vector<NativeTarget> &targets,
      const std::vector<std::string> &roots)
  {
    return resolve_target_closure(targets, roots, true);
  }
  TargetSelection resolve_target_closure(const std::vector<NativeTarget> &targets,
      const std::vector<std::string> &roots, bool includeArtifactReferences)
  {
    TargetSelection result;
    std::map<std::string, const NativeTarget *> byName;
    for (const auto &target : targets)
    {
      if (!target.requiresFeatures.empty() || !target.featureUses.empty() ||
          std::any_of(target.localUses.begin(), target.localUses.end(), [](const auto &use) { return !use.requiresFeatures.empty(); }))
        result.issues.push_back("native features must be configured before target resolution: " + target.name);
      if (includeArtifactReferences && std::any_of(target.artifactUses.begin(), target.artifactUses.end(),
            [](const auto &use) { return !use.operatingSystems.empty() || !use.architectures.empty(); }))
        result.issues.push_back("artifact use predicates must be selected for the build role before target resolution: " + target.name);
      if (!byName.emplace(target.name, &target).second)
        result.issues.push_back("duplicate native target identity: " + target.name);
    }
    if (!result.valid()) return result;

    auto pending = roots;
    while (!pending.empty())
    {
      auto name = std::move(pending.back());
      pending.pop_back();
      if (!result.selected.insert(name).second) continue;
      const auto found = byName.find(name);
      if (found == byName.end())
      {
        result.issues.push_back("native target dependency is missing: " + name);
        continue;
      }
      for (const auto &use : found->second->uses) pending.push_back(use.target);
      if (includeArtifactReferences)
      {
        for (const auto &reference : found->second->pathDefinitions) if (!reference.target.empty()) pending.push_back(reference.target);
        for (const auto &use : found->second->artifactUses) pending.push_back(use.target);
      }
    }
    if (!result.valid()) return result;

    std::map<std::string, std::set<std::string>> consumers;
    std::map<std::string, std::size_t> remaining;
    std::set<std::string> ready;
    for (const auto &name : result.selected)
    {
      std::set<std::string> dependencies;
      for (const auto &use : byName.at(name)->uses) dependencies.insert(use.target);
      if (includeArtifactReferences)
      {
        for (const auto &reference : byName.at(name)->pathDefinitions) if (!reference.target.empty()) dependencies.insert(reference.target);
        for (const auto &use : byName.at(name)->artifactUses) dependencies.insert(use.target);
      }
      remaining[name] = dependencies.size();
      if (dependencies.empty()) ready.insert(name);
      for (const auto &dependency : dependencies) consumers[dependency].insert(name);
    }
    while (!ready.empty())
    {
      auto name = *ready.begin();
      ready.erase(ready.begin());
      result.dependencyOrder.push_back(name);
      for (const auto &consumer : consumers[name])
        if (--remaining.at(consumer) == 0) ready.insert(consumer);
    }
    if (result.dependencyOrder.size() != result.selected.size())
      result.issues.emplace_back("native target dependency graph is cyclic");
    return result;
  }
  TargetSelection resolve_targets(const std::vector<NativeTarget> &targets,
      const std::optional<std::string> &requested,
      const std::set<std::string> &defaultTargets)
  {
    return resolve_targets(targets, requested, defaultTargets, true);
  }
  TargetSelection resolve_targets(const std::vector<NativeTarget> &targets,
      const std::optional<std::string> &requested, const std::set<std::string> &defaultTargets,
      bool includeArtifactReferences)
  {
    std::vector<std::string> roots;
    if (requested) roots.push_back(*requested);
    else if (!defaultTargets.empty()) roots.assign(defaultTargets.begin(), defaultTargets.end());
    else
      for (const auto &target : targets)
        if (target.kind != TargetKind::interface_library && !native_target_is_imported(target) && target.defaultBuild && !target.hostTool)
          roots.push_back(target.name);
    auto result = resolve_target_closure(targets, roots, includeArtifactReferences);
    if (result.valid() && result.selected.empty())
      result.issues.emplace_back("native project has no buildable targets");
    return result;
  }

}
