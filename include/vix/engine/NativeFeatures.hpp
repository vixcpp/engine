#ifndef VIX_ENGINE_NATIVE_FEATURES_HPP
#define VIX_ENGINE_NATIVE_FEATURES_HPP
#include <vix/engine/NativeValidation.hpp>
namespace vix::engine::native
{
  [[nodiscard]] bool has_native_feature_configuration(const NativeProject &project) noexcept;
  [[nodiscard]] ProjectValidationResult validate_native_feature_declarations(const NativeProject &project);
  struct NativeFeatureConfiguration
  {
    std::optional<NativeProject> project;
    ProjectValidationResult validation;
    [[nodiscard]] bool valid() const noexcept { return project.has_value() && validation.valid(); }
  };
  // Pure, owned projection of parsed declarations. No files, tools or network.
  // Member configurations remain local to their declaring project. Unconditional
  // package declarations retain their provider's complete lock/trust policy.
  // Configure a raw parsed model; keep it to select a different feature set later.
  [[nodiscard]] NativeFeatureConfiguration configure_native_features(const NativeProject &project);
}
#endif
