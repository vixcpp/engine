#include <vix/engine/NativeFeatures.hpp>
#include "NativeFeatureNames.hpp"
#include <algorithm>
#include <map>
#include <set>
#include <utility>
namespace vix::engine::native
{
  namespace
  {
    constexpr std::size_t featureLimit = 256;
    bool selected(const std::vector<std::string> &required, const std::set<std::string> &enabled)
    { return std::all_of(required.begin(), required.end(), [&](const auto &name) { return enabled.contains(name); }); }
  }
  bool has_native_feature_configuration(const NativeProject &project) noexcept
  {
    return std::any_of(project.generators.begin(), project.generators.end(), [](const auto &generator) { return !generator.requiresFeatures.empty(); }) ||
        !project.features.empty() || !project.enabledFeatures.empty() ||
        std::any_of(project.members.begin(), project.members.end(), [](const auto &member) { return !member.requiresFeatures.empty(); }) ||
        std::any_of(project.targets.begin(), project.targets.end(), [](const auto &target) {
          return !target.requiresFeatures.empty() || !target.featureUses.empty() ||
              std::any_of(target.localUses.begin(), target.localUses.end(), [](const auto &use) { return !use.requiresFeatures.empty(); });
        });
  }
  ProjectValidationResult validate_native_feature_declarations(const NativeProject &project)
  {
    ProjectValidationResult result;
    if (!has_native_feature_configuration(project)) return result;
    const auto issue = [&](std::string field, std::string message) {
      result.issues.push_back({ProjectValidationCode::invalid_feature, std::move(field), std::move(message)});
    };
    if (project.format != 2)
      issue("features", "native features require format 2");
    if (project.features.size() > featureLimit || project.enabledFeatures.size() > featureLimit)
    { issue("features", "a project supports at most 256 features"); return result; }
    std::map<std::string, const NativeFeature *> features;
    for (const auto &feature : project.features)
      if (!detail::valid_feature_name(feature.name) || !features.emplace(feature.name, &feature).second)
        issue("features.name", "feature names must be unique ASCII identifiers of 1 to 128 bytes");
    if (!result.valid()) return result;
    const auto references = [&](const std::vector<std::string> &names, const std::string &field) {
      if (names.size() > featureLimit)
      { issue(field, "a feature list supports at most 256 entries"); return; }
      std::set<std::string> seen;
      for (const auto &name : names)
      {
        if (!detail::valid_feature_name(name))
        { issue(field, "feature references must be ASCII identifiers of 1 to 128 bytes"); continue; }
        if (!features.contains(name)) issue(field, "unknown native feature: " + name);
        if (!seen.insert(name).second) issue(field, "duplicate native feature reference: " + name);
      }
    };
    references(project.enabledFeatures, "project.features");
    for (const auto &generator : project.generators)
      references(generator.requiresFeatures, "generators." + generator.name + ".requires-features");
    for (const auto &member : project.members)
      references(member.requiresFeatures, "workspace.members." + member.name + ".requires-features");
    for (const auto &feature : project.features)
    {
      references(feature.requiresFeatures, "features." + feature.name + ".requires");
      references(feature.conflicts, "features." + feature.name + ".conflicts");
      if (std::find(feature.conflicts.begin(), feature.conflicts.end(), feature.name) != feature.conflicts.end())
        issue("features." + feature.name + ".conflicts", "a feature cannot conflict with itself");
    }
    std::set<std::string> targets;
    for (const auto &target : project.targets) targets.insert(target.name);
    for (const auto &target : project.targets)
    {
      references(target.requiresFeatures, target.name + ".requires-features");
      for (const auto &use : target.localUses)
        references(use.requiresFeatures, target.name + ".local-uses.requires-features");
      if (target.featureUses.size() > featureLimit)
      { issue(target.name + ".feature-uses", "a target supports at most 256 conditional feature uses"); continue; }
      for (const auto &use : target.featureUses)
      {
        references(use.requiresFeatures, target.name + ".feature-uses.requires-features");
        references(use.excludesFeatures, target.name + ".feature-uses.excludes-features");
        if (use.requiresFeatures.empty() && use.excludesFeatures.empty())
          issue(target.name + ".feature-uses", "a conditional use needs at least one required or excluded feature");
        if (use.requiresFeatures.size() <= featureLimit && use.excludesFeatures.size() <= featureLimit &&
            std::any_of(use.requiresFeatures.begin(), use.requiresFeatures.end(), [&](const auto &name) {
              return std::find(use.excludesFeatures.begin(), use.excludesFeatures.end(), name) != use.excludesFeatures.end();
            }))
          issue(target.name + ".feature-uses", "a conditional use cannot require and exclude the same feature");
        if (!targets.contains(use.target)) issue(target.name + ".feature-uses.target", "unknown conditional target: " + use.target);
        if (use.visibility != UsageVisibility::private_ && use.visibility != UsageVisibility::public_ && use.visibility != UsageVisibility::interface_)
          issue(target.name + ".feature-uses.visibility", "unknown conditional use visibility");
        else if (!visibility_allowed(target.kind, use.visibility))
          issue(target.name + ".feature-uses.visibility", "conditional use visibility is invalid for this target kind");
      }
    }
    if (!result.valid()) return result;
    // Validate the whole feature graph, including currently disabled branches.
    // Iterative removal bounds traversal without recursion or expanded paths.
    std::set<std::string> finished;
    while (finished.size() < features.size())
    {
      const auto before = finished.size();
      for (const auto &[name, feature] : features)
        if (selected(feature->requiresFeatures, finished)) finished.insert(name);
      if (finished.size() == before)
      { issue("features.requires", "native feature dependency graph is cyclic"); break; }
    }
    return result;
  }
  NativeFeatureConfiguration configure_native_features(const NativeProject &project)
  {
    NativeFeatureConfiguration result;
    result.validation = validate_native_project(project);
    if (!result.validation.valid()) return result;
    std::map<std::string, const NativeFeature *> features;
    for (const auto &feature : project.features) features.emplace(feature.name, &feature);
    std::set<std::string> enabled;
    auto pending = project.enabledFeatures;
    while (!pending.empty())
    {
      auto name = std::move(pending.back()); pending.pop_back();
      if (!enabled.insert(name).second) continue;
      const auto &requirements = features.at(name)->requiresFeatures;
      pending.insert(pending.end(), requirements.begin(), requirements.end());
    }
    for (const auto &name : enabled)
      for (const auto &conflict : features.at(name)->conflicts)
        if (enabled.contains(conflict))
          result.validation.issues.push_back({ProjectValidationCode::invalid_feature, "project.features",
              "enabled native features conflict: " + name + " and " + conflict});
    if (!result.validation.valid()) return result;
    result.project = project;
    auto &configured = *result.project;
    configured.enabledFeatures.assign(enabled.begin(), enabled.end());
    std::erase_if(configured.generators, [&](const auto &generator) { return !selected(generator.requiresFeatures, enabled); });
    for (auto &generator : configured.generators) generator.requiresFeatures.clear();
    std::erase_if(configured.members, [&](const auto &member) { return !selected(member.requiresFeatures, enabled); });
    for (auto &member : configured.members) member.requiresFeatures.clear();
    std::erase_if(configured.targets, [&](const auto &target) { return !selected(target.requiresFeatures, enabled); });
    std::set<std::string> available;
    for (auto &target : configured.targets)
    {
      available.insert(target.name);
      for (const auto &use : target.featureUses)
        if (selected(use.requiresFeatures, enabled) && std::none_of(use.excludesFeatures.begin(), use.excludesFeatures.end(),
              [&](const auto &name) { return enabled.contains(name); }))
          target.uses.push_back({use.visibility, use.target});
      std::erase_if(target.localUses, [&](const auto &use) { return !selected(use.requiresFeatures, enabled); });
      for (auto &use : target.localUses) use.requiresFeatures.clear();
      target.requiresFeatures.clear();
      target.featureUses.clear();
    }
    // Registrations on disabled targets are disabled with their owners.
    std::erase_if(configured.tests, [&](const auto &test) {
      return test.command.empty() && !available.contains(test.target);
    });
    auto constraints = validate_native_project(configured);
    if (!constraints.valid())
    {
      result.validation = std::move(constraints);
      result.project.reset();
    }
    return result;
  }
}
