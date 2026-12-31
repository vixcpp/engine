#ifndef VIX_ENGINE_NATIVE_BOOTSTRAP_ENTRY_HPP
#define VIX_ENGINE_NATIVE_BOOTSTRAP_ENTRY_HPP

#include <vix/engine/NativeBootstrapRecipe.hpp>

namespace vix::engine::bootstrap
{
  enum class Stage0Dialect { posix_shell, windows_powershell };
  struct Stage0ExportResult
  {
    std::optional<Recipe> recipe;
    std::string posixShell;
    std::string executable;
    bool cancelled{false};
    std::string issue;
    std::filesystem::path output{};
    std::string windowsPowerShell{};
    Stage0Dialect dialect{Stage0Dialect::posix_shell};
    [[nodiscard]] std::string_view document() const noexcept
    { return dialect == Stage0Dialect::windows_powershell ? windowsPowerShell : posixShell; }
  };
  // Render a trusted Engine recipe without reading sources or executing tools.
  // The provisional transcript publishes no successful-bootstrap evidence.
  // Windows requires PowerShell 5.1 permitted by the caller's existing policy;
  // the generated script never changes or bypasses that policy.
  [[nodiscard]] Stage0ExportResult render_stage0_entrypoint(const Recipe &recipe,
      std::string_view executable, const LaunchOptions &options = {});
  // Preparation-time transcript of a real successful Engine build containing
  // exactly one source-built host executable and its static dependencies. No
  // source list, compilation policy or graph is maintained by the entrypoint.
  // The generated POSIX entrypoint needs sh/mkdir/env and the declared local
  // compiler/SDK roots. Source and state directories must already exist and
  // be disjoint. It builds only a provisional private executable; it does not
  // certify a bootstrap result. Verify the source archive before executing it,
  // then use the Launcher to resolve/check the recipe and build Seed.
  // Any profile without verified native recipe probes fails explicitly; no
  // universal compiler/SDK profile is implied by a rendered script.
  [[nodiscard]] Stage0ExportResult export_native_stage0(const NativeBuildResult &build,
      const std::vector<RecipeRoot> &roots, std::string_view variant,
      const LaunchOptions &options = {});
  // One data artifact, published with Engine's existing ownership/lock/receipt
  // contract. It must be outside the immutable prepared source tree.
  [[nodiscard]] Stage0ExportResult publish_native_stage0(const NativeBuildResult &build,
      const std::vector<RecipeRoot> &roots, std::string_view variant,
      const std::filesystem::path &destination, const LaunchOptions &options = {});
}
#endif
