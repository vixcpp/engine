#ifndef VIX_ENGINE_BOOTSTRAP_RECIPE_HPP
#define VIX_ENGINE_BOOTSTRAP_RECIPE_HPP

#include <vix/engine/BootstrapPlan.hpp>
#include <vix/engine/BootstrapLauncher.hpp>
#include <cstdint>

namespace vix::engine::bootstrap
{
  enum class RecipeProbeKind { content_identity, executable_location, make_dependencies, native_inputs, msvc_dependencies, compiler_macros };

  enum class RecipeSourceLanguage { c, cxx };
  struct RecipeNativeInputs
  {
    RecipeSourceLanguage language{RecipeSourceLanguage::cxx};
    std::string compiler;
    std::string compilerFamily;
    std::string compilerTarget;
    std::string dataLayout;
    std::string standardLibrary;
    std::string standardLibraryAbi;
    std::string sysroot;
    bool linking{false};
    bool interprocedural{false};
    std::string linkerSelection;
    std::vector<std::string> toolOptions;
    std::vector<std::string> operands;
  };

  struct RecipeProbe
  {
    RecipeProbeKind kind{RecipeProbeKind::content_identity};
    Step step;
    std::string standardInput;
    // A stdout SHA-256, a rooted executable locator, or a declared dependency
    // report output, selected explicitly by kind. compiler_macros (format 3)
    // uses the shared bounded compatibility projection, not a cache identity.
    // No content autodetection.
    std::string expected;
    std::string source;
    std::string dependencyTarget;
    // Only native_inputs carries this finite observation request. It delegates
    // to the same Engine tool/SDK observers as ordinary native planning. The
    // contextual argv is evidence to inspect, never a build command to execute.
    std::optional<RecipeNativeInputs> nativeInputs;
  };

  // Preparation-time representation of a finite Engine-native build. Local
  // input records contain symbolic locators rather than resolved tool paths or
  // byte hashes. Inherited environment records hold names, never their values.
  // Source content expectations and toolchain compatibility probes are explicit.
  // Generated recipes retain tool entrypoints, not the preparation machine's
  // incidental SDK filenames. Typed probes observe the local headers, runtime
  // and lookup namespaces. A source-owned executable needs no local file entry.
  // The format is an internal bootstrap contract, not a second project format
  // and not a promise of compatibility with arbitrary toolchains or manifests.
  // Format 2 adds actual compilation evidence; legacy format 1 remains readable.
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
  [[nodiscard]] RecipeReadResult read_recipe(const std::filesystem::path &file);

  struct RecipeRoot
  {
    std::string name;
    std::filesystem::path directory;
  };
  struct RecipeResolution
  {
    std::optional<Plan> plan;
    std::filesystem::path operation;
    std::filesystem::path planFile;
    bool cancelled{false};
    std::string issue;
  };

  // Resolve a trusted finite recipe against explicitly authorized local roots.
  // No manifests, target resolution, scheduler, cache, provisioning or network.
  // Queries run in order through the ordinary process provider. GNU/MSVC dependency
  // probes are repeated after observing their reported local closure, refusing
  // changing dependencies rather than certifying an incomplete local plan.
  // A compiler-reported absent search candidate can retain a bounded structural
  // witness of its nearest parent outside those roots. This permits neither
  // content reads nor a recursive walk outside the authorized tool/source roots.
  // A plan file is published only after complete input and query validation;
  // it does not certify that any final build artifact has been produced.
  [[nodiscard]] RecipeResolution resolve_recipe(const Recipe &recipe,
      const std::filesystem::path &sourceRoot, const std::filesystem::path &stateRoot,
      const std::vector<RecipeRoot> &roots, const LaunchOptions &options = {});
}
#endif
