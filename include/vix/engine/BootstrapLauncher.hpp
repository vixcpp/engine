#ifndef VIX_ENGINE_BOOTSTRAP_LAUNCHER_HPP
#define VIX_ENGINE_BOOTSTRAP_LAUNCHER_HPP

#include <vix/engine/BootstrapPlan.hpp>
#include <atomic>

namespace vix::engine::bootstrap
{
  struct LaunchResult
  {
    bool succeeded{false};
    bool cancelled{false};
    std::filesystem::path operation;
    std::vector<std::filesystem::path> artifacts;
    std::string issue;
  };
  struct LaunchOptions
  {
    bool forwardInterrupts{false};
    // Borrowed until launch returns. Ordinary library calls do not change
    // process signal policy and may use independent cancellation flags.
    const std::atomic<bool> *stopRequested{nullptr};
  };

  // Always executes the finite plan sequentially in a fresh owned directory.
  // No cache, manifest interpretation, Registry, discovery or output rendering.
  // A failed/interrupted operation has no completion receipt. Repeating the
  // operation never consumes its incomplete files. Tool processes are trusted,
  // as with ordinary compilation; this is not an execution sandbox.
  // Native input witnesses span execution, supplementing byte verification so
  // metadata-visible source/tool changes cannot be hidden by restored bytes.
  // Actual compiler dependency reports must match the resolved verified input
  // closure. Legacy native compilation plans must be regenerated; their wire
  // representation remains readable, but cannot certify this stronger result.
  [[nodiscard]] LaunchResult launch(const Plan &plan,
      const std::filesystem::path &sourceRoot, const std::filesystem::path &stateRoot,
      const LaunchOptions &options = {});
}
#endif
