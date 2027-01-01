/** @file NativeBuildPlanner.hpp */
#ifndef VIX_ENGINE_NATIVE_BUILD_PLANNER_HPP
#define VIX_ENGINE_NATIVE_BUILD_PLANNER_HPP

#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <vix/engine/NativeProject.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/NativeBuildControls.hpp>
#include <vix/engine/CompileCommands.hpp>
#include <vix/engine/NativeToolchainEnvironment.hpp>
#include <vix/engine/NativeBuildGraph.hpp>
#include <vix/engine/NativeUsage.hpp>
#include <vix/engine/BuildTask.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/ExecutionResult.hpp>
#include <vix/engine/SanitizerMode.hpp>

namespace vix::engine { class InputFingerprintSession; enum class LinkerIdentityEvidence; }
namespace vix::engine::native
{
  struct NativeToolchainIdentity;
  enum class NativeAssociatedArtifactKind { regular_file, debug_database, optional_import_library };

  struct NativeConfigurationInput
  {
    std::filesystem::path path;
    std::string sha256;
    bool expectAbsent{false};
    // Optional locator binding, in addition to the file's byte identity. The
    // declared path's parent must still name this observed source directory.
    std::optional<std::filesystem::path> sourceRootAtLoad{};
    // Optional file-locator binding for tool paths that may themselves be
    // symlinks. Byte verification also follows the original declared path.
    std::optional<std::filesystem::path> resolvedPathAtLoad{};
    // Optional literal symlink identity in addition to its resolved contents.
    std::optional<std::filesystem::path> symbolicTargetAtLoad{};
    // Admission and later verification use the same bounded streaming read.
    std::optional<std::uintmax_t> maximumBytes{};
  };

  struct NativeIncludeNamespacePolicy
  {
    // Engine-owned state is not a source search tree. Verified package source
    // roots and declared generated directories can reside inside that storage.
    std::set<std::filesystem::path> excludedDirectories;
    std::set<std::filesystem::path> sourceRoots;
    std::set<std::filesystem::path> generatedDirectories;
  };

  struct NativeBuildInputSnapshot
  {
    struct LinkerSelection
    {
      std::string compiler;
      std::string selection;
      std::vector<std::string> searchOptions;
      std::filesystem::path workingDirectory;
      std::optional<NativeToolchainEnvironment> environment;
      std::string identity;
      std::string compilerTarget{};
      vix::engine::LinkerIdentityEvidence evidence{};
    };
    // Existing ObjectCache input identity, not metadata-only persistent trust.
    std::map<std::filesystem::path, std::string> files;
    struct IncludeNamespace
    {
      std::vector<std::filesystem::path> paths;
      std::filesystem::path generatedSourceDirectory;
      std::set<std::filesystem::path> generatedDirectories;
      std::string identity;
      std::shared_ptr<const NativeIncludeNamespacePolicy> policy{};
    };
    std::vector<IncludeNamespace> includeNamespaces;
    // Published runtime artifacts retained across later execution stages.
    std::map<std::filesystem::path, std::string> artifactContents{};
    std::map<std::filesystem::path, std::string> publicationRecords{};
    std::map<std::filesystem::path, std::filesystem::path> artifactAliases{};
    std::vector<NativeConfigurationInput> configurationInputs{};
    // Full snapshot validation may run bounded compiler metadata queries.
    // Drivers resolve their linker during execution; a stable selected file
    // does not prove that the driver's ordered search still selects it.
    std::vector<LinkerSelection> linkerSelections{};
    bool linkerSelectionsComplete{true};
    // Optional operation-scoped tool witnesses, never persistent content trust.
    std::shared_ptr<const std::map<std::filesystem::path, std::string>> toolFileObservations{};
    // Operation-scoped inherited tool configuration, with absence distinct
    // from an empty value. Values are digested, never retained as plan secrets.
    std::map<std::string, std::string> inheritedEnvironment{};
    // Reuse the producer's existing complete-output-set ownership evidence.
    std::vector<std::shared_ptr<const GeneratedFileSet>> generatedFileSets{};
  };

  struct NativeGeneratedTargetInputs
  {
    std::vector<std::filesystem::path> sources;
    std::vector<IncludeRequirement> includes;
  };
  struct NativeGeneratedInputs
  {
    std::map<std::string, NativeGeneratedTargetInputs> targets;
    std::vector<NativeConfigurationInput> observations;
    std::vector<std::shared_ptr<const GeneratedFileSet>> outputSets;
    std::vector<NativeBuildInputSnapshot> hostInputs;
  };

  struct NativePlannedArtifact
  {
    struct AssociatedFile
    {
      std::filesystem::path path;
      NativeAssociatedArtifactKind kind{NativeAssociatedArtifactKind::regular_file};
      std::optional<std::filesystem::path> symbolicTarget{};
    };
    std::string target;
    TargetKind kind{TargetKind::executable};
    std::filesystem::path path;
    bool imported{false}; // Available input, not produced or owned by this build.
    NativeBuildRole role{NativeBuildRole::target};
    // Relative same-directory aliases are published with the primary library.
    // Paths describe the complete set; the success receipt binds their targets.
    std::vector<std::filesystem::path> aliases{};
    // Child-only loader search directories. A frontend executes host artifacts
    // with these directories; cross builds do not imply host execution.
    std::vector<std::filesystem::path> runtimeLibraryDirectories{};
    // Exact backend-selected names, also on unchanged plans. These are output
    // declarations, not existence/content certificates. Consumers must retain
    // and revalidate successful build evidence before packaging the files.
    // A Windows DLL uses its distinct, potentially absent import library.
    std::filesystem::path linkFile{};
    std::vector<AssociatedFile> associatedFiles{};
  };

  struct NativeBuildPlan
  {
    struct Publication
    {
      struct LinkInput
      {
        std::filesystem::path actualPath;
        std::filesystem::path stablePath;
        std::string contentIdentityAtPlan;
      };
      struct DependencySnapshot
      {
        std::filesystem::path path;
        std::string contentHash;
        std::filesystem::file_time_type modified{};
      };
      std::string taskId;
      std::filesystem::path temporaryPath;
      std::filesystem::path finalPath;
      std::filesystem::path temporaryDependencyFile;
      std::filesystem::path finalDependencyFile;
      std::filesystem::path source;
      std::string sourceInputHashAtPlan;
      std::filesystem::file_time_type sourceModifiedAtPlan{};
      std::filesystem::file_time_type dependencyObservationTime{};
      std::vector<DependencySnapshot> dependenciesAtPlan;
      std::vector<std::filesystem::path> includeSearchRootsAtPlan;
      std::vector<std::filesystem::path> includeDirectoriesAtPlan;
      std::string includeDirectoryIdentityAtPlan;
      std::string commandHash;
      std::string buildFingerprint;
      std::vector<LinkInput> linkInputs;
      bool compileObject{false};
      struct AdditionalOutput
      {
        std::filesystem::path temporaryPath;
        std::filesystem::path finalPath;
        // When present, this is a declared relative alias to the primary file.
        // It is created by Engine, never inferred from arbitrary tool output.
        std::optional<std::filesystem::path> symbolicTarget{};
        // Non-default kinds require matching Engine-owned MSVC output roles.
        NativeAssociatedArtifactKind kind{NativeAssociatedArtifactKind::regular_file};
      };
      // One successful link can publish associated files and relative aliases.
      // File bytes and alias targets join its existing success receipt.
      std::vector<AdditionalOutput> additionalOutputs{};
      // Validate new machine outputs before any successful publication record.
      bool machineOutput{false};
      bool archiveOutput{false};
      NativeSourcePlatform machinePlatform{};
      CompilerDependencyFormat dependencyFormat{CompilerDependencyFormat::make};
      // Required compiler scratch files (for example MSVC's object produced
      // beside an assembly listing). At most 64, inside the primary output's
      // operation-owned directory. Validated, then retired; never published.
      std::vector<std::filesystem::path> temporaryAuxiliaryOutputs{};
      // Present when existing objects allowed implicit inputs to be observed
      // during planning. Cold producer tasks discover them before linking.
      std::string implicitLinkInputsAtPlan{};
    };
    std::filesystem::path projectRoot;
    std::filesystem::path buildRoot;
    std::string compiler;
    std::string cCompiler;
    std::string compilerIdentity;
    std::string configurationIdentity;
    std::string requestedTarget;
    std::optional<NativeSdkUsage> sdkUsage;
    std::vector<vix::engine::BuildTask> tasks;
    std::vector<NativePlannedArtifact> artifacts;
    // Internal task target ID -> source-level target identity, when scoped.
    std::map<std::string, std::string> targetNames;
    std::vector<Publication> publications;
    std::vector<NativeConfigurationInput> configurationInputs;
    // Verified tool bytes are stable only within this operation. Fresh native
    // file observations reject replacements before execution/publication.
    std::shared_ptr<const std::map<std::filesystem::path, std::string>> compilerObservations{};
    std::shared_ptr<const NativeIncludeNamespacePolicy> includeNamespacePolicy{};
    std::shared_ptr<const std::map<std::filesystem::path, std::string>> includeNamespaceDirectoryObservations{};
    std::shared_ptr<const std::map<std::filesystem::path, std::string>> includeNamespaceFileObservations{};
    // Execution inputs are verified after all tool processes finish, before
    // admitting any output. They are not rehashed for each individual rename.
    std::vector<NativeConfigurationInput> toolchainInputs;
    std::vector<std::string> cachedObjects;
    std::vector<std::string> issues;
    // Computed native C++ requirements, including public/interface usage.
    // Present for targets with C++ sources, also on a cache-only plan.
    std::map<std::string, CxxStandard> minimumCxxStandards;
    std::map<std::string, CStandard> minimumCStandards; // Only targets compiling C.
    std::map<std::string, NativeCompileOptions> compileRequirements;
    // Retained producer evidence only. The observed compiler ABI plus explicit
    // command-line definitions must agree across a target's C++ compilations.
    // Empty values mark unknown or mixed settings. This is not a proof of
    // source-level macro behavior or universal C++ ABI compatibility.
    std::map<std::string, std::string> libstdcxxAbiRequirements;
    // Requested producer evidence retains the actual path-valued definitions;
    // dependent builds must not resolve them against a different build root.
    std::map<std::string, std::vector<CompileDefinitions>> resolvedPathDefinitions;
    struct ConfiguredFileOutput
    {
      std::string target;
      std::string relativePath;
      std::filesystem::path path;
      bool written{false};
      UsageVisibility visibility{UsageVisibility::private_};
    };
    using ConfiguredHeaderOutput = ConfiguredFileOutput;
    std::vector<ConfiguredFileOutput> configuredHeaders;
    std::vector<ConfiguredFileOutput> configuredSources;
    struct CompilerCheck
    {
      NativeTestKind kind{NativeTestKind::compile_fail};
      std::string expectedDiagnostic;
    };
    // Compiler checks always execute; their temporary outputs are validated,
    // then discarded rather than published or admitted to the object cache.
    std::map<std::string, CompilerCheck> compilerChecks;
    std::vector<ConfiguredFileOutput> generatedSources;
    std::vector<std::shared_ptr<const GeneratedFileSet>> generatedFileSets;
    std::set<std::filesystem::path> generatedDirectories;
    NativeBuildRole role{NativeBuildRole::target};
    NativeBuildInputSnapshot inputSnapshot;
    bool retainInputSnapshots{false};
    std::vector<NativeBuildInputSnapshot> inheritedInputSnapshots;
    // Prepared dependency closures share immutable witnesses. A diamond graph
    // retains each owned snapshot once rather than copying every ancestor path.
    std::vector<std::shared_ptr<const NativeBuildInputSnapshot>> preparedInputSnapshots;
    std::vector<NativeEmittedArtifact> emittedArtifacts;
    struct Inspection
    {
      BuildTask task;
      NativeEmittedArtifact artifact;
    };
    // Explicit data-producing tasks on successfully published native artifacts.
    // They use Engine's existing generated-file scheduler and cache contracts.
    std::vector<Inspection> inspections;
    struct RuntimeRequirement
    {
      std::filesystem::path artifact;
      std::string searchPath;
      std::vector<std::string> names;
      std::filesystem::path directory;
      // Explicit inspected target. Empty retains the legacy host-only reader.
      NativeSourcePlatform machinePlatform{};
      std::map<std::string, std::string> expectedDigests{};
      std::set<std::string> directoryAliases{};
    };
    // The produced image must retain its declared, relative runtime closure.
    std::vector<RuntimeRequirement> runtimeRequirements{};
    // Requested tooling metadata, including unchanged compilation units.
    // Logical argv uses stable output paths before transactional staging;
    // consumers must not execute it as an alternative publication pipeline.
    std::vector<vix::engine::CompileCommandEntry> compileCommands{};
    [[nodiscard]] bool valid() const noexcept { return issues.empty(); }
  };

  // Imported inputs cannot follow paths owned by this operation. Recheck
  // before execution and publication; distinct hardlink paths remain inputs.
  [[nodiscard]] bool native_plan_artifact_ownership_matches(
      const NativeBuildPlan &plan, std::string &diagnostic);

  [[nodiscard]] bool native_input_snapshot_matches(
      const NativeBuildInputSnapshot &snapshot, std::string &diagnostic,
      const process::ObservationOptions *observation = nullptr);

  [[nodiscard]] bool native_plan_configuration_matches(
      const NativeBuildPlan &plan, std::string &diagnostic,
      const process::ObservationOptions *observation = nullptr);

  [[nodiscard]] std::string native_compiler_environment_identity(std::string_view compiler,
      const process::ObservationOptions *observation = nullptr,
      const std::filesystem::path &workingDirectory = {},
      const NativeToolchainIdentity *cToolchain = nullptr,
      const NativeToolchainEnvironment *environment = nullptr,
      InputFingerprintSession *fingerprints = nullptr,
      std::map<std::filesystem::path, std::string> *toolObservations = nullptr,
      std::string_view compilerTarget = {}, const std::filesystem::path &sysroot = {},
      std::string_view compilerFamily = {});

  // Plans validated package-free native manifest targets into Engine tasks.
  // Optional compilerInputs share verified tool bytes from the same planning
  // phase. They are not borrowed across execution or publication.
  [[nodiscard]] NativeBuildPlan plan_native_project(
      const NativeProject &project, const std::filesystem::path &projectRoot,
      const std::filesystem::path &buildRoot, std::string compiler,
      std::string compilerIdentity, std::string_view profile,
      vix::engine::SanitizerMode diagnostics,
      const std::optional<std::string> &target = std::nullopt,
      const std::filesystem::path &sdkPrefix = {},
      std::string compilerLibstdcxxAbi = {},
      const std::optional<NativeSdkUsage> &usage = std::nullopt,
      const process::ObservationOptions *observation = nullptr,
      const NativeToolchainIdentity *cToolchain = nullptr,
      const TestRegistration *compileTest = nullptr,
      const NativeGeneratedInputs *generated = nullptr,
      const NativeToolchainEnvironment *environment = nullptr,
      NativeBuildRole role = NativeBuildRole::target,
      const NativeBuildControls *controls = nullptr,
      const std::filesystem::path &projectedOutput = {},
      InputFingerprintSession *compilerInputs = nullptr,
      const NativeToolchainIdentity *targetToolchain = nullptr);

  [[nodiscard]] NativeBuildPlan plan_resolved_native_graph(
      const NativeProject &rootProject, const std::vector<ResolvedNativeTarget> &graph,
      const std::filesystem::path &projectRoot,
      const std::filesystem::path &buildRoot, std::string compiler,
      std::string compilerIdentity, std::string_view profile,
      vix::engine::SanitizerMode diagnostics,
      const std::optional<std::string> &target = std::nullopt,
      const std::filesystem::path &sdkPrefix = {},
      std::string compilerLibstdcxxAbi = {},
      const std::optional<NativeSdkUsage> &usage = std::nullopt,
      const process::ObservationOptions *observation = nullptr,
      const NativeToolchainIdentity *cToolchain = nullptr,
      const std::set<std::string> &defaultTargets = {},
      const TestRegistration *compileTest = nullptr,
      const NativeGeneratedInputs *generated = nullptr,
      const NativeToolchainEnvironment *environment = nullptr,
      NativeBuildRole role = NativeBuildRole::target,
      const NativeBuildControls *controls = nullptr,
      const std::filesystem::path &projectedOutput = {},
      InputFingerprintSession *compilerInputs = nullptr,
      const NativeToolchainIdentity *targetToolchain = nullptr);

  [[nodiscard]] bool
  publish_native_plan_outputs(const NativeBuildPlan &plan,
                              const vix::engine::ExecutionResult &result,
                              std::string &diagnostic);
  // Retain actual successful publication evidence for a subsequent owned
  // execution stage. The existing overload and receipt formats are preserved.
  [[nodiscard]] bool publish_native_plan_outputs(const NativeBuildPlan &plan,
      const vix::engine::ExecutionResult &result, std::string &diagnostic,
      NativeBuildInputSnapshot *publishedInputs,
      const process::ObservationOptions *observation = nullptr);
} // namespace vix::engine::native

#endif
