/** @file NativeProject.hpp
 * Parser-independent native target requirements, shared by build frontends.
 */
#ifndef VIX_ENGINE_NATIVE_PROJECT_HPP
#define VIX_ENGINE_NATIVE_PROJECT_HPP

#include <cstdint>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <variant>
#include <utility>

namespace vix::engine::native
{
  enum class CxxStandard { cxx20, cxx23 };
  enum class CStandard { c99, c11, c17 };
  enum class NativeLanguage { c, cxx };
  enum class NativeBuildRole { target, host };
  enum class NativeOperatingSystem { linux_, windows, macos, android, wasi };
  enum class NativeArchitecture { x86_64, aarch64, x86_32, arm32, riscv64, wasm32, wasm64 };
  [[nodiscard]] constexpr std::string_view to_string(NativeOperatingSystem value) noexcept
  {
    switch (value)
    {
    case NativeOperatingSystem::linux_: return "linux";
    case NativeOperatingSystem::windows: return "windows";
    case NativeOperatingSystem::macos: return "macos";
    case NativeOperatingSystem::android: return "android";
    case NativeOperatingSystem::wasi: return "wasi";
    }
    return "unknown";
  }
  [[nodiscard]] constexpr std::string_view to_string(NativeArchitecture value) noexcept
  {
    switch (value)
    {
    case NativeArchitecture::x86_64: return "x86_64";
    case NativeArchitecture::aarch64: return "aarch64";
    case NativeArchitecture::x86_32: return "i686";
    case NativeArchitecture::arm32: return "arm";
    case NativeArchitecture::riscv64: return "riscv64";
    case NativeArchitecture::wasm32: return "wasm32";
    case NativeArchitecture::wasm64: return "wasm64";
    }
    return "unknown";
  }
  enum class UsageVisibility { private_, public_, interface_ };
  enum class TargetKind { executable, static_library, shared_library, interface_library };
  enum class NativeTestKind { run, compile_fail, compile_pass };
  enum class SystemRequirementKind { threads, math, windows_sockets, windows_crypto, windows_advapi, apple_framework,
    dynamic_loader, windows_user, windows_gdi };
  enum class NativeWarningMode { default_, strict, omit };
  // Exact CRT variants. An absent requirement retains the profile's default.
  enum class NativeMsvcRuntime { dynamic, dynamic_debug, static_, static_debug };
  [[nodiscard]] constexpr std::string_view to_string(NativeMsvcRuntime runtime) noexcept
  {
    switch (runtime)
    {
    case NativeMsvcRuntime::dynamic: return "dynamic";
    case NativeMsvcRuntime::dynamic_debug: return "dynamic-debug";
    case NativeMsvcRuntime::static_: return "static";
    case NativeMsvcRuntime::static_debug: return "static-debug";
    }
    return "unknown";
  }

  [[nodiscard]] constexpr std::string_view to_string(SystemRequirementKind kind) noexcept
  {
    switch (kind)
    {
    case SystemRequirementKind::threads: return "threads";
    case SystemRequirementKind::math: return "math";
    case SystemRequirementKind::windows_sockets: return "ws2_32";
    case SystemRequirementKind::windows_crypto: return "crypt32";
    case SystemRequirementKind::windows_advapi: return "advapi32";
    case SystemRequirementKind::apple_framework: return "framework";
    case SystemRequirementKind::dynamic_loader: return "dynamic-loader";
    case SystemRequirementKind::windows_user: return "user32";
    case SystemRequirementKind::windows_gdi: return "gdi32";
    }
    return "unknown";
  }
  struct Version
  {
    std::uint64_t major{0};
    std::uint64_t minor{0};
    std::uint64_t patch{0};
    std::optional<std::string> prerelease;
    friend bool operator==(const Version &, const Version &) = default;
  };

  struct ExactVersion { Version version; };
  struct CompatibleVersion { Version version; };
  using VersionRequirement = std::variant<ExactVersion, CompatibleVersion>;

  struct CommitRevision { std::string value; };
  struct TagRevision { std::string value; };
  struct BranchRevision { std::string value; };
  using GitRevisionRequirement = std::variant<CommitRevision, TagRevision, BranchRevision>;

  struct RegistryPackageIdentity
  {
    std::string registry;
    std::string publisher;
    std::string name;
    friend bool operator==(const RegistryPackageIdentity &, const RegistryPackageIdentity &) = default;
  };

  struct GitPackageIdentity
  {
    std::string normalizedRepository;
    // Format 1 supports only the repository root. This marker is semantic,
    // not a user-selectable path.
    bool repositoryRoot{true};
    friend bool operator==(const GitPackageIdentity &, const GitPackageIdentity &) = default;
  };

  using PackageIdentity = std::variant<RegistryPackageIdentity, GitPackageIdentity>;

  struct RegistryRequirement
  {
    RegistryPackageIdentity identity;
    VersionRequirement version;
  };

  struct GitRequirement
  {
    // The parser preserves the declared locator. The source provider validates
    // and normalizes it before resolution; this value is not authentication.
    std::string normalizedRepository;
    bool repositoryRoot{true};
    GitRevisionRequirement revision;
  };

  struct PackageRequirement
  {
    std::string alias;
    std::variant<RegistryRequirement, GitRequirement> source;
  };

  struct IncludeRequirement
  {
    UsageVisibility visibility{UsageVisibility::private_};
    std::vector<std::string> paths;
    bool system{false}; // Compiler diagnostic classification; still tracked inputs.
  };

  struct CompileDefinitions
  {
    UsageVisibility visibility{UsageVisibility::private_};
    std::vector<std::string> values;
  };

  struct InternalTargetUse
  {
    UsageVisibility visibility{UsageVisibility::private_};
    std::string target;
  };

  struct PackageTargetUse
  {
    UsageVisibility visibility{UsageVisibility::private_};
    std::string requirementAlias;
    std::string exportName;
  };

  struct SdkRequirement
  {
    UsageVisibility visibility{UsageVisibility::private_};
    std::string component;
  };

  struct SystemRequirement
  {
    UsageVisibility visibility{UsageVisibility::private_};
    SystemRequirementKind kind{SystemRequirementKind::threads};
    // A named SDK framework; other system capabilities do not take a name.
    std::string name{};
  };

  [[nodiscard]] inline std::string to_string(const SystemRequirement &requirement)
  {
    return requirement.kind == SystemRequirementKind::apple_framework ?
        "framework:" + requirement.name : std::string{to_string(requirement.kind)};
  }

  struct NativeCompileOptions
  {
    std::optional<bool> exceptions{}; // C++ sources only.
    std::optional<bool> rtti{}; // C++ sources only.
    std::optional<bool> pic{}; // Request PIC; false leaves driver defaults.
    std::optional<NativeWarningMode> warnings{};
    std::optional<bool> warningsAsErrors{};
    std::optional<bool> assertions{}; // Initial NDEBUG state for C and C++.
    std::optional<NativeMsvcRuntime> msvcRuntime{}; // Constraint shared by C and C++ sources.
    // Additional enabling warnings, selected by the observed compiler dialect.
    // No file inputs, driver forwarding, warning suppression or stage controls.
    std::vector<std::string> gnuWarningOptions{};
    std::vector<std::string> msvcWarningOptions{};
    friend bool operator==(const NativeCompileOptions &, const NativeCompileOptions &) = default;
  };

  struct NativeCompileRequirement
  {
    UsageVisibility visibility{UsageVisibility::private_};
    NativeCompileOptions options{};
  };

  struct LocalTargetUse
  {
    UsageVisibility visibility{UsageVisibility::private_};
    std::string member; // "." denotes the workspace root project.
    std::string target;
    std::vector<std::string> requiresFeatures{}; // Conditional on the declaring project's feature selection.
  };

  struct WorkspaceMember
  {
    std::string name;
    std::string path;
    // Absent preserves the member's selection; an empty list disables its named features.
    std::optional<std::vector<std::string>> features{};
    // Conditional membership uses the declaring workspace's feature catalog.
    std::vector<std::string> requiresFeatures{};
  };

  struct NativeConfiguredHeader
  {
    UsageVisibility visibility{UsageVisibility::private_};
    std::string input;
    std::string output;
    std::vector<std::pair<std::string, std::string>> values{};
  };

  struct NativeConfiguredSource
  {
    std::string input;
    std::string output;
    std::vector<std::pair<std::string, std::string>> values{};
  };

  struct NativeFeature
  {
    std::string name;
    std::vector<std::string> requiresFeatures{};
    std::vector<std::string> conflicts{};
  };
  struct NativeFeatureTargetUse
  {
    UsageVisibility visibility{UsageVisibility::private_};
    std::string target;
    std::vector<std::string> requiresFeatures;
    std::vector<std::string> excludesFeatures{};
  };

  struct NativeGeneratedSource
  {
    std::string generator;
    std::string output;
  };
  struct NativeGeneratedInclude
  {
    UsageVisibility visibility{UsageVisibility::private_};
    std::string generator;
    std::string path{"."};
  };
  struct NativeGeneratorInput
  {
    std::string path;
    std::string generator;
    std::string output;
  };
  struct NativeGenerator
  {
    std::string name;
    // Exactly one tool identity is declared. Host members name an existing
    // local workspace member; neither tool selection executes during parsing.
    std::string executable;
    std::string hostTarget;
    std::string hostMember;
    std::vector<std::string> arguments;
    std::vector<NativeGeneratorInput> inputs;
    std::vector<std::string> outputs;
    std::vector<std::string> dependencies;
    std::vector<std::pair<std::string, std::string>> environment;
    std::vector<std::string> inheritedEnvironment;
    // Relative to the operation's owned workspace, never a source write root.
    std::string workingDirectory{"."};
    std::chrono::milliseconds timeout{0};
    std::vector<std::string> requiresFeatures;
    std::vector<NativeOperatingSystem> operatingSystems;
    std::vector<NativeArchitecture> architectures;
    std::string stdoutOutput;
  };

  // Explicit finite profile selection; absence retains the toolchain default.
  struct NativeProfileBoolean
  {
    std::optional<bool> debug;
    std::optional<bool> release;
    [[nodiscard]] bool empty() const noexcept { return !debug && !release; }
  };

  // Target-wide usage requirements selected by explicit platform facts.
  // These are not per-source compiler options or executable configuration code.
  struct NativePlatformRequirements
  {
    std::vector<NativeOperatingSystem> operatingSystems;
    std::vector<NativeArchitecture> architectures;
    std::vector<IncludeRequirement> includes;
    std::vector<CompileDefinitions> definitions;
    std::vector<SystemRequirement> systemRequirements;
    std::vector<NativeCompileRequirement> compileRequirements;
    std::vector<std::string> compilerTargets{};
    std::optional<unsigned> minimumAndroidApi{};
  };

  struct NativeSharedVersion
  {
    std::string version;
    std::string abi;
  };

  struct NativeImportedRuntime
  {
    std::string name; // Runtime loader identity, verified against the binary.
    std::vector<std::string> system; // Explicit platform-runtime dependencies.
    // Separate runtime image for a Windows import-library artifact.
    std::optional<std::string> file{};
  };

  struct NativePathDefinition
  {
    UsageVisibility visibility{UsageVisibility::private_};
    std::string name;
    std::string target; // Exactly one target, source or tool path origin.
    std::string source{}; // Relative to this target's owning source project.
    std::string tool{}; // Selected c, c++, or archiver executable.
  };

  struct NativePlatformArtifact
  {
    std::string file;
    std::vector<NativeOperatingSystem> operatingSystems;
    std::vector<NativeArchitecture> architectures;
    std::vector<std::string> compilerTargets{};
    std::optional<unsigned> minimumAndroidApi{};
  };

  struct NativeArtifactUse
  {
    std::string target;
    std::vector<NativeOperatingSystem> operatingSystems{};
    std::vector<NativeArchitecture> architectures{};
  };

  struct NativePublicHeaders
  {
    // Explicit source inventory, separate from compiler include search roots.
    // root belongs to the owning project; files name relocatable include paths
    // beneath that root. No globbing, directory expansion or implicit install.
    std::string root;
    std::vector<std::string> files;
  };

  struct NativeTarget
  {
    std::string name;
    TargetKind kind{TargetKind::executable};
    // Interface targets canonically have no sources.
    std::vector<std::string> sources;
    // Minimum C++ mode, exported by libraries and interface targets. Public
    // and interface dependencies can raise a consumer's declared minimum.
    std::optional<CxxStandard> cxxStandard;
    std::vector<IncludeRequirement> includes;
    std::vector<CompileDefinitions> definitions;
    std::vector<InternalTargetUse> uses;
    std::vector<PackageTargetUse> packageUses;
    std::vector<SdkRequirement> sdkRequirements;
    // Format 2: absent language infers C from .c and C++ otherwise.
    std::optional<NativeLanguage> language{};
    std::optional<CStandard> cStandard{};
    std::vector<LocalTargetUse> localUses{};
    // Format 2: a prebuilt static/shared library, relative to its source root.
    // language declares the linker-driver requirement; C++ is the safe default.
    std::optional<std::string> artifact{};
    // Format 2: toolchain-owned system capabilities, not package identities.
    std::vector<SystemRequirement> systemRequirements{};
    std::vector<NativeCompileRequirement> compileRequirements{};
    bool defaultBuild{true}; // Format 2: explicit selection/dependencies still build it.
    std::vector<NativeConfiguredHeader> configuredHeaders{};
    struct SourceGroup
    {
      std::vector<std::string> sources;
      std::vector<NativeOperatingSystem> operatingSystems;
      std::vector<NativeArchitecture> architectures;
      std::vector<std::string> compilerTargets{};
      std::optional<unsigned> minimumAndroidApi{};
    };
    std::vector<SourceGroup> sourceGroups{};
    std::vector<std::string> requiresFeatures{}; // All named features must be enabled.
    std::vector<NativeFeatureTargetUse> featureUses{};
    // Deterministic template outputs compiled as private target sources.
    std::vector<NativeConfiguredSource> configuredSources{};
    // Local code generation and final linkage. Static LTO inputs impose a
    // link-only requirement on consumers, never a public compilation policy.
    std::optional<bool> interproceduralOptimization{};
    std::vector<NativeGeneratedSource> generatedSources{};
    std::vector<NativeGeneratedInclude> generatedIncludes{};
    std::vector<std::string> generatorUses{};
    bool hostTool{false};
    NativeBuildRole artifactRole{NativeBuildRole::target}; // Imported binary role, never inferred from a filename.
    NativeProfileBoolean interproceduralOptimizationProfiles{};
    std::vector<NativePlatformRequirements> platformRequirements{};
    std::optional<std::string> outputName{};
    std::optional<std::string> libraryPrefix{};
    std::optional<NativeSharedVersion> sharedVersion{};
    std::optional<NativeImportedRuntime> runtime{};
    std::vector<NativePathDefinition> pathDefinitions{};
    // Alternative imported files, with disjoint explicit platform predicates.
    // Exactly one location is selected when its artifact is actually required.
    std::vector<NativePlatformArtifact> platformArtifacts{};
    // Artifact availability only: no linkage or compile usage propagation.
    std::vector<NativeArtifactUse> artifactUses{};
    std::vector<NativePublicHeaders> publicHeaders{};
  };

  [[nodiscard]] inline bool native_target_is_imported(const NativeTarget &target) noexcept
  { return target.artifact.has_value() || !target.platformArtifacts.empty(); }

  [[nodiscard]] inline std::optional<bool> native_interprocedural_optimization(
      const NativeTarget &target, std::string_view profile) noexcept
  {
    if (profile == "debug" && target.interproceduralOptimizationProfiles.debug)
      return target.interproceduralOptimizationProfiles.debug;
    if (profile == "release" && target.interproceduralOptimizationProfiles.release)
      return target.interproceduralOptimizationProfiles.release;
    return target.interproceduralOptimization;
  }

  struct NativeTestArtifactArgument
  {
    std::uint32_t position{0}; // Zero-based position in the final program argv, excluding its executable.
    std::string target; // Artifact of a target in the test's owning source project.
  };

  struct TestRegistration
  {
    std::string name;
    std::string target;
    // Format 2: literal argv entries and child-only environment overrides.
    // No shell expansion; an empty value is distinct from an absent variable.
    std::vector<std::string> arguments{};
    std::vector<std::pair<std::string, std::string>> environment{};
    std::optional<std::chrono::milliseconds> timeout{}; // Zero is unlimited.
    int expectedExitCode{0}; // Portable normal process status, in [0, 255].
    NativeTestKind kind{NativeTestKind::run};
    std::string expectedDiagnostic{}; // Compile-fail: source diagnostic substring.
    // Run tests only: literal host-side prefix before the target executable.
    std::vector<std::string> runner{};
    // Literal arguments fill the remaining positions, preserving their order.
    std::vector<NativeTestArtifactArgument> artifactArguments{};
    // Run tests only. A declared skip is an observed outcome, never a pass.
    std::optional<int> skipExitCode{};
    // Execute alone relative to other registrations in this invocation.
    bool runSerial{false};
    // Eligibility in the invocation's execution platform. Empty is unconditional.
    std::vector<NativeOperatingSystem> operatingSystems{};
    std::vector<NativeArchitecture> architectures{};
    // Format 2 run tests may invoke an existing host tool instead of a target.
    // Literal argv prefix, mutually exclusive with target and runner. Program
    // arguments and artifact arguments follow this prefix without a shell.
    std::vector<std::string> command{};
  };

  struct NativeProject
  {
    std::int64_t format{1};
    std::string name;
    std::optional<CxxStandard> cxxStandard;
    std::vector<NativeTarget> targets;
    std::vector<TestRegistration> tests;
    // Declarations only. Acquisition, trust and resolution are provider policy.
    std::vector<PackageRequirement> packages{};
    std::optional<CStandard> cStandard{};
    std::vector<WorkspaceMember> members{};
    std::vector<NativeFeature> features{};
    std::vector<std::string> enabledFeatures{}; // Explicit selection, plus resolved requirements after configuration.
    std::vector<NativeGenerator> generators{};
  };
}
#endif
