#ifndef VIX_ENGINE_BOOTSTRAP_RECIPE_HPP
#define VIX_ENGINE_BOOTSTRAP_RECIPE_HPP

#include <vix/engine/BootstrapPlan.hpp>
#include <cstdint>

namespace vix::engine::bootstrap
{
  enum class RecipeProbeKind { content_identity, executable_location, make_dependencies };

  struct RecipeProbe
  {
    RecipeProbeKind kind{RecipeProbeKind::content_identity};
    Step step;
    std::string standardInput;
    // A stdout SHA-256, a rooted executable locator, or a declared dependency
    // report output, selected explicitly by kind. No content autodetection.
    std::string expected;
    std::string source;
    std::string dependencyTarget;
  };

  // Preparation-time representation of a finite Engine-native build. Local
  // input records contain symbolic locators rather than resolved tool paths or
  // byte hashes. Inherited environment records hold names, never their values.
  // Source content expectations and toolchain compatibility probes are explicit.
  // The format is an internal bootstrap contract, not a second project format
  // and not a promise of compatibility with arbitrary toolchains or manifests.
  struct Recipe
  {
    unsigned format{1};
    std::int64_t manifestFormat{2};
    std::string host;
    std::string variant;
    std::vector<std::string> roots;
    std::vector<Input> sourceInputs;
    std::vector<Input> sourceDirectories;
    std::vector<std::string> localInputs;
    std::vector<std::string> localDirectories;
    std::vector<std::string> inheritedEnvironment;
    std::vector<RecipeProbe> probes;
    std::vector<Step> steps;
    std::vector<std::string> artifacts;
  };

  struct RecipeReadResult
  {
    std::optional<Recipe> recipe;
    std::string issue;
  };

  // Schema validation and bounded literal I/O only: no process execution,
  // source reads, tool lookup, network, or manifest parsing. Local binding and
  // complete Plan validation must precede execution; parsing is not admission.
  [[nodiscard]] std::string validate_recipe_document(const Recipe &recipe);
  [[nodiscard]] std::optional<std::string> encode_recipe(const Recipe &recipe, std::string &issue);
  [[nodiscard]] RecipeReadResult decode_recipe(std::string_view bytes);
}
#endif
