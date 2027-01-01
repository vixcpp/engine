#ifndef VIX_ENGINE_NATIVE_HOST_ENVIRONMENT_HPP
#define VIX_ENGINE_NATIVE_HOST_ENVIRONMENT_HPP
#include <vix/engine/NativeToolchainEnvironment.hpp>

namespace vix::engine::native
{
  struct NativeHostEnvironmentResolution
  {
    // An owned closed child environment; never applied to the parent process.
    // Empty means preserve the existing inherited/explicit selection policy.
    std::optional<NativeToolchainEnvironment> environment;
    std::string issue;
    bool cancelled{false};
    [[nodiscard]] bool valid() const noexcept { return issue.empty() && !cancelled; }
  };
  // Reuse an installed Microsoft developer environment for an unconfigured
  // default Windows host build. Existing tools, explicit locators and manually
  // configured SDK environments remain authoritative. Other hosts are a no-op.
  // No acquisition, installation, global mutation, terminal output or readiness
  // certification. Actual compiler/SDK/ABI admission remains with the planner.
  [[nodiscard]] NativeHostEnvironmentResolution resolve_native_host_environment(
      const std::filesystem::path &workingDirectory, std::string_view compiler = {},
      std::string_view cCompiler = {}, const process::ObservationOptions *observation = nullptr);
}
#endif
