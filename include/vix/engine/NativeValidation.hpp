#ifndef VIX_ENGINE_NATIVE_VALIDATION_HPP
#define VIX_ENGINE_NATIVE_VALIDATION_HPP
#include <vix/engine/NativeProject.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>
namespace vix::engine::native
{
  // A portable single bundle name, independent of SDK availability or file I/O.
  [[nodiscard]] bool is_valid_framework_name(std::string_view name) noexcept;
  // Canonical semantic capability spelling, shared by native manifests and
  // authenticated usage providers. Does not resolve or open system libraries.
  [[nodiscard]] std::optional<SystemRequirement> parse_native_system_requirement(
      std::string_view name, UsageVisibility visibility = UsageVisibility::private_);
  // Domain constraint violations, adapted to Diagnostics by the consumer.
  enum class ProjectValidationCode
  {
    unsupported_format,
    invalid_project_name,
    invalid_target_name,
    invalid_target_kind_semantics,
    duplicate_target,
    invalid_target_sources,
    duplicate_source,
    invalid_path,
    invalid_cxx_standard,
    invalid_c_standard,
    invalid_language,
    invalid_visibility,
    invalid_compile_definition,
    unknown_target,
    self_dependency,
    target_cycle,
    invalid_test,
    invalid_requirement,
    invalid_workspace_member,
    invalid_local_use,
    invalid_imported_target,
    invalid_system_requirement,
    invalid_compile_requirement,
    invalid_configured_header,
    invalid_source_condition,
    invalid_feature,
    invalid_configured_source,
    invalid_generator,
  };
  [[nodiscard]] std::string_view to_string(ProjectValidationCode code) noexcept;

  struct ProjectValidationIssue
  {
    ProjectValidationCode code;
    std::string subject;
    std::string message;
  };
  struct ProjectValidationResult
  {
    std::vector<ProjectValidationIssue> issues;
    [[nodiscard]] bool valid() const noexcept { return issues.empty(); }
  };
  [[nodiscard]] bool visibility_allowed(TargetKind kind, UsageVisibility visibility) noexcept;
  [[nodiscard]] std::string normalize_project_relative_path(std::string_view input);
  // Checks local target semantics and lexical paths. Source acquisition and
  // provider-specific requirement validation belong to the frontend.
  // Workspace member identities and contained relative locators only.
  [[nodiscard]] ProjectValidationResult validate_native_workspace_members(const NativeProject &project);

  [[nodiscard]] ProjectValidationResult validate_native_project(const NativeProject &project);
  // Checks the target's concrete usage declarations, including conflicts in
  // a selected platform projection. No file access or dependency resolution.
  [[nodiscard]] ProjectValidationResult validate_native_usage_requirements(
      const NativeTarget &target, std::int64_t format);
  // Deferral preserves containment/syntax checks for every declared locator.
  // Use it only when a later native plan checks selected inputs with resolved
  // host/target roles. Package-content authentication is a separate prerequisite.
  enum class ConditionalInputAvailability { selected_platform, deferred_to_native_plan };
  [[nodiscard]] ProjectValidationResult validate_native_project_paths(
      const NativeProject &project, const std::filesystem::path &root,
      bool requireExistingSources = true,
      const NativeSourcePlatform *platform = nullptr,
      ConditionalInputAvailability conditional = ConditionalInputAvailability::selected_platform);
  // Checks declared paths and source availability before build selection.
  // Import availability/content belongs to the selected native planning closure.
  // Deferred build admission also permits unavailable public header inventories;
  // their strict publication projection remains a separate validation boundary.
  // Publication/package validation retains validate_native_project_paths.
  [[nodiscard]] ProjectValidationResult validate_native_build_paths(
      const NativeProject &project, const std::filesystem::path &root,
      const NativeSourcePlatform *platform = nullptr,
      ConditionalInputAvailability conditional = ConditionalInputAvailability::selected_platform);
}
#endif
