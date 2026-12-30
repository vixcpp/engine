#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/NativeValidation.hpp>
#include "NativeSourceSelectionInternal.hpp"
#include "CompilerTargetName.hpp"
#include <algorithm>
#include <array>
#include <set>
namespace vix::engine::native
{
  namespace
  {
    constexpr auto &systems = native_operating_systems;
    constexpr auto &architectures = native_architectures;
    template<class T> bool valid_axis(const std::vector<T> &values) noexcept
    {
      for (std::size_t i = 0; i < values.size(); ++i)
      {
        if (to_string(values[i]) == "unknown") return false;
        for (std::size_t j = 0; j < i; ++j) if (values[i] == values[j]) return false;
      }
      return true;
    }
    template<class T> bool overlaps(const std::vector<T> &a, const std::vector<T> &b) noexcept
    {
      return a.empty() || b.empty() || std::any_of(a.begin(), a.end(), [&](const T &value) {
        return std::find(b.begin(), b.end(), value) != b.end();
      });
    }
    template<class T> std::optional<bool> matches(const std::vector<T> &wanted, const std::optional<T> &actual) noexcept
    {
      if (wanted.empty()) return true;
      if (!actual || to_string(*actual) == "unknown") return std::nullopt;
      return std::find(wanted.begin(), wanted.end(), *actual) != wanted.end();
    }
  }
  std::optional<bool> native_source_group_matches(const NativeTarget::SourceGroup &group,
      const NativeSourcePlatform &platform) noexcept
  {
    if (!detail::valid_source_group_condition(group)) return std::nullopt;
    const auto os = matches(group.operatingSystems, platform.operatingSystem);
    const auto arch = matches(group.architectures, platform.architecture);
    const std::optional<bool> triple = group.compilerTargets.empty() ? std::optional<bool>{true} :
        !detail::valid_compiler_target_name(platform.compilerTarget) ? std::nullopt :
        std::optional<bool>{std::any_of(group.compilerTargets.begin(), group.compilerTargets.end(), [&](const auto &value) {
          return detail::compiler_target_name_parts(value) == detail::compiler_target_name_parts(platform.compilerTarget);
        })};
    const std::optional<bool> api = !group.minimumAndroidApi ? std::optional<bool>{true} :
        !platform.androidApi || *platform.androidApi == 0 ? std::nullopt :
        std::optional<bool>{*platform.androidApi >= *group.minimumAndroidApi};
    if ((os && !*os) || (arch && !*arch) || (triple && !*triple) || (api && !*api)) return false;
    if (!os || !arch || !triple || !api) return std::nullopt;
    return true;
  }
  NativeSourceSelection select_native_sources(const NativeTarget &target, const NativeSourcePlatform &platform)
  {
    NativeSourceSelection result;
    if (target.sourceGroups.size() > 256)
    { result.issues.push_back("a target supports at most 256 source groups"); return result; }
    result.sources = target.sources;
    for (const auto &group : target.sourceGroups)
    {
      const auto matched = native_source_group_matches(group, platform);
      if (!matched)
      { result.issues.push_back("source-group condition requires valid, known target OS, architecture and declared compiler target/API facts: " + target.name); return result; }
      if (*matched) result.sources.insert(result.sources.end(), group.sources.begin(), group.sources.end());
    }
    std::set<std::string> seen;
    for (const auto &source : result.sources)
      if (!seen.insert(source).second)
      { result.issues.push_back("native source selected more than once: " + source); break; }
    return result;
  }
  NativeRequirementSelection select_native_artifact(const NativeTarget &target, const NativeSourcePlatform &platform)
  {
    NativeRequirementSelection result;
    if (target.platformArtifacts.size() > 64 || (target.artifact && !target.platformArtifacts.empty()))
    { result.issues.push_back("platform-artifacts requires at most 64 alternatives and cannot accompany artifact: " + target.name); return result; }
    const NativePlatformArtifact *chosen = nullptr;
    for (const auto &candidate : target.platformArtifacts)
    {
      const auto enabled = native_source_group_matches({{}, candidate.operatingSystems, candidate.architectures,
          candidate.compilerTargets, candidate.minimumAndroidApi}, platform);
      if (!enabled)
      { result.issues.push_back("platform-artifacts requires valid known target platform facts: " + target.name); return result; }
      if (!*enabled) continue;
      if (chosen)
      { result.issues.push_back("platform-artifacts selects more than one imported file: " + target.name); return result; }
      chosen = &candidate;
    }
    if (!target.platformArtifacts.empty() && !chosen)
    { result.issues.push_back("no imported artifact is declared for the selected platform: " + target.name); return result; }
    result.target = target;
    if (chosen)
    {
      result.target->artifact = chosen->file;
      result.target->platformArtifacts.clear();
    }
    return result;
  }

  NativeRequirementSelection select_native_requirements(const NativeTarget &target,
      const NativeSourcePlatform &platform, std::int64_t format)
  {
    NativeRequirementSelection result;
    if ((!target.platformRequirements.empty() && format != 2) || target.platformRequirements.size() > 256)
    { result.issues.push_back("platform requirements need format 2 and at most 256 groups per target"); return result; }
    for (const auto &issue : validate_native_usage_requirements(target, format).issues)
      result.issues.push_back(issue.subject + ": " + issue.message);
    if (!result.issues.empty()) return result;
    result.target = target;
    result.target->platformRequirements.clear();
    for (const auto &requirements : target.platformRequirements)
    {
      const auto matched = native_source_group_matches({{}, requirements.operatingSystems, requirements.architectures, requirements.compilerTargets, requirements.minimumAndroidApi}, platform);
      if (!matched)
      { result.issues.push_back("platform-requirements.when requires valid, known target platform facts: " + target.name); result.target.reset(); return result; }
      if (!*matched) continue;
      const auto append = [](auto &destination, const auto &values) { destination.insert(destination.end(), values.begin(), values.end()); };
      append(result.target->includes, requirements.includes);
      append(result.target->definitions, requirements.definitions);
      append(result.target->systemRequirements, requirements.systemRequirements);
      append(result.target->compileRequirements, requirements.compileRequirements);
    }
    for (const auto &issue : validate_native_usage_requirements(*result.target, format).issues)
      result.issues.push_back(issue.subject + ": " + issue.message);
    if (!result.issues.empty()) result.target.reset();
    return result;
  }
  NativeRequirementSelection select_native_artifact_uses(const NativeTarget &target,
      const NativeSourcePlatform &platform)
  {
    NativeRequirementSelection result;
    if (target.artifactUses.size() > 256)
    { result.issues.push_back("a target supports at most 256 artifact uses: " + target.name); return result; }
    for (const auto &use : target.artifactUses)
      if (use.operatingSystems.size() > native_operating_systems.size() || use.architectures.size() > native_architectures.size())
      { result.issues.push_back("artifact-uses.when exceeds the platform axis budget: " + target.name); return result; }
    result.target = target;
    result.target->artifactUses.clear();
    std::set<std::string> selected;
    for (const auto &use : target.artifactUses)
    {
      const auto enabled = use.operatingSystems.empty() && use.architectures.empty() ? std::optional<bool>{true} :
          native_source_group_matches({{}, use.operatingSystems, use.architectures}, platform);
      if (!enabled)
      { result.issues.push_back("artifact-uses.when requires valid known platform facts: " + target.name); result.target.reset(); return result; }
      if (!*enabled) continue;
      if (use.target.empty() || !selected.insert(use.target).second)
      { result.issues.push_back("artifact-uses selects an empty or duplicate producer: " + target.name); result.target.reset(); return result; }
      result.target->artifactUses.push_back({use.target});
    }
    return result;
  }
  namespace detail
  {
    bool valid_source_group_condition(const NativeTarget::SourceGroup &group) noexcept
    {
      if (group.compilerTargets.size() > 16) return false;
      if (group.minimumAndroidApi && (*group.minimumAndroidApi == 0 || group.operatingSystems.size() != 1 ||
          group.operatingSystems.front() != NativeOperatingSystem::android)) return false;
      for (std::size_t index = 0; index < group.compilerTargets.size(); ++index)
      {
        const auto &value = group.compilerTargets[index];
        if (!detail::valid_compiler_target_name(value)) return false;
        for (std::size_t previous = 0; previous < index; ++previous)
          if (detail::compiler_target_name_parts(group.compilerTargets[previous]) == detail::compiler_target_name_parts(value)) return false;
      }
      return (!group.operatingSystems.empty() || !group.architectures.empty() || !group.compilerTargets.empty()) &&
          group.operatingSystems.size() <= systems.size() && group.architectures.size() <= architectures.size() &&
          valid_axis(group.operatingSystems) && valid_axis(group.architectures);
    }
    bool source_group_conditions_overlap(const NativeTarget::SourceGroup &a, const NativeTarget::SourceGroup &b) noexcept
    { return valid_source_group_condition(a) && valid_source_group_condition(b) &&
        overlaps(a.operatingSystems, b.operatingSystems) && overlaps(a.architectures, b.architectures) &&
        (a.compilerTargets.empty() || b.compilerTargets.empty() || std::any_of(a.compilerTargets.begin(), a.compilerTargets.end(), [&](const auto &left) {
          return std::any_of(b.compilerTargets.begin(), b.compilerTargets.end(), [&](const auto &right) {
            return detail::compiler_target_name_parts(left) == detail::compiler_target_name_parts(right);
          });
        })); }
    bool compile_test_has_single_platform_source(const NativeTarget &target)
    {
      if (target.sourceGroups.empty()) return target.sources.size() + target.configuredSources.size() + target.generatedSources.size() == 1;
      if (target.sourceGroups.size() > 256) return false;
      const auto fixed = target.sources.size() + target.configuredSources.size() + target.generatedSources.size();
      if (fixed > 1) return false;
      bool some = fixed != 0;
      for (std::size_t index = 0; index < target.sourceGroups.size(); ++index)
      {
        const auto &group = target.sourceGroups[index];
        if (!valid_source_group_condition(group) || group.sources.size() > 1 || (fixed && !group.sources.empty())) return false;
        if (group.sources.empty()) continue;
        some = true;
        for (std::size_t previous = 0; previous < index; ++previous)
          if (!target.sourceGroups[previous].sources.empty() && source_group_conditions_overlap(group, target.sourceGroups[previous])) return false;
      }
      return some;
    }
  }
}
