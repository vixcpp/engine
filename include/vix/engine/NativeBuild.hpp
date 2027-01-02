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
    // Explicit host SDK root, independent of the target request's sysroot.
    std::filesystem::path sysroot{};
    // Optional native-host assertion for compiler-target source predicates.
    // It must match the observed host compiler; it cannot select a foreign host.
    std::optional<std::string> targetTriple{};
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
    native::NativeBuildControls controls;
    // A parsed, owned package-free project can be supplied without a manifest
    // file, for example by a standalone-source frontend. The normal semantic
    // validation and native planning contracts remain identical.
    std::optional<native::NativeProject> sourceProject;
    // Optional owner of .vix/build and its transaction lock. Source paths stay
    // relative to projectRoot; choosing storage does not grant new source access.
    std::filesystem::path stateDirectory;
    // An explicit absolute destination for exactly one emitted result, using
    // Engine's existing receipt-based standalone artifact publication contract.
    std::optional<std::filesystem::path> outputPath;
    // Explicit cross target; selected drivers must already report this exact
    // triple. Absence retains the host-only policy and never selects a runner.
    std::optional<std::string> targetTriple{};
    // A closed target-tool environment, independent of host.environment. When
    // absent, preserve inherited tool lookup and process environment behavior.
    std::optional<native::NativeToolchainEnvironment> environment;
    // Explicit GNU-compatible SDK root. Relative paths belong to projectRoot.
    // This selects a compiler input; it neither installs nor qualifies an SDK.
    std::filesystem::path sysroot{};
    // Exporters may require observed standard-library/SDK facts even when the
    // selected graph contains only archives or interfaces. Ordinary object-only
    // builds retain their compiler-only admission policy. This never substitutes
    // declared facts for actual compiler observations.
    bool requireStandardLibraryObservation{false};
  };
  struct NativePlanExecution
  {
    ExecutionResult execution;
    bool published{false};
    std::string diagnostic;
    std::vector<native::NativeEmittedArtifact> emittedArtifacts;
    // Present only after successful requested publication. Revalidate each
    // snapshot with native_input_snapshot_matches before dependent execution;
    // these owned observations do not certify future filesystem contents.
    std::vector<native::NativeBuildInputSnapshot> verifiedInputSnapshots;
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
    std::filesystem::path stateDirectory;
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
    // Effective owned child environment. Frontends may reuse it for native
    // execution; absence preserves inherited behavior, never a global mutation.
    std::optional<native::NativeToolchainEnvironment> environment;
    native::NativeProject project;
    native::NativeBuildStateContext context;
    native::NativeBuildPlan plan;
    NativePreparationResult preparation;
  };
  struct NativeLibraryBuildResult : NativeBuildResult
  {
    std::shared_ptr<const native::NativePreparedLibrary> library;
  };
}
#endif
