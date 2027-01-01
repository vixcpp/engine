#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/NativePublicHeaders.hpp>
#include "NativeCompileRequirements.hpp"
#include "PortableOutputPath.hpp"
#include "NativeMacroDefinition.hpp"
#include <vix/engine/NativeTargetResolution.hpp>
#include "ConfiguredHeaderTemplate.hpp"
#include "NativeSourceSelectionInternal.hpp"
#include "NativeFeatureNames.hpp"
#include <vix/engine/NativeFeatures.hpp>
#include <vix/engine/NativeGeneration.hpp>
#include <set>
#include <map>
#include <algorithm>
#include <array>
#include <bitset>
#include <cctype>
#include <iterator>
#include <unordered_map>
#include <unordered_set>
#include <utility>
namespace vix::engine::native
{
  bool is_valid_framework_name(std::string_view name) noexcept
  {
    if (name.empty() || name.size() > 128) return false;
    const auto alphanumeric = [](char value) {
      return (value >= 'A' && value <= 'Z') || (value >= 'a' && value <= 'z') ||
          (value >= '0' && value <= '9') || value == '_';
    };
    if (!alphanumeric(name.front())) return false;
    return std::all_of(name.begin(), name.end(), [&](char value) {
      return alphanumeric(value) || value == '.' || value == '+' || value == '-';
    });
  }
  std::optional<SystemRequirement> parse_native_system_requirement(std::string_view name,
      UsageVisibility visibility)
  {
    if (visibility != UsageVisibility::private_ && visibility != UsageVisibility::public_ &&
        visibility != UsageVisibility::interface_) return std::nullopt;
    if (name.starts_with("framework:"))
    {
      const auto bundle = name.substr(10);
      if (!is_valid_framework_name(bundle)) return std::nullopt;
      return SystemRequirement{visibility, SystemRequirementKind::apple_framework, std::string{bundle}};
    }
    for (const auto kind : {SystemRequirementKind::threads, SystemRequirementKind::math,
        SystemRequirementKind::windows_sockets, SystemRequirementKind::windows_crypto,
        SystemRequirementKind::windows_advapi, SystemRequirementKind::dynamic_loader,
        SystemRequirementKind::windows_user, SystemRequirementKind::windows_gdi})
      if (name == to_string(kind)) return SystemRequirement{visibility, kind, {}};
    return std::nullopt;
  }
  namespace
  {
    void add(ProjectValidationResult &result, ProjectValidationCode code,
             std::string subject, std::string message)
    { result.issues.push_back({code, std::move(subject), std::move(message)}); }
    bool alnum(char c) noexcept
    { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }
    bool is_compiled(TargetKind kind) noexcept { return kind != TargetKind::interface_library; }

    bool valid_target_kind(TargetKind kind) noexcept
    {
      return kind == TargetKind::executable || kind == TargetKind::static_library ||
        kind == TargetKind::shared_library || kind == TargetKind::interface_library;
    }

    bool valid_visibility(UsageVisibility visibility) noexcept
    {
      return visibility == UsageVisibility::private_ || visibility == UsageVisibility::public_ || visibility == UsageVisibility::interface_;
    }

    bool valid_standard(CxxStandard standard) noexcept
    {
      return standard == CxxStandard::cxx20 || standard == CxxStandard::cxx23;
    }

    bool valid_c_standard(CStandard standard) noexcept
    {
      return standard == CStandard::c99 || standard == CStandard::c11 ||
        standard == CStandard::c17;
    }

    std::string visibility_name(UsageVisibility visibility)
    {
      switch (visibility)
      {
      case UsageVisibility::private_: return "private";
      case UsageVisibility::public_: return "public";
      case UsageVisibility::interface_: return "interface";
      }
      return "unknown";
    }

    template<class Requirements>
    void validate_usage(ProjectValidationResult &result, std::int64_t format,
        TargetKind kind, bool imported, const std::string &subject, const Requirements &usage)
    {
      for (const auto &include : usage.includes)
        if (include.system && format != 2)
          add(result, ProjectValidationCode::invalid_compile_requirement, subject + ".system-includes", "system includes require format 2");
      for (const auto &requirement : usage.systemRequirements)
      {
        if (format != 2 || to_string(requirement.kind) == "unknown")
          add(result, ProjectValidationCode::invalid_system_requirement, subject + ".system",
              "system requirements need format 2 and a supported system capability");
        if (requirement.kind == SystemRequirementKind::apple_framework ? !is_valid_framework_name(requirement.name) : !requirement.name.empty())
          add(result, ProjectValidationCode::invalid_system_requirement, subject + ".system",
              "framework requirements need a portable bundle name; other system capabilities do not accept names");
        if (!valid_visibility(requirement.visibility) || !visibility_allowed(kind, requirement.visibility))
          add(result, ProjectValidationCode::invalid_visibility, subject + ".system",
              "system requirement visibility is invalid for this target kind");
      }
      std::array<NativeCompileOptions, 3> compileScopes;
      for (const auto &requirement : usage.compileRequirements)
      {
        const auto &options = requirement.options;
        const auto field = subject + ".compile";
        if (format != 2 || !valid_visibility(requirement.visibility) ||
            !visibility_allowed(kind, requirement.visibility))
          add(result, ProjectValidationCode::invalid_compile_requirement, field,
              "compile requirements need format 2 and a visibility permitted by the target kind");
        if (imported && requirement.visibility == UsageVisibility::private_)
          add(result, ProjectValidationCode::invalid_compile_requirement, field,
              "imported targets have no private compilation");
        if (options.warnings && *options.warnings != NativeWarningMode::default_ &&
            *options.warnings != NativeWarningMode::strict && *options.warnings != NativeWarningMode::omit)
          add(result, ProjectValidationCode::invalid_compile_requirement, field,
              "warning policy must be default, strict or omit");
        if (options.msvcRuntime && to_string(*options.msvcRuntime) == "unknown")
          add(result, ProjectValidationCode::invalid_compile_requirement, field + ".msvc-runtime",
              "MSVC runtime must be dynamic, dynamic-debug, static or static-debug");
        if (!detail::valid_native_warning_options(options.gnuWarningOptions, false) ||
            !detail::valid_native_warning_options(options.msvcWarningOptions, true))
          add(result, ProjectValidationCode::invalid_compile_requirement, field + ".warning-options",
              "warning options must be bounded, distinct enabling options of the declared compiler dialect");
        if (valid_visibility(requirement.visibility))
          if (const auto conflict = detail::merge_compile_options(options,
              compileScopes[static_cast<std::size_t>(requirement.visibility)], true))
            add(result, ProjectValidationCode::invalid_compile_requirement, field,
                "contradictory declarations in one compile scope: " + std::string{*conflict});
      }
      for (const auto &group : usage.includes)
      {
        if (imported && group.visibility == UsageVisibility::private_)
          add(result, ProjectValidationCode::invalid_imported_target, subject + ".includes",
              "imported targets have no private compilation; expose headers as public/interface requirements");
        if (!valid_visibility(group.visibility)) add(result, ProjectValidationCode::invalid_visibility, subject, "unknown include visibility");
        if (!visibility_allowed(kind, group.visibility))
          add(result, ProjectValidationCode::invalid_visibility, subject, "include visibility '" + visibility_name(group.visibility) + "' is invalid for this target kind");
      }
      for (const auto &group : usage.definitions)
      {
        if (imported && group.visibility == UsageVisibility::private_)
          add(result, ProjectValidationCode::invalid_imported_target, subject + ".definitions",
              "imported targets have no private compilation; expose definitions as public/interface requirements");
        if (!valid_visibility(group.visibility)) add(result, ProjectValidationCode::invalid_visibility, subject, "unknown definition visibility");
        if (!visibility_allowed(kind, group.visibility))
          add(result, ProjectValidationCode::invalid_visibility, subject, "definition visibility '" + visibility_name(group.visibility) + "' is invalid for this target kind");
        for (const auto &definition : group.values)
        {
          const auto equal = definition.find('=');
          const std::string_view macro(definition.data(), equal == std::string::npos ? definition.size() : equal);
          const auto identifier = detail::native_macro_identifier(definition);
          if (!identifier || *identifier != macro || definition.starts_with("-D") || definition.starts_with("/D"))
            add(result, ProjectValidationCode::invalid_compile_definition, subject, "compile definition must be a logical NAME or NAME=value, not a compiler option");
        }
      }
    }

    void visit_target(const std::string &name,
                      const std::unordered_map<std::string, const NativeTarget *> &targets,
                      std::unordered_map<std::string, int> &state,
                      std::vector<std::string> &stack,
                      ProjectValidationResult &result)
    {
      std::vector<std::size_t> edges{0};
      stack.push_back(name);
      state[name] = 1;
      while (!stack.empty())
      {
        const auto &current = stack.back();
        const auto &uses = targets.at(current)->uses;
        auto &edge = edges.back();
        if (edge == uses.size())
        {
          state[current] = 2;
          stack.pop_back();
          edges.pop_back();
          continue;
        }
        const auto &dependency = uses[edge++].target;
        if (!targets.contains(dependency)) continue;
        if (state[dependency] == 0)
        {
          state[dependency] = 1;
          stack.push_back(dependency);
          edges.push_back(0);
        }
        else if (state[dependency] == 1)
        {
          const auto begin = std::find(stack.begin(), stack.end(), dependency);
          std::string cycle;
          for (auto it = begin; it != stack.end(); ++it)
          {
            if (!cycle.empty()) cycle += " -> ";
            cycle += *it;
          }
          cycle += " -> " + dependency;
          add(result, ProjectValidationCode::target_cycle, current,
              "target dependency cycle: " + cycle);
        }
      }
    }

    void validate_project_paths(const NativeProject &project, ProjectValidationResult &result)
    {
      for (const auto &target : project.targets)
      {
        auto headers = validate_native_public_header_declarations(target, project.format);
        result.issues.insert(result.issues.end(), std::make_move_iterator(headers.issues.begin()),
            std::make_move_iterator(headers.issues.end()));
        std::unordered_set<std::string> sources;
        for (const auto &source : target.sources)
        {
          const auto normalized = normalize_project_relative_path(source);
          if (normalized.empty()) add(result, ProjectValidationCode::invalid_path, target.name, "source must be a normalized project-relative path that stays within the project root");
          else if (!sources.insert(normalized).second) add(result, ProjectValidationCode::duplicate_source, target.name, "duplicate normalized source path: " + normalized);
        }
        std::map<std::string, std::bitset<256>> conditionalSources;
        if (target.sourceGroups.size() <= 256)
        {
          // Compare bounded predicates once, rather than revalidating every
          // triple list for every source repeated across platform providers.
          std::array<std::bitset<256>, 256> overlaps;
          for (std::size_t index = 0; index < target.sourceGroups.size(); ++index)
            for (std::size_t previous = 0; previous <= index; ++previous)
              if (detail::source_group_conditions_overlap(target.sourceGroups[index], target.sourceGroups[previous]))
              { overlaps[index].set(previous); overlaps[previous].set(index); }
          for (std::size_t index = 0; index < target.sourceGroups.size(); ++index)
          {
            const auto &group = target.sourceGroups[index];
            for (const auto &source : group.sources)
            {
              const auto normalized = normalize_project_relative_path(source);
              if (normalized.empty())
              { add(result, ProjectValidationCode::invalid_path, target.name + ".source-groups", "conditional sources must remain project-relative"); continue; }
              if (sources.contains(normalized))
                add(result, ProjectValidationCode::duplicate_source, target.name, "conditional source duplicates an unconditional source: " + normalized);
              auto &previous = conditionalSources[normalized];
              if ((previous & overlaps[index]).any())
                add(result, ProjectValidationCode::duplicate_source, target.name, "conditional source groups overlap for source: " + normalized);
              previous.set(index);
            }
          }
        }
        if (target.artifact && normalize_project_relative_path(*target.artifact).empty())
          add(result, ProjectValidationCode::invalid_path, target.name + ".artifact",
              "imported artifact must be a project-relative path that remains inside the project root");
        if (target.platformArtifacts.size() <= 64)
          for (const auto &candidate : target.platformArtifacts)
            if (normalize_project_relative_path(candidate.file).empty())
              add(result, ProjectValidationCode::invalid_path, target.name + ".platform-artifacts.file",
                  "imported artifact must be project-relative and remain inside the project root");
        for (const auto &includes : target.includes)
          for (const auto &path : includes.paths)
            if (path != "." && normalize_project_relative_path(path).empty())
              add(result, ProjectValidationCode::invalid_path, target.name, "include path must be project-relative and remain inside project root: " + path);
        if (target.platformRequirements.size() <= 256)
          for (const auto &requirements : target.platformRequirements)
            for (const auto &includes : requirements.includes)
              for (const auto &path : includes.paths)
                if (path != "." && normalize_project_relative_path(path).empty())
                  add(result, ProjectValidationCode::invalid_path, target.name + ".platform-requirements.includes",
                      "conditional include path must be project-relative and remain inside project root: " + path);
      }
    }
  }
  std::string normalize_project_relative_path(std::string_view input)
  {
    if (input.empty() || input.front() == '/' || input.find('\0') != std::string_view::npos ||
        input.find('\\') != std::string_view::npos || input.find(':') != std::string_view::npos)
      return {};
    std::vector<std::string_view> parts;
    std::size_t begin = 0;
    while (begin <= input.size())
    {
      const auto end = input.find('/', begin);
      const auto part = input.substr(begin, end == std::string_view::npos ? input.size() - begin : end - begin);
      if (part.empty()) return {};
      if (part == ".") {}
      else if (part == "..")
      {
        if (parts.empty()) return {};
        parts.pop_back();
      }
      else parts.push_back(part);
      if (end == std::string_view::npos) break;
      begin = end + 1;
    }
    if (parts.empty()) return {};
    std::string result;
    for (const auto part : parts)
    {
      if (!result.empty()) result.push_back('/');
      result.append(part);
    }
    return result;
  }

  std::string_view to_string(ProjectValidationCode code) noexcept
  {
    switch (code)
    {
    case ProjectValidationCode::unsupported_format: return "unsupported_format";
    case ProjectValidationCode::invalid_project_name: return "invalid_project_name";
    case ProjectValidationCode::invalid_target_name: return "invalid_target_name";
    case ProjectValidationCode::invalid_target_kind_semantics: return "invalid_target_kind_semantics";
    case ProjectValidationCode::duplicate_target: return "duplicate_target";
    case ProjectValidationCode::invalid_target_sources: return "invalid_target_sources";
    case ProjectValidationCode::duplicate_source: return "duplicate_source";
    case ProjectValidationCode::invalid_path: return "invalid_path";
    case ProjectValidationCode::invalid_cxx_standard: return "invalid_cxx_standard";
    case ProjectValidationCode::invalid_c_standard: return "invalid_c_standard";
    case ProjectValidationCode::invalid_language: return "invalid_language";
    case ProjectValidationCode::invalid_visibility: return "invalid_visibility";
    case ProjectValidationCode::invalid_compile_definition: return "invalid_compile_definition";
    case ProjectValidationCode::unknown_target: return "unknown_target";
    case ProjectValidationCode::self_dependency: return "self_dependency";
    case ProjectValidationCode::target_cycle: return "target_cycle";
    case ProjectValidationCode::invalid_test: return "invalid_test";
    case ProjectValidationCode::invalid_requirement: return "invalid_requirement";
    case ProjectValidationCode::invalid_workspace_member: return "invalid_workspace_member";
    case ProjectValidationCode::invalid_local_use: return "invalid_local_use";
    case ProjectValidationCode::invalid_imported_target: return "invalid_imported_target";
    case ProjectValidationCode::invalid_system_requirement: return "invalid_system_requirement";
    case ProjectValidationCode::invalid_compile_requirement: return "invalid_compile_requirement";
    case ProjectValidationCode::invalid_configured_header: return "invalid_configured_header";
    case ProjectValidationCode::invalid_configured_source: return "invalid_configured_source";
    case ProjectValidationCode::invalid_source_condition: return "invalid_source_condition";
    case ProjectValidationCode::invalid_generator: return "invalid_generator";
    case ProjectValidationCode::invalid_feature: return "invalid_feature";
    }
    return "unknown_constraint";
  }

  bool visibility_allowed(TargetKind kind, UsageVisibility visibility) noexcept
  {
    if (kind == TargetKind::executable) return visibility == UsageVisibility::private_;
    if (kind == TargetKind::interface_library) return visibility == UsageVisibility::interface_;
    return true;
  }
  ProjectValidationResult validate_native_workspace_members(const NativeProject &project)
  {
    ProjectValidationResult result;
    if (!project.members.empty() && project.format != 2)
      add(result, ProjectValidationCode::invalid_workspace_member, "workspace", "workspace declarations require format 2");
    std::unordered_set<std::string> memberNames;
    for (const auto &member : project.members)
    {
      if (member.name.empty() || !std::all_of(member.name.begin(), member.name.end(),
          [](char c) { return alnum(c) || c == '_' || c == '-'; }) || !memberNames.insert(member.name).second)
        add(result, ProjectValidationCode::invalid_workspace_member, "workspace.members", "workspace member names must be unique nonempty ASCII identifiers using letters, digits, '_' or '-'");
      if (normalize_project_relative_path(member.path).empty())
        add(result, ProjectValidationCode::invalid_workspace_member, member.name, "workspace member path must remain within the workspace root and name a subdirectory");
      if (member.features)
      {
        const auto field = "workspace.members." + member.name + ".features";
        if (member.features->size() > 256)
        { add(result, ProjectValidationCode::invalid_feature, field, "a member feature selection supports at most 256 names"); continue; }
        std::set<std::string> selected;
        for (const auto &name : *member.features)
          if (!detail::valid_feature_name(name) || !selected.insert(name).second)
            add(result, ProjectValidationCode::invalid_feature, field, "member feature names must be unique ASCII identifiers of 1 to 128 bytes");
      }
    }
    return result;
  }

  ProjectValidationResult validate_native_usage_requirements(const NativeTarget &target, std::int64_t format)
  {
    ProjectValidationResult result;
    validate_usage(result, format, target.kind, native_target_is_imported(target), target.name, target);
    if ((!target.platformRequirements.empty() && format != 2) || target.platformRequirements.size() > 256)
      add(result, ProjectValidationCode::invalid_source_condition, target.name + ".platform-requirements",
          "platform requirements need format 2 and at most 256 groups per target");
    if (target.platformRequirements.size() <= 256)
      for (std::size_t index = 0; index < target.platformRequirements.size(); ++index)
      {
        const auto &requirements = target.platformRequirements[index];
        const auto field = target.name + ".platform-requirements[" + std::to_string(index) + "]";
        if (!detail::valid_source_group_condition({{}, requirements.operatingSystems, requirements.architectures, requirements.compilerTargets, requirements.minimumAndroidApi}))
          add(result, ProjectValidationCode::invalid_source_condition, field + ".when",
              "platform requirements need bounded, unique OS/architecture/triple values and valid Android API constraints");
        if (requirements.includes.empty() && requirements.definitions.empty() && requirements.systemRequirements.empty() && requirements.compileRequirements.empty())
          add(result, ProjectValidationCode::invalid_compile_requirement, field, "a platform requirement group must declare usage requirements");
        validate_usage(result, format, target.kind, native_target_is_imported(target), field, requirements);
      }
    return result;
  }

  ProjectValidationResult validate_native_project(const NativeProject &project)
  {
    auto result = validate_native_feature_declarations(project);
    auto generation = validate_native_generation_declarations(project);
    result.issues.insert(result.issues.end(), std::make_move_iterator(generation.issues.begin()), std::make_move_iterator(generation.issues.end()));
    if (project.format != 1 && project.format != 2)
      add(result, ProjectValidationCode::unsupported_format, "format", "native project format must be 1 or 2");
    if (project.cStandard && (project.format < 2 || !valid_c_standard(*project.cStandard)))
      add(result, ProjectValidationCode::invalid_c_standard, "project.c-standard", "C standard requires format 2 and c99, c11, or c17");
    if (project.name.empty()) add(result, ProjectValidationCode::invalid_project_name, "project.name", "project name must be nonempty");
    auto members = validate_native_workspace_members(project);
    result.issues.insert(result.issues.end(), std::make_move_iterator(members.issues.begin()),
        std::make_move_iterator(members.issues.end()));
    if (project.cxxStandard && !valid_standard(*project.cxxStandard))
      add(result, ProjectValidationCode::invalid_cxx_standard, "project.cxx-standard", "project C++ standard must be c++20 or c++23");
    std::unordered_map<std::string, const NativeTarget *> targets;
    for (const auto &target : project.targets)
    {
      const auto artifactField = target.name + (target.outputName ? ".output-name" : target.libraryPrefix ? ".library-prefix" : ".shared-version");
      const auto validStem = [](std::string_view name) {
        return !name.empty() && name.size() <= 128 && name.find('/') == name.npos && !detail::portable_output_path_issue(name);
      };
      if ((target.outputName || target.libraryPrefix || target.sharedVersion) &&
          (project.format != 2 || native_target_is_imported(target) || target.kind == TargetKind::interface_library))
        add(result, ProjectValidationCode::invalid_target_kind_semantics, artifactField,
            "native artifact naming requires format 2 and a locally compiled target");
      if (target.outputName && !validStem(*target.outputName))
        add(result, ProjectValidationCode::invalid_path, artifactField, "output-name must be one portable filename component of at most 128 bytes");
      if (target.libraryPrefix && ((target.kind != TargetKind::static_library && target.kind != TargetKind::shared_library) ||
          (!target.libraryPrefix->empty() && !validStem(*target.libraryPrefix))))
        add(result, ProjectValidationCode::invalid_target_kind_semantics, target.name + ".library-prefix",
            "library-prefix requires a local library and an empty or portable filename prefix");
      if (target.sharedVersion)
      {
        const auto versionNumber = [](std::string_view text) {
          if (text.empty() || text.size() > 43) return false;
          unsigned components = 0;
          for (std::size_t start = 0; start < text.size();)
          {
            const auto end = text.find('.', start);
            const auto part = text.substr(start, end == text.npos ? text.size() - start : end - start);
            if (++components > 4 || part.empty() || part.size() > 10 || (part.size() > 1 && part.front() == '0') ||
                !std::all_of(part.begin(), part.end(), [](char ch) { return ch >= '0' && ch <= '9'; })) return false;
            if (end == text.npos) return true;
            start = end + 1;
          }
          return false;
        };
        if (target.kind != TargetKind::shared_library || !versionNumber(target.sharedVersion->version) || !versionNumber(target.sharedVersion->abi))
          add(result, ProjectValidationCode::invalid_target_kind_semantics, target.name + ".shared-version",
              "shared-version requires a local shared library and explicit version/abi values of one to four canonical decimal components");
      }
      if ((target.outputName || target.libraryPrefix || target.sharedVersion) &&
          target.outputName.value_or(target.name).size() +
              (target.kind == TargetKind::executable ? 4 : target.libraryPrefix.value_or("lib").size() + 4) +
              (target.sharedVersion ? 1 + std::max(target.sharedVersion->version.size(), target.sharedVersion->abi.size()) : 0) > 255)
        add(result, ProjectValidationCode::invalid_path, artifactField, "the complete native artifact filename must fit within 255 bytes");
      if (project.format != 2 && !target.defaultBuild)
        add(result, ProjectValidationCode::invalid_target_kind_semantics, target.name + ".default-build", "default build selection requires format 2");
      if (target.cStandard && (project.format < 2 || !valid_c_standard(*target.cStandard)))
        add(result, ProjectValidationCode::invalid_c_standard, target.name, "C standard requires format 2 and c99, c11, or c17");
      if (target.language && (project.format < 2 ||
          (*target.language != NativeLanguage::c && *target.language != NativeLanguage::cxx)))
        add(result, ProjectValidationCode::invalid_language, target.name, "source language requires format 2 and c or c++");
      if (target.kind == TargetKind::interface_library && target.language)
        add(result, ProjectValidationCode::invalid_language, target.name, "interface targets cannot select a compilation language");
      if (!valid_target_kind(target.kind)) add(result, ProjectValidationCode::invalid_target_kind_semantics, target.name, "unsupported native target kind");
      if (target.cxxStandard && !valid_standard(*target.cxxStandard))
        add(result, ProjectValidationCode::invalid_cxx_standard, target.name, "target C++ standard must be c++20 or c++23");
      if (target.name.empty()) add(result, ProjectValidationCode::invalid_target_name, "target", "target name must be nonempty");
      if (!targets.emplace(target.name, &target).second)
        add(result, ProjectValidationCode::duplicate_target, target.name, "target names must be unique");
      if (is_compiled(target.kind) && target.sources.empty() && target.sourceGroups.empty() && target.configuredSources.empty() && target.generatedSources.empty() && !native_target_is_imported(target))
        add(result, ProjectValidationCode::invalid_target_sources, target.name, "compiled targets require at least one source");
      if ((target.artifactRole != NativeBuildRole::target && target.artifactRole != NativeBuildRole::host) ||
          (target.artifactRole == NativeBuildRole::host && (!native_target_is_imported(target) || project.format != 2)))
        add(result, ProjectValidationCode::invalid_imported_target, target.name + ".artifact-role", "host artifact role requires a format-2 imported library");
      if (target.platformArtifacts.size() > 64 || (target.artifact && !target.platformArtifacts.empty()))
        add(result, ProjectValidationCode::invalid_imported_target, target.name + ".platform-artifacts",
            "platform-artifacts supports at most 64 alternatives and cannot accompany artifact");
      if (target.platformArtifacts.size() <= 64)
      {
        std::vector<NativeTarget::SourceGroup> conditions;
        for (const auto &candidate : target.platformArtifacts)
        {
          NativeTarget::SourceGroup condition{{}, candidate.operatingSystems, candidate.architectures,
              candidate.compilerTargets, candidate.minimumAndroidApi};
          if (!detail::valid_source_group_condition(condition))
            add(result, ProjectValidationCode::invalid_source_condition, target.name + ".platform-artifacts.when",
                "imported platform artifacts require valid bounded platform predicates");
          if (std::any_of(conditions.begin(), conditions.end(), [&](const auto &previous) {
                return detail::source_group_conditions_overlap(previous, condition);
              }))
            add(result, ProjectValidationCode::invalid_imported_target, target.name + ".platform-artifacts",
                "imported platform artifact predicates overlap");
          conditions.push_back(std::move(condition));
        }
      }
      if (native_target_is_imported(target))
      {
        if (project.format != 2 || (target.kind != TargetKind::static_library && target.kind != TargetKind::shared_library) ||
            !target.sources.empty() || !target.sourceGroups.empty() || !target.configuredSources.empty() || !target.generatedSources.empty() || target.cStandard || target.cxxStandard)
          add(result, ProjectValidationCode::invalid_imported_target, target.name + ".artifact",
              "imported artifacts require format 2, a static/shared library kind, no sources and no compilation standard");
        if (target.kind == TargetKind::shared_library && !target.runtime)
          add(result, ProjectValidationCode::invalid_imported_target, target.name + ".runtime",
              "imported shared libraries require an explicit runtime name and platform dependency contract");
      }
      if (target.runtime)
      {
        if (project.format != 2 || !native_target_is_imported(target) || target.kind != TargetKind::shared_library ||
            !validStem(target.runtime->name) || target.runtime->system.size() > 32)
          add(result, ProjectValidationCode::invalid_imported_target, target.name + ".runtime",
              "runtime requires a format-2 imported shared library, a portable loader name and at most 32 system names");
        if (target.runtime->file && normalize_project_relative_path(*target.runtime->file).empty())
          add(result, ProjectValidationCode::invalid_imported_target, target.name + ".runtime.file",
              "runtime file must be relative, normalized, and remain inside the source project");
        std::set<std::string> systems;
        for (const auto &name : target.runtime->system)
          if (!validStem(name) || !systems.insert(name).second)
            add(result, ProjectValidationCode::invalid_imported_target, target.name + ".runtime.system",
                "runtime system dependencies must be unique portable library names");
      }
      if (target.kind == TargetKind::interface_library && (!target.sources.empty() || !target.sourceGroups.empty()))
        add(result, ProjectValidationCode::invalid_target_sources, target.name, "interface targets cannot declare compiled sources");
      if ((!target.sourceGroups.empty() && project.format != 2) || target.sourceGroups.size() > 256)
        add(result, ProjectValidationCode::invalid_source_condition, target.name + ".source-groups", "source groups require format 2 and at most 256 groups per target");
      if (target.sourceGroups.size() <= 256)
      {
        for (const auto &group : target.sourceGroups)
        {
          if (group.sources.empty())
            add(result, ProjectValidationCode::invalid_target_sources, target.name + ".source-groups", "source groups require a nonempty source list");
          if (!detail::valid_source_group_condition(group))
            add(result, ProjectValidationCode::invalid_source_condition, target.name + ".source-groups.when", "source groups require bounded, unique OS/architecture/triple values and valid Android API constraints");
        }
      }
      auto requirements = validate_native_usage_requirements(target, project.format);
      result.issues.insert(result.issues.end(), std::make_move_iterator(requirements.issues.begin()), std::make_move_iterator(requirements.issues.end()));
      if ((target.interproceduralOptimization || !target.interproceduralOptimizationProfiles.empty()) &&
          (project.format != 2 || target.kind == TargetKind::interface_library || native_target_is_imported(target)))
        add(result, ProjectValidationCode::invalid_compile_requirement, target.name + ".interprocedural-optimization",
            "interprocedural optimization requires format 2 and a locally compiled target");
      if (target.interproceduralOptimization && !target.interproceduralOptimizationProfiles.empty())
        add(result, ProjectValidationCode::invalid_compile_requirement, target.name + ".interprocedural-optimization",
            "choose either a common boolean or explicit profile selections, not both");
      if (target.configuredHeaders.size() > 256)
        add(result, ProjectValidationCode::invalid_configured_header, target.name + ".configured-headers", "a target supports at most 256 configured headers");
      std::set<std::string> configuredNames;
      for (const auto &header : target.configuredHeaders)
      {
        const auto field = target.name + ".configured-headers";
        auto name = header.output;
        for (auto &ch : name) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        if (!configuredNames.insert(name).second)
          add(result, ProjectValidationCode::invalid_configured_header, field, "configured output names must be unique ignoring ASCII case within a target");
        if (project.format != 2 || !valid_visibility(header.visibility) || !visibility_allowed(target.kind, header.visibility))
          add(result, ProjectValidationCode::invalid_configured_header, field, "configured headers require format 2 and a visibility permitted by the target kind");
        if (native_target_is_imported(target) && header.visibility == UsageVisibility::private_)
          add(result, ProjectValidationCode::invalid_configured_header, field, "imported targets have no private compilation");
        if (const auto issue = detail::configured_header_issue(header))
          add(result, ProjectValidationCode::invalid_configured_header, field, *issue);
      }
      if (target.configuredSources.size() > 256)
        add(result, ProjectValidationCode::invalid_configured_source, target.name + ".configured-sources", "a target supports at most 256 configured sources");
      std::set<std::string> configuredSourceNames;
      for (const auto &source : target.configuredSources)
      {
        const auto field = target.name + ".configured-sources";
        auto name = source.output;
        for (auto &ch : name) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        if (!configuredSourceNames.insert(name).second)
          add(result, ProjectValidationCode::invalid_configured_source, field, "configured source output names must be unique ignoring ASCII case within a target");
        if (project.format != 2 || target.kind == TargetKind::interface_library || native_target_is_imported(target))
          add(result, ProjectValidationCode::invalid_configured_source, field, "configured sources require format 2 and a locally compiled target");
        if (const auto issue = detail::configured_source_issue(source))
          add(result, ProjectValidationCode::invalid_configured_source, field, *issue);
      }
      for (const auto &use : target.uses)
      {
        if (!valid_visibility(use.visibility)) add(result, ProjectValidationCode::invalid_visibility, target.name, "unknown target-use visibility");
        if (!visibility_allowed(target.kind, use.visibility))
          add(result, ProjectValidationCode::invalid_visibility, target.name, "target-use visibility '" + visibility_name(use.visibility) + "' is invalid for this target kind");
        if (use.target == target.name) add(result, ProjectValidationCode::self_dependency, target.name, "target cannot use itself");
      }
      for (const auto &use : target.packageUses)
      {
        if (!valid_visibility(use.visibility)) add(result, ProjectValidationCode::invalid_visibility, target.name, "unknown package-use visibility");
        if (!visibility_allowed(target.kind, use.visibility))
          add(result, ProjectValidationCode::invalid_visibility, target.name, "package-use visibility '" + visibility_name(use.visibility) + "' is invalid for this target kind");
      }
      for (const auto &use : target.localUses)
      {
        if (project.format != 2 || !valid_visibility(use.visibility) || !visibility_allowed(target.kind, use.visibility))
          add(result, ProjectValidationCode::invalid_local_use, target.name, "local target uses require format 2 and a visibility permitted by the target kind");
        if (use.member.empty() || use.target.empty() || use.member.find('\0') != std::string::npos || use.target.find('\0') != std::string::npos)
          add(result, ProjectValidationCode::invalid_local_use, target.name, "local target uses require nonempty member and target identities");
      }

      std::unordered_set<std::string> sdkComponents;
      for (const auto &requirement : target.sdkRequirements)
      {
        const bool permitted = target.kind == TargetKind::interface_library
          ? requirement.visibility == UsageVisibility::public_
          : visibility_allowed(target.kind, requirement.visibility);
        if (!permitted)
          add(result, ProjectValidationCode::invalid_visibility, target.name,
              "SDK requirement visibility is invalid for this target kind");
        if (requirement.component.empty() ||
            !std::all_of(requirement.component.begin(), requirement.component.end(),
              [](unsigned char c) { return std::isalnum(c) || c == '_'; }))
          add(result, ProjectValidationCode::invalid_requirement, target.name,
              "SDK component name must be a nonempty identifier");
        if (!sdkComponents.insert(requirement.component).second)
          add(result, ProjectValidationCode::invalid_requirement, target.name,
              "SDK component is declared more than once with conflicting or duplicate visibility");
      }
    }

    bool hasArtifactDefinitions = false;
    bool hasArtifactUses = false;
    bool boundedArtifactUses = true;
    for (const auto &target : project.targets)
    {
      if (target.artifactUses.empty()) continue;
      hasArtifactUses = true;
      const auto field = target.name + ".artifact-uses";
      if (target.artifactUses.size() > 256)
      { boundedArtifactUses = false; add(result, ProjectValidationCode::invalid_requirement, field, "a target supports at most 256 artifact uses"); continue; }
      if (project.format != 2)
        add(result, ProjectValidationCode::invalid_requirement, field, "artifact uses require format 2");
      for (std::size_t index = 0; index < target.artifactUses.size(); ++index)
      {
        const auto &use = target.artifactUses[index];
        if (use.operatingSystems.size() > native_operating_systems.size() || use.architectures.size() > native_architectures.size())
        { boundedArtifactUses = false; add(result, ProjectValidationCode::invalid_source_condition, field + ".when", "artifact predicate exceeds platform axis bounds"); continue; }
        const NativeTarget::SourceGroup condition{{}, use.operatingSystems, use.architectures};
        const bool unconditional = use.operatingSystems.empty() && use.architectures.empty();
        if (!unconditional && !detail::valid_source_group_condition(condition))
          add(result, ProjectValidationCode::invalid_source_condition, field + ".when", "artifact uses require valid bounded OS/architecture predicates");
        const auto producer = targets.find(use.target);
        if (producer == targets.end())
          add(result, ProjectValidationCode::unknown_target, field + ".target", "artifact use references an unknown owning-project target");
        else if (producer->second->kind == TargetKind::interface_library || use.target == target.name)
          add(result, ProjectValidationCode::invalid_target_kind_semantics, field + ".target", "artifact use needs another target with a physical artifact");
        for (std::size_t previous = 0; previous < index; ++previous)
        {
          const auto &other = target.artifactUses[previous];
          if (other.target == use.target && (unconditional || (other.operatingSystems.empty() && other.architectures.empty()) ||
              detail::source_group_conditions_overlap(condition, {{}, other.operatingSystems, other.architectures})))
          { add(result, ProjectValidationCode::invalid_requirement, field, "artifact producer predicates overlap"); break; }
        }
      }
    }
    for (const auto &target : project.targets)
    {
      if (target.pathDefinitions.empty()) continue;
      const auto field = target.name + ".path-definitions";
      if (project.format != 2 || target.pathDefinitions.size() > 256)
      { add(result, ProjectValidationCode::invalid_compile_definition, field, "path definitions require format 2 and at most 256 entries per target"); continue; }
      std::set<std::string> names;
      for (const auto &group : target.definitions)
        for (const auto &value : group.values)
          if (const auto name = detail::native_macro_identifier(value)) names.insert(std::string{*name});
      for (const auto &reference : target.pathDefinitions)
      {
        const auto name = detail::native_macro_identifier(reference.name);
        if (!name || *name != reference.name || !names.insert(reference.name).second)
          add(result, ProjectValidationCode::invalid_compile_definition, field + ".name", "path macro names must be unique standard identifiers distinct from literal definitions");
        if (!valid_visibility(reference.visibility) || !visibility_allowed(target.kind, reference.visibility) ||
            (native_target_is_imported(target) && reference.visibility == UsageVisibility::private_))
          add(result, ProjectValidationCode::invalid_visibility, field + ".visibility", "path definition visibility is invalid for this target kind");
        const auto origins = static_cast<unsigned>(!reference.target.empty()) +
            static_cast<unsigned>(!reference.source.empty()) + static_cast<unsigned>(!reference.tool.empty());
        if (origins != 1)
          add(result, ProjectValidationCode::invalid_compile_definition, field, "a path definition requires exactly one nonempty target, source or tool");
        else if (!reference.source.empty())
        {
          if (reference.source.size() > 4096 || (reference.source != "." && normalize_project_relative_path(reference.source) != reference.source))
            add(result, ProjectValidationCode::invalid_path, field + ".source", "source path must be '.' or a normalized path within its owning project");
        }
        else if (!reference.tool.empty())
        {
          if (reference.tool != "c" && reference.tool != "c++" && reference.tool != "archiver")
            add(result, ProjectValidationCode::invalid_compile_definition, field + ".tool", "tool path must select c, c++ or archiver");
        }
        else
        {
          hasArtifactDefinitions = true;
          const auto producer = targets.find(reference.target);
          if (producer == targets.end())
            add(result, ProjectValidationCode::unknown_target, field + ".target", "artifact definition references an unknown target: " + reference.target);
          else if (producer->second->kind == TargetKind::interface_library)
            add(result, ProjectValidationCode::invalid_target_kind_semantics, field + ".target", "an interface target has no artifact path");
        }
      }
    }
    if ((hasArtifactDefinitions || hasArtifactUses) && boundedArtifactUses)
    {
      std::vector<std::string> roots; for (const auto &target : project.targets) roots.push_back(target.name);
      auto graph = project.targets;
      // Conditional cycles are resolved for each actual build role later.
      // Keep validating existing unconditional path/availability cycles here.
      for (auto &target : graph)
        std::erase_if(target.artifactUses, [](const auto &use) { return !use.operatingSystems.empty() || !use.architectures.empty(); });
      const auto availability = resolve_target_closure(graph, roots);
      for (const auto &issue : availability.issues)
        if (issue.find("cyclic") != issue.npos)
          add(result, ProjectValidationCode::target_cycle, hasArtifactDefinitions ? "targets.path-definitions" : "targets.artifact-uses", issue);
    }
    for (const auto &target : project.targets)
      for (const auto &use : target.uses)
        if (!targets.contains(use.target)) add(result, ProjectValidationCode::unknown_target, target.name, "unknown target reference: " + use.target);

    std::unordered_map<std::string, int> state;
    std::vector<std::string> stack;
    for (const auto &[name, _] : targets) state[name] = 0;
    for (const auto &[name, _] : targets)
      if (state[name] == 0) visit_target(name, targets, state, stack, result);

    std::unordered_set<std::string> testNames;
    for (const auto &test : project.tests)
    {
      if (project.format == 2 && !testNames.insert(test.name).second)
        add(result, ProjectValidationCode::invalid_test, test.name, "test registration names must be unique");
      if (test.name.find('\0') != std::string::npos || test.target.find('\0') != std::string::npos)
        add(result, ProjectValidationCode::invalid_test, test.name, "test identities cannot contain NUL");
      if (project.format != 2 && (!test.arguments.empty() || !test.artifactArguments.empty() || !test.runner.empty() || !test.command.empty() || !test.environment.empty() || test.timeout || test.expectedExitCode != 0 ||
          test.kind != NativeTestKind::run || !test.expectedDiagnostic.empty() || test.skipExitCode || test.runSerial ||
          !test.operatingSystems.empty() || !test.architectures.empty()))
        add(result, ProjectValidationCode::invalid_test, test.name, "test invocation properties require format 2");
      if (!test.artifactArguments.empty())
      {
        const auto field = test.name + ".artifact-arguments";
        if (test.kind != NativeTestKind::run || test.artifactArguments.size() > 256)
          add(result, ProjectValidationCode::invalid_test, field, "artifact arguments require a run test and at most 256 references");
        std::set<std::uint32_t> positions;
        for (std::size_t index = 0; index < std::min<std::size_t>(test.artifactArguments.size(), 256); ++index)
        {
          const auto &reference = test.artifactArguments[index];
          if (reference.position >= test.arguments.size() + test.artifactArguments.size() || !positions.insert(reference.position).second)
            add(result, ProjectValidationCode::invalid_test, field + ".position", "artifact argument positions must be distinct and within the final program argument list");
          const auto producer = targets.find(reference.target);
          if (reference.target.empty() || reference.target.find('\0') != std::string::npos || producer == targets.end())
            add(result, ProjectValidationCode::invalid_test, field + ".target", "artifact argument requires a declared target in the test's owning project");
          else if (producer->second->kind == TargetKind::interface_library || producer->second->hostTool)
            add(result, ProjectValidationCode::invalid_test, field + ".target", "artifact arguments require a target artifact, not an interface or host tool");
        }
      }
      if (test.expectedExitCode < 0 || test.expectedExitCode > 255)
        add(result, ProjectValidationCode::invalid_test, test.name + ".expected-exit-code", "expected exit code must be between 0 and 255");
      if (test.skipExitCode && (test.kind != NativeTestKind::run || *test.skipExitCode < 0 || *test.skipExitCode > 255 ||
          *test.skipExitCode == test.expectedExitCode))
        add(result, ProjectValidationCode::invalid_test, test.name + ".skip-exit-code", "skip exit requires a run test, a code in [0, 255] and a value distinct from expected exit");
      if (test.runSerial && test.kind != NativeTestKind::run)
        add(result, ProjectValidationCode::invalid_test, test.name + ".run-serial", "run-serial requires a run test");
      if ((!test.operatingSystems.empty() || !test.architectures.empty()) &&
          !detail::valid_source_group_condition({{}, test.operatingSystems, test.architectures}))
        add(result, ProjectValidationCode::invalid_test, test.name + ".when", "test eligibility requires valid bounded OS/architecture predicates");
      if (test.kind != NativeTestKind::run && test.kind != NativeTestKind::compile_fail && test.kind != NativeTestKind::compile_pass)
        add(result, ProjectValidationCode::invalid_test, test.name + ".kind", "test kind must be run, compile-fail or compile-pass");
      if (!test.runner.empty() && (test.kind != NativeTestKind::run || test.runner.front().empty()))
        add(result, ProjectValidationCode::invalid_test, test.name + ".runner", "test runners require a run registration and a nonempty executable name");
      const auto validatePrefix = [&](const std::vector<std::string> &prefix, std::string_view field) {
        const auto subject = test.name + "." + std::string{field};
        if (prefix.size() > 256)
          add(result, ProjectValidationCode::invalid_test, subject, "a test invocation prefix supports at most 256 argv entries");
        std::size_t bytes = 0;
        for (std::size_t index = 0; index < prefix.size() && index < 256; ++index)
        {
          const auto &argument = prefix[index];
          if (argument.size() > 65536 || argument.size() > 1024 * 1024 - bytes || argument.find('\0') != std::string::npos)
          {
            add(result, ProjectValidationCode::invalid_test, subject, "test invocation entries must be NUL-free, at most 64 KiB each and at most 1 MiB in total");
            break;
          }
          bytes += argument.size();
        }
      };
      validatePrefix(test.runner, "runner");
      validatePrefix(test.command, "command");
      if (test.kind != NativeTestKind::run && !test.arguments.empty())
        add(result, ProjectValidationCode::invalid_test, test.name + ".arguments", "compiler checks use target compilation requirements, not program arguments");
      if (test.kind == NativeTestKind::compile_pass && test.expectedExitCode != 0)
        add(result, ProjectValidationCode::invalid_test, test.name + ".expected-exit-code", "compile-pass requires compiler exit code zero");
      if (test.kind == NativeTestKind::compile_fail)
      {
        if (test.expectedDiagnostic.empty() || test.expectedDiagnostic.size() > 1024 ||
            test.expectedDiagnostic.find('\0') != std::string::npos || test.expectedDiagnostic.find_first_of("\r\n") != std::string::npos)
          add(result, ProjectValidationCode::invalid_test, test.name + ".expected-diagnostic", "compile-fail requires a single-line source diagnostic substring of 1 to 1024 bytes");
      }
      else if (!test.expectedDiagnostic.empty())
        add(result, ProjectValidationCode::invalid_test, test.name + ".expected-diagnostic", "expected-diagnostic is available only for compile-fail tests");
      if (test.timeout && (test.timeout->count() < 0 ||
          *test.timeout > std::chrono::duration<std::int64_t, std::milli>::max()))
        add(result, ProjectValidationCode::invalid_test, test.name + ".timeout-ms", "time limit must be nonnegative and fit a signed 64-bit millisecond value");
      for (const auto &argument : test.arguments)
        if (argument.find('\0') != std::string::npos)
          add(result, ProjectValidationCode::invalid_test, test.name + ".arguments", "test arguments cannot contain NUL");
      std::unordered_set<std::string> environmentNames;
      for (const auto &[name, value] : test.environment)
      {
        const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; };
        if (name.empty() || !letter(name.front()) || !std::all_of(name.begin(), name.end(),
            [&](char c) { return letter(c) || (c >= '0' && c <= '9'); }) || value.find('\0') != std::string::npos)
          add(result, ProjectValidationCode::invalid_test, test.name + ".environment",
              "test environment requires portable variable names and values without NUL");
        auto folded = name;
        for (auto &c : folded) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (!environmentNames.insert(folded).second)
          add(result, ProjectValidationCode::invalid_test, test.name + ".environment",
              "test environment variable names must be unique ignoring ASCII case for portability");
      }
      const auto found = targets.find(test.target);
      if (!test.command.empty())
      {
        if (test.name.empty() || test.command.front().empty() || test.kind != NativeTestKind::run ||
            !test.target.empty() || !test.runner.empty())
          add(result, ProjectValidationCode::invalid_test, test.name + ".command",
              "test command requires a named run registration and nonempty tool, without target or runner");
      }
      else if (test.name.empty() || test.target.empty() || found == targets.end())
        add(result, ProjectValidationCode::invalid_test, test.name, "test requires a name and a declared target");
      else if (test.kind != NativeTestKind::compile_pass && found->second->kind != TargetKind::executable)
        add(result, ProjectValidationCode::invalid_test, test.name, "test registration target must be executable");
      else if (test.kind != NativeTestKind::run &&
          (found->second->defaultBuild || !detail::compile_test_has_single_platform_source(*found->second) ||
              native_target_is_imported(*found->second) || found->second->kind == TargetKind::interface_library))
        add(result, ProjectValidationCode::invalid_test, test.name, "compiler checks require one source on a compiled target with default-build=false");
    }
    validate_project_paths(project, result);
    return result;
  }

  static ProjectValidationResult validate_native_paths_impl(const NativeProject &project,
                                                 const std::filesystem::path &projectRoot,
                                                 bool requireExistingSources,
                                                 const NativeSourcePlatform *platform,
                                                 bool requireImports, ConditionalInputAvailability conditional)
  {
    ProjectValidationResult result;
    if (conditional != ConditionalInputAvailability::selected_platform && conditional != ConditionalInputAvailability::deferred_to_native_plan)
    { add(result, ProjectValidationCode::invalid_source_condition, "source-groups", "unknown conditional input availability policy"); return result; }
    std::error_code ec;
    const auto root = std::filesystem::weakly_canonical(projectRoot, ec);
    if (ec)
    {
      add(result, ProjectValidationCode::invalid_path, projectRoot.string(), "project root cannot be canonicalized");
      return result;
    }
    std::optional<NativeSourcePlatform> host;
    auto check = [&](const std::string &raw, bool file, const std::string &subject, std::string_view role = "source", bool available = true)
    {
      const auto normalized = !file && raw == "." ? std::string{"."} : normalize_project_relative_path(raw);
      if (normalized.empty())
      {
        add(result, ProjectValidationCode::invalid_path, subject, "path must be relative, normalized, and remain inside project root");
        return;
      }
      // Generator bindings preserve the selected locator, including symlink
      // followed by '..'. Validate that actual locator, not a lexical alias.
      const std::string_view observed = role == "generator input" ? std::string_view{raw} : std::string_view{normalized};
      std::u8string bytes; bytes.reserve(observed.size());
      for (const char byte : observed) bytes.push_back(static_cast<char8_t>(static_cast<unsigned char>(byte)));
      const auto full = std::filesystem::weakly_canonical(root / std::filesystem::path{bytes}, ec);
      if (ec)
      {
        ec.clear();
        add(result, ProjectValidationCode::invalid_path, subject, "path cannot be canonicalized");
        return;
      }
      auto rel = full.lexically_relative(root);
      if (rel.empty() || rel.is_absolute() || *rel.begin() == "..")
      {
        add(result, ProjectValidationCode::invalid_path, subject, "path resolves outside project root");
        return;
      }
      if (role == "template" || role == "generator input" || role == "public header" || role == "public header root")
      {
        auto first = rel.begin()->string();
        for (auto &ch : first) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        if (first == ".vix")
        {
          add(result, ProjectValidationCode::invalid_path, subject, role == "template" ? "configured header template resolves into Vix build state" :
              role == "generator input" ? "generator input resolves into Vix build state" : "public headers cannot refer to Vix build state");
          return;
        }
      }
      if (file && requireExistingSources && available && !std::filesystem::is_regular_file(full, ec))
      {
        ec.clear();
        add(result, ProjectValidationCode::invalid_path, subject, std::string{role} + " file does not exist");
      }
      else if (!file && role != "path definition" && std::filesystem::exists(full, ec) && !std::filesystem::is_directory(full, ec))
        add(result, ProjectValidationCode::invalid_path, subject, "include path exists but is not a directory");
      ec.clear();
    };
    for (const auto &generator : project.generators)
    {
      bool active = true;
      if (!generator.operatingSystems.empty() || !generator.architectures.empty())
      {
        const NativeTarget::SourceGroup condition{{}, generator.operatingSystems, generator.architectures};
        if (!detail::valid_source_group_condition(condition))
          add(result, ProjectValidationCode::invalid_generator, "generators." + generator.name + ".when", "invalid generator platform condition");
        active = false;
        if (conditional == ConditionalInputAvailability::selected_platform)
        {
          if (!platform && !host) host = native_host_source_platform();
          const auto selected = native_source_group_matches(condition, platform ? *platform : *host);
          if (!selected) add(result, ProjectValidationCode::invalid_generator, "generators." + generator.name + ".when", "generator selection requires known target platform facts");
          active = selected.value_or(false);
        }
      }
      for (const auto &input : generator.inputs)
        if (!input.path.empty()) check(input.path, true, "generators." + generator.name + ".inputs", "generator input", active);
      // Executables are explicit external program selections. Resolve and
      // verify them only for selected generator tasks, under their host OS.
    }
    for (const auto &target : project.targets)
    {
      std::size_t publicHeaderEntries = 0;
      if (target.publicHeaders.size() <= 64)
        for (const auto &group : target.publicHeaders)
        {
          if (publicHeaderEntries >= 65536) break;
          check(group.root, false, target.name + ".public-headers.root", "public header root");
          if (group.files.size() <= 65536)
            for (const auto &file : group.files)
            {
              if (publicHeaderEntries >= 65536) break;
              ++publicHeaderEntries;
              // Header inventories describe publication inputs, including
              // providers outside the selected build closure. Defer their
              // availability with native planning, but never their containment
              // checks or strict package/publication admission.
              check(group.root == "." ? file : group.root + '/' + file,
                  true, target.name + ".public-headers.files", "public header",
                  requireImports || conditional == ConditionalInputAvailability::selected_platform);
            }
        }
      for (const auto &reference : target.pathDefinitions)
        if (!reference.source.empty()) check(reference.source, false, target.name + ".path-definitions.source", "path definition");
      for (const auto &header : target.configuredHeaders) check(header.input, true, target.name + ".configured-headers.input", "template");
      for (const auto &source : target.configuredSources) check(source.input, true, target.name + ".configured-sources.input", "template");
      for (const auto &source : target.sources) check(source, true, target.name);
      if (target.sourceGroups.size() > 256)
      { add(result, ProjectValidationCode::invalid_source_condition, target.name, "a target supports at most 256 source groups"); continue; }
      for (const auto &group : target.sourceGroups)
      {
        if (!detail::valid_source_group_condition(group))
        { add(result, ProjectValidationCode::invalid_source_condition, target.name, "invalid source-group condition"); continue; }
        bool required = false;
        if (conditional == ConditionalInputAvailability::selected_platform)
        {
          if (!platform && !host) host = native_host_source_platform();
          const auto selected = native_source_group_matches(group, platform ? *platform : *host);
          if (!selected)
          { add(result, ProjectValidationCode::invalid_source_condition, target.name, "source-group selection requires known target platform facts"); continue; }
          required = *selected;
        }
        for (const auto &source : group.sources)
          check(source, true, target.name + ".source-groups", "source", required);
      }
      if (target.artifact) check(*target.artifact, true, target.name + ".artifact", "imported artifact", requireImports);
      if (target.platformArtifacts.size() > 64)
        add(result, ProjectValidationCode::invalid_imported_target, target.name + ".platform-artifacts", "too many imported platform artifacts");
      else if (!target.platformArtifacts.empty())
      {
        for (const auto &candidate : target.platformArtifacts)
          check(candidate.file, true, target.name + ".platform-artifacts.file", "imported artifact", false);
        if (requireImports)
        {
          if (!platform && !host) host = native_host_source_platform();
          const auto selected = select_native_artifact(target, platform ? *platform : *host);
          if (!selected.valid())
            add(result, ProjectValidationCode::invalid_imported_target, target.name + ".platform-artifacts", selected.issues.front());
          else if (selected.target->artifact)
            check(*selected.target->artifact, true, target.name + ".platform-artifacts.file", "imported artifact");
        }
      }
      if (target.runtime && target.runtime->file) check(*target.runtime->file, true, target.name + ".runtime.file", "imported runtime", requireImports);
      for (const auto &group : target.includes)
        for (const auto &include : group.paths) check(include, false, target.name);
      if (target.platformRequirements.size() <= 256)
        for (const auto &requirements : target.platformRequirements)
          for (const auto &group : requirements.includes)
            for (const auto &include : group.paths) check(include, false, target.name + ".platform-requirements.includes");
    }
    return result;
  }

  ProjectValidationResult validate_native_project_paths(const NativeProject &project,
      const std::filesystem::path &root, bool requireExistingSources,
      const NativeSourcePlatform *platform, ConditionalInputAvailability conditional)
  { return validate_native_paths_impl(project, root, requireExistingSources, platform, true, conditional); }

  ProjectValidationResult validate_native_build_paths(const NativeProject &project,
      const std::filesystem::path &root, const NativeSourcePlatform *platform, ConditionalInputAvailability conditional)
  { return validate_native_paths_impl(project, root, true, platform, false, conditional); }

}
