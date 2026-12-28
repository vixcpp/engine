#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/NativeValidation.hpp>
#include "NativeSourceSelectionInternal.hpp"
#include <algorithm>
#include <array>
#include <set>
namespace vix::engine::native
{
  namespace
  {
    constexpr std::array systems{NativeOperatingSystem::linux_, NativeOperatingSystem::windows,
        NativeOperatingSystem::macos, NativeOperatingSystem::android, NativeOperatingSystem::wasi};
    constexpr std::array architectures{NativeArchitecture::x86_64, NativeArchitecture::aarch64,
        NativeArchitecture::x86_32, NativeArchitecture::arm32, NativeArchitecture::riscv64,
        NativeArchitecture::wasm32, NativeArchitecture::wasm64};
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
      return a.empty() || b.empty() || std::any_of(a.begin(), a.end(), [&](T value) {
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
  std::optional<NativeOperatingSystem> parse_native_operating_system(std::string_view value) noexcept
  {
    for (const auto system : systems) if (to_string(system) == value) return system;
    return std::nullopt;
  }
  std::optional<NativeArchitecture> parse_native_architecture(std::string_view value) noexcept
  {
    if (value == "arm64") return NativeArchitecture::aarch64;
    for (const auto architecture : architectures) if (to_string(architecture) == value) return architecture;
    return std::nullopt;
  }
  NativeSourcePlatform native_source_platform_from_identity(std::string_view identity)
  {
    NativeSourcePlatform result;
    const auto separator = identity.find('-');
    if (separator == std::string_view::npos) return result;
    result.architecture = parse_native_architecture(identity.substr(0, separator));
    identity.remove_prefix(separator + 1);
    result.operatingSystem = parse_native_operating_system(identity.substr(0, identity.find('-')));
    return result;
  }
  std::optional<bool> native_source_group_matches(const NativeTarget::SourceGroup &group,
      const NativeSourcePlatform &platform) noexcept
  {
    if (!detail::valid_source_group_condition(group)) return std::nullopt;
    const auto os = matches(group.operatingSystems, platform.operatingSystem);
    const auto arch = matches(group.architectures, platform.architecture);
    if ((os && !*os) || (arch && !*arch)) return false;
    if (!os || !arch) return std::nullopt;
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
      { result.issues.push_back("source-group condition requires a valid, known target OS and architecture: " + target.name); return result; }
      if (*matched) result.sources.insert(result.sources.end(), group.sources.begin(), group.sources.end());
    }
    std::set<std::string> seen;
    for (const auto &source : result.sources)
      if (!seen.insert(source).second)
      { result.issues.push_back("native source selected more than once: " + source); break; }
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
      const auto matched = native_source_group_matches({{}, requirements.operatingSystems, requirements.architectures}, platform);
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
  namespace detail
  {
    bool valid_source_group_condition(const NativeTarget::SourceGroup &group) noexcept
    {
      return (!group.operatingSystems.empty() || !group.architectures.empty()) &&
          group.operatingSystems.size() <= systems.size() && group.architectures.size() <= architectures.size() &&
          valid_axis(group.operatingSystems) && valid_axis(group.architectures);
    }
    bool source_group_conditions_overlap(const NativeTarget::SourceGroup &a, const NativeTarget::SourceGroup &b) noexcept
    { return valid_source_group_condition(a) && valid_source_group_condition(b) &&
        overlaps(a.operatingSystems, b.operatingSystems) && overlaps(a.architectures, b.architectures); }
    bool compile_test_has_single_platform_source(const NativeTarget &target)
    {
      if (target.sourceGroups.empty()) return target.sources.size() + target.configuredSources.size() + target.generatedSources.size() == 1;
      if (target.sourceGroups.size() > 256) return false;
      bool some = false;
      for (const auto system : systems)
        for (const auto architecture : architectures)
        {
          const auto selected = select_native_sources(target, {system, architecture});
          if (!selected.valid() || selected.sources.size() + target.configuredSources.size() + target.generatedSources.size() > 1) return false;
          some = some || !selected.sources.empty() || !target.configuredSources.empty() || !target.generatedSources.empty();
        }
      return some;
    }
  }
}
