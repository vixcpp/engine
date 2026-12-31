#ifndef VIX_ENGINE_NATIVE_BOOTSTRAP_RECIPE_HPP
#define VIX_ENGINE_NATIVE_BOOTSTRAP_RECIPE_HPP

#include <vix/engine/BootstrapRecipe.hpp>
#include <vix/engine/NativeBuild.hpp>

namespace vix::engine::bootstrap
{
  struct RecipeExportResult
  {
    std::optional<Recipe> recipe;
    std::string issue;
    bool cancelled{false};
    std::filesystem::path output{};
  };
  // Preparation-time export of Engine's actual successful cold native graph.
  // New exports use format 2, retaining actual compilation evidence roles.
  // The exporter currently admits GNU-compatible native invocations with
  // Make dependency evidence. Other dialects receive an explicit diagnostic.
  // Root bindings describe the producer's verified local tool/SDK layout;
  // tool-input locators are stored symbolically rather than with root values.
  // Literal user macros remain literal data, not implicitly rewritten paths.
  // Compatibility is constrained by observed version, target and predefines,
  // not by an assertion that arbitrary compiler versions are interchangeable.
  [[nodiscard]] RecipeExportResult export_native_recipe(const NativeBuildResult &build,
      const std::vector<RecipeRoot> &roots, std::string_view variant,
      const LaunchOptions &options = {});
  // Publish through Engine's existing receipt/lock-based data-artifact path.
  // The destination must be outside the immutable recipe source tree. An
  // incomplete export, cancellation or failed publication returns no recipe.
  [[nodiscard]] RecipeExportResult publish_native_recipe(const NativeBuildResult &build,
      const std::vector<RecipeRoot> &roots, std::string_view variant,
      const std::filesystem::path &destination, const LaunchOptions &options = {});
}
#endif
