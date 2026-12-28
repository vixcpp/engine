#ifndef VIX_ENGINE_NATIVE_BUILD_HPP
#define VIX_ENGINE_NATIVE_BUILD_HPP
#include <vix/engine/NativeBuildPlanner.hpp>
#include <vix/engine/NativeBuildState.hpp>
#include <vix/engine/NativeGeneration.hpp>
#include <vix/engine/Options.hpp>
#include <vix/engine/ExecutionResult.hpp>
namespace vix::engine
{
  struct NativeHostBuildConfiguration
  {
    std::string compiler;
    std::string cCompiler;
    std::string profile{"release"};
    std::optional<native::NativeToolchainEnvironment> environment;
  };
  struct NativeBuildRequest
  {
    std::filesystem::path projectRoot{"."};
    std::string profile{"debug"};
    SanitizerMode diagnosticMode{SanitizerMode::None};
    std::string compiler;
    std::string cCompiler;
    std::optional<std::string> target;
    int jobs{0};
    bool clean{false};
    bool forwardInterrupts{false};
    const std::atomic<bool> *stopRequested{nullptr};
    // Provider policy (acquisition, lock, revocation, authentication) runs before
    // this call. The exact root document must match the provider's observation.
    std::vector<native::ResolvedNativeTarget> resolvedTargets;
    std::string resolvedManifestIdentity;
    std::optional<native::NativeSdkUsage> usage;
    std::vector<native::NativeConfigurationInput> configurationInputs;
    // Called serially after releasing all build and signal ownership. Data is
    // borrowed for the callback; copying it is permitted. Exceptions are ignored.
    // Reentrant builds are allowed. Live terminal rendering belongs to frontends.
    std::function<void(const Event &)> onEvent;
    NativeHostBuildConfiguration host;
  };
  struct NativePlanExecution
  {
    ExecutionResult execution;
    bool published{false};
    std::string diagnostic;
    [[nodiscard]] bool success() const noexcept { return published && execution.success(); }
  };
  struct NativePreparationRequest
  {
    native::NativeGenerationPlan plan;
    std::filesystem::path projectRoot;
    std::filesystem::path stateRoot;
    std::string configurationIdentity;
    native::NativeSourcePlatform targetPlatform;
    std::vector<native::NativeConfigurationInput> configurationInputs;
    NativeHostBuildConfiguration host;
  };
  struct NativePreparationResult : NativePlanExecution
  {
    native::NativeGeneratedInputs inputs;
    native::NativeBuildPlan plan;
    std::optional<native::NativeBuildStateContext> hostContext;
    std::vector<native::NativePlannedArtifact> hostArtifacts;
  };
  struct NativeBuildResult : NativePlanExecution
  {
    native::NativeProject project;
    native::NativeBuildStateContext context;
    native::NativeBuildPlan plan;
    NativePreparationResult preparation;
  };
}
#endif
