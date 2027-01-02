#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeFeatures.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeHostEnvironment.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/NativeBuildLock.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <vix/engine/ArtifactPublication.hpp>
#include <vix/engine/DependencyFile.hpp>
#include "GeneratedFilesOperation.hpp"
#include "IncludeNamespace.hpp"
#include "MsvcNativeEnvironment.hpp"
#include "NativeCompileCommand.hpp"
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/NativeRuntime.hpp>
#include "NativeArtifactNaming.hpp"
#include "NativeEnvironmentValue.hpp"
#include "NativeRuntimeNames.hpp"
#include <vix/engine/NativeLinkOptions.hpp>
#include <vix/engine/CompileCommands.hpp>
#include <algorithm>
#include <iterator>
#include <map>
#include <utility>
namespace vix::engine
{
  namespace
  {
    void fail(NativePlanExecution &result, std::string message,
        ExecutionStatus status = ExecutionStatus::Failed, int code = 1)
    {
      result.execution.status = status;
      result.execution.exitCode = code;
      result.diagnostic = std::move(message);
      Diagnostic diagnostic;
      diagnostic.severity = DiagnosticSeverity::error;
      diagnostic.identity = "engine.native_build";
      diagnostic.code = "engine.native_build";
      diagnostic.category = vix::diagnostics::Category::build;
      diagnostic.origin = "engine";
      diagnostic.title = result.diagnostic;
      result.execution.diagnostics.push_back(std::move(diagnostic));
    }
    void constraint_failure(NativeBuildResult &result,
        const native::ProjectValidationResult &validation)
    {
      result.execution.status = ExecutionStatus::Unsupported;
      result.execution.exitCode = 2;
      result.diagnostic = validation.issues.front().message;
      vix::diagnostics::DiagnosticBatch batch;
      for (const auto &issue : validation.issues)
      {
        Diagnostic finding;
        finding.identity = "engine.native_project_constraint";
        finding.domainCode = native::to_string(issue.code);
        finding.category = vix::diagnostics::Category::build;
        finding.origin = "native project validation";
        finding.title = issue.message;
        if (!issue.subject.empty()) finding.notes.push_back("field: " + issue.subject);
        if (!batch.add(std::move(finding))) break;
      }
      result.execution.diagnostics = std::move(batch.findings);
      result.execution.diagnosticsComplete = batch.complete;
    }

    void manifest_failure(NativeBuildResult &result, const native::ParseIssue &issue)
    {
      const bool io = issue.code == native::ParseErrorCode::io_error;
      fail(result, issue.message, io ? ExecutionStatus::Failed : ExecutionStatus::Unsupported, io ? 1 : 2);
      auto &finding = result.execution.diagnostics.back();
      finding.domainCode = native::to_string(issue.code);
      if (!issue.fieldPath.empty()) finding.notes.push_back("field: " + issue.fieldPath);
      if (const auto &location = issue.location)
      {
        vix::diagnostics::SourceLocation primary;
        primary.file = location->source;
        primary.line = location->line; primary.column = location->column;
        finding.primary = std::move(primary);
      }
    }

    bool retain_published_compile_inputs(const native::NativeBuildPlan &plan,
        native::NativeBuildInputSnapshot &snapshot, std::string &diagnostic,
        const process::ObservationOptions *observation)
    {
      InputFingerprintSession observations;
      ObjectCache cache(plan.buildRoot);
      for (const auto &publication : plan.publications)
        if (publication.compileObject)
        {
          std::vector<std::filesystem::path> dependencies;
          if (!compiler_dependency_file_matches(publication.finalDependencyFile, publication.dependencyFormat,
              publication.source, publication.finalPath, dependencies, diagnostic))
          { diagnostic = "cannot retain published compiler dependency evidence"; return false; }
          const auto inputs = observations.compute_input_hash(publication.source, dependencies);
          if (!inputs) { diagnostic = "cannot observe published compilation inputs"; return false; }
          const auto key = ObjectCache::compute_object_key(publication.source, *inputs, publication.commandHash, publication.buildFingerprint);
          const auto entry = cache.read_entry(key);
          const auto object = observations.file_content_identity(publication.finalPath);
          const auto report = observations.file_content_identity(publication.finalDependencyFile);
          if (!entry || !object || !report ||
              *object != std::to_string(entry->objectSize) + ":" + entry->objectContentHash ||
              !report->ends_with(":" + entry->dependencyContentHash) || entry->dependencyContentHash.empty() ||
              entry->inputHash != *inputs)
          { diagnostic = "published compilation inputs changed before dependent use"; return false; }
          snapshot.artifactContents.insert_or_assign(publication.finalPath, *object);
          snapshot.artifactContents.insert_or_assign(publication.finalDependencyFile, *report);
          const auto retain = [&](const std::filesystem::path &file) {
            const auto value = observations.compute_input_hash(file, {});
            if (!value) return false;
            const auto [found, inserted] = snapshot.files.emplace(file, *value);
            return inserted || found->second == *value;
          };
          if (!retain(publication.source) || std::any_of(dependencies.begin(), dependencies.end(), [&](const auto &file) { return !retain(file); }))
          { diagnostic = "cannot retain coherent published compilation inputs"; return false; }
        }
      return native::native_input_snapshot_matches(snapshot, diagnostic, observation);
    }

    struct StopObservation
    {
      const std::atomic<bool> *external;
      const InterruptionScope *signals;
      static bool stopped(void *context) noexcept
      {
        const auto &value = *static_cast<const StopObservation *>(context);
        return (value.external && value.external->load()) || value.signals->signal();
      }
    };
  }
  NativePlanExecution Engine::execute_native_plan(const native::NativeBuildPlan &plan,
      const Options &options) const
  {
    InterruptionScope signals(options.forwardInterrupts);
    return execute_native_plan(plan, options, signals);
  }

  NativePlanExecution Engine::execute_native_plan(const native::NativeBuildPlan &plan,
      const Options &options, const InterruptionScope &signals) const
  {
    if (!signals.valid())
    {
      NativePlanExecution result;
      fail(result, "process interruption ownership is unavailable", ExecutionStatus::Unsupported, 2);
      return result;
    }
    return execute_native_plan_impl(plan, options, &signals);
  }

  NativePlanExecution Engine::execute_native_plan_impl(const native::NativeBuildPlan &plan,
      const Options &options, const process::detail::SignalScope *signals) const
  {
    NativePlanExecution result;
    struct QueryStop
    {
      const process::detail::SignalScope *signals;
      static bool stopped(void *context) noexcept
      { const auto *scope = static_cast<const QueryStop *>(context)->signals; return scope && scope->signal() != 0; }
    } queryStop{signals};
    process::ObservationOptions metadataObservation;
    metadataObservation.stopRequested = options.stopRequested;
    metadataObservation.stopContext = &queryStop;
    metadataObservation.pollStop = QueryStop::stopped;
    const auto cancelled = [&] { return (options.stopRequested && options.stopRequested->load()) || QueryStop::stopped(&queryStop); };
    const auto validationFailure = [&](std::string message) {
      const bool interrupted = cancelled();
      fail(result, interrupted ? "native Engine build cancelled" : std::move(message),
          interrupted ? ExecutionStatus::Cancelled : ExecutionStatus::Failed, interrupted ? 130 : 1);
    };
    if (!plan.valid())
    { fail(result, plan.issues.front(), ExecutionStatus::Unsupported, 2); return result; }
    if (!native::native_plan_artifact_ownership_matches(plan, result.diagnostic))
    { fail(result, result.diagnostic); return result; }
    if (!plan.compilerChecks.empty() && options.taskExecutor)
    {
      fail(result, "native compiler checks require Engine-owned compiler execution", ExecutionStatus::Unsupported, 2);
      std::string cleanupDiagnostic;
      (void)native::publish_native_plan_outputs(plan, result.execution, cleanupDiagnostic);
      return result;
    }
    if (!(plan.tasks.empty() ? native::detail::native_configuration_matches_without_namespaces(plan, result.diagnostic) :
          native::native_plan_configuration_matches(plan, result.diagnostic, &metadataObservation)))
    {
      validationFailure(result.diagnostic);
      // A valid, ownership-checked plan can already own empty staging
      // directories. Retire them even when its inputs changed before execution.
      std::string cleanupDiagnostic;
      (void)native::publish_native_plan_outputs(plan, result.execution, cleanupDiagnostic);
      return result;
    }
    if ((options.stopRequested && options.stopRequested->load()) || (signals && signals->signal()))
      fail(result, "native Engine build cancelled", ExecutionStatus::Cancelled, 130);
    else if (plan.tasks.empty())
    { result.execution.status = ExecutionStatus::Succeeded; result.execution.exitCode = 0; }
    else
    {
      auto executionOptions = options;
      executionOptions.projectDir = plan.projectRoot;
      executionOptions.buildDir = plan.buildRoot;
      executionOptions.tasks = plan.tasks;
      result.execution = execute_impl(executionOptions, signals);
    }
    if (result.execution.success() && ((options.stopRequested && options.stopRequested->load()) ||
        (signals && signals->signal())))
      fail(result, "native Engine build cancelled", ExecutionStatus::Cancelled, 130);
    // Recheck output ownership before resolving or reading inputs which a
    // callback or concurrent writer may have rebound to an owned artifact.
    if (result.execution.success() && !native::native_plan_artifact_ownership_matches(plan, result.diagnostic))
      fail(result, result.diagnostic);
    if (result.execution.success() && !native::detail::native_configuration_matches_without_namespaces(plan, result.diagnostic))
      fail(result, result.diagnostic);
    if (result.execution.status == ExecutionStatus::Failed && result.diagnostic.empty())
      for (const auto &[id, check] : plan.compilerChecks)
      {
        if (check.kind != native::NativeTestKind::compile_fail) continue;
        const auto task = std::find_if(result.execution.taskResults.begin(), result.execution.taskResults.end(),
            [&](const auto &completed) { return completed.taskId == id; });
        if (task != result.execution.taskResults.end() && task->started && task->exitCode == 0 &&
            !task->timedOut && !task->interrupted && task->terminatingSignal == 0)
        { fail(result, "compiler accepted a compile-fail test source"); break; }
      }
    if (result.execution.success())
      for (const auto &[id, check] : plan.compilerChecks)
      {
        const auto task = std::find_if(result.execution.taskResults.begin(), result.execution.taskResults.end(),
            [&](const auto &completed) { return completed.taskId == id; });
        if (task == result.execution.taskResults.end() || !task->started || task->state != BuildTaskState::Done)
        { fail(result, "compiler check did not execute its compiler task"); break; }
        if (check.kind == native::NativeTestKind::compile_pass)
        {
          if (task->exitCode != 0 || task->timedOut || task->interrupted || task->terminatingSignal != 0)
          { fail(result, "compile-pass did not complete successful compiler execution"); break; }
          const bool reportedError = std::any_of(result.execution.diagnostics.begin(), result.execution.diagnostics.end(), [&](const auto &finding) {
            return finding.category == vix::diagnostics::Category::compiler && finding.severity == vix::diagnostics::Severity::error &&
                std::any_of(finding.evidence.begin(), finding.evidence.end(), [&](const auto &evidence) { return evidence.source == id + ":output"; });
          });
          if (reportedError) { fail(result, "compile-pass compiler reported an error"); break; }
          continue; // Produced object and dependency evidence are validated below.
        }
        // Reuse the bounded analysis already attached to this owned compiler
        // execution. Match the source error message, never source excerpts,
        // unrelated tasks, linker output, or an unlocated startup failure.
        if (std::none_of(result.execution.diagnostics.begin(), result.execution.diagnostics.end(), [&](const auto &finding) {
              return finding.category == vix::diagnostics::Category::compiler &&
                  finding.severity == vix::diagnostics::Severity::error && finding.primary &&
                  finding.primary->line.value_or(0) > 0 && !finding.primary->file.empty() &&
                  finding.title.find(check.expectedDiagnostic) != std::string::npos &&
                  std::any_of(finding.evidence.begin(), finding.evidence.end(), [&](const auto &evidence) {
                    return evidence.source == id + ":output" && evidence.complete;
                  });
            }))
        { fail(result, "compile-fail did not report its expected source diagnostic"); break; }
      }
    // A failed/cancelled execution still passes through publication to retire
    // this operation's temporary files. Existing final artifacts stay intact.
    const auto previousFailure = result.diagnostic;
    std::optional<native::NativeBuildInputSnapshot> publishedInputs;
    if (plan.retainInputSnapshots || !plan.inspections.empty()) publishedInputs.emplace();
    result.published = native::publish_native_plan_outputs(plan, result.execution, result.diagnostic,
        publishedInputs ? &*publishedInputs : nullptr, &metadataObservation);
    if (!previousFailure.empty() && !result.execution.success()) result.diagnostic = previousFailure;
    if (!result.published && result.execution.success())
      validationFailure(result.diagnostic);
    if (result.published && ((options.stopRequested && options.stopRequested->load()) ||
        (signals && signals->signal())))
      fail(result, "native Engine build cancelled", ExecutionStatus::Cancelled, 130);
    std::vector<native::NativeEmittedArtifact> inspected;
    std::map<std::filesystem::path, std::string> inspectedContents;
    bool retainedCompileInputs = false;
    if (result.success() && !plan.inspections.empty())
    {
      auto &inputs = *publishedInputs;
      if (!retain_published_compile_inputs(plan, inputs, result.diagnostic, &metadataObservation))
      { result.published = false; validationFailure(result.diagnostic); return result; }
      retainedCompileInputs = true;
      auto inspectionOptions = options;
      inspectionOptions.projectDir = plan.projectRoot; inspectionOptions.buildDir = plan.buildRoot;
      inspectionOptions.tasks.clear();
      for (const auto &inspection : plan.inspections) inspectionOptions.tasks.push_back(inspection.task);
      auto execution = execute_impl(inspectionOptions, signals);
      const auto status = execution.status; const auto exit = execution.exitCode;
      result.execution.tasksRun += execution.tasksRun; result.execution.tasksSkipped += execution.tasksSkipped;
      result.execution.diagnosticsComplete = result.execution.diagnosticsComplete && execution.diagnosticsComplete;
      result.execution.diagnostics.insert(result.execution.diagnostics.end(), std::make_move_iterator(execution.diagnostics.begin()), std::make_move_iterator(execution.diagnostics.end()));
      result.execution.events.insert(result.execution.events.end(), std::make_move_iterator(execution.events.begin()), std::make_move_iterator(execution.events.end()));
      for (const auto &inspection : plan.inspections)
      {
        const auto task = std::find_if(execution.taskResults.begin(), execution.taskResults.end(), [&](const auto &value) { return value.taskId == inspection.task.id; });
        if (status != ExecutionStatus::Succeeded || exit != 0 || task == execution.taskResults.end() || !task->generatedFiles) continue;
        auto artifact = inspection.artifact;
        const auto &files = *task->generatedFiles;
        if (files.files.size() != 1) { fail(result, "artifact inspection did not produce its single declared output"); break; }
        artifact.path = files.directory / files.files.front().name;
        inspectedContents.emplace(artifact.path, files.files.front().sha256);
        const auto source = std::find_if(files.observedInputs.begin(), files.observedInputs.end(), [&](const auto &input) { return input.path == artifact.source; });
        const auto tool = std::find_if(files.observedInputs.begin(), files.observedInputs.end(), [&](const auto &input) { return input.path == std::filesystem::path{inspection.task.command.front()}; });
        if (source == files.observedInputs.end() || tool == files.observedInputs.end())
        { fail(result, "artifact inspection lacks its observed input/tool provenance"); break; }
        artifact.sourceContentIdentity = "sha256:" + source->sha256;
        artifact.toolchainIdentity += "\ninspection-tool-sha256:" + tool->sha256;
        inspected.push_back(std::move(artifact));
      }
      result.execution.taskResults.insert(result.execution.taskResults.end(), std::make_move_iterator(execution.taskResults.begin()), std::make_move_iterator(execution.taskResults.end()));
      if (status != ExecutionStatus::Succeeded || exit != 0)
      { result.published = false; fail(result, "native artifact inspection failed", status, exit ? exit : 1); return result; }
      if (!result.success() || inspected.size() != plan.inspections.size() ||
          !native::native_plan_configuration_matches(plan, result.diagnostic, &metadataObservation) ||
          !native::native_input_snapshot_matches(inputs, result.diagnostic, &metadataObservation))
      { result.published = false; validationFailure(result.diagnostic.empty() ? "native artifact inspection is incomplete" : result.diagnostic); return result; }
    }
    if (result.success() && (!plan.emittedArtifacts.empty() || !inspected.empty()))
    {
      InputFingerprintSession outputs;
      const auto retain = [&](native::NativeEmittedArtifact emitted) {
        const auto identity = outputs.file_content_identity(emitted.path);
        bool verifiedInspection = true;
        if (const auto expected = inspectedContents.find(emitted.path); expected != inspectedContents.end())
        {
          const auto sha = outputs.sha256_file_identity_bounded(emitted.path, 8 * 1024 * 1024);
          const auto stable = outputs.file_content_identity(emitted.path);
          const auto machine = outputs.sha256_file_identity_bounded(emitted.source, 64 * 1024 * 1024);
          verifiedInspection = sha && *sha == expected->second && stable == identity && machine &&
              emitted.sourceContentIdentity == "sha256:" + *machine;
        }
        if (!identity || !verifiedInspection || (!emitted.contentIdentity.empty() && *identity != emitted.contentIdentity))
        {
          const auto outputIssue = "emitted native artifact is missing or changed after its verified observation: " + native::detail::native_command_path(emitted.path);
          result.emittedArtifacts.clear(); result.published = false;
          fail(result, outputIssue);
          return false;
        }
        emitted.contentIdentity = *identity;
        result.emittedArtifacts.push_back(std::move(emitted)); return true;
      };
      for (const auto &emitted : plan.emittedArtifacts) if (!retain(emitted)) break;
      if (result.success()) for (auto &emitted : inspected) if (!retain(std::move(emitted))) break;
    }
    if (result.success() && plan.retainInputSnapshots)
    {
      if (!retainedCompileInputs &&
          !retain_published_compile_inputs(plan, *publishedInputs, result.diagnostic, &metadataObservation))
      { result.published = false; validationFailure(result.diagnostic); return result; }
      result.verifiedInputSnapshots = plan.inheritedInputSnapshots;
      for (const auto &snapshot : plan.preparedInputSnapshots)
      {
        if (!snapshot)
        {
          result.verifiedInputSnapshots.clear(); result.published = false;
          validationFailure("prepared native library lacks an owned input snapshot"); return result;
        }
        result.verifiedInputSnapshots.push_back(*snapshot);
      }
      native::NativeBuildInputSnapshot configuration;
      configuration.configurationInputs = plan.configurationInputs;
      configuration.configurationInputs.insert(configuration.configurationInputs.end(),
          plan.toolchainInputs.begin(), plan.toolchainInputs.end());
      configuration.toolFileObservations = plan.compilerObservations;
      configuration.generatedFileSets = plan.generatedFileSets;
      result.verifiedInputSnapshots.push_back(std::move(configuration));
      result.verifiedInputSnapshots.push_back(std::move(*publishedInputs));
      for (const auto &snapshot : result.verifiedInputSnapshots)
        if (!native::native_input_snapshot_matches(snapshot, result.diagnostic, &metadataObservation))
        {
          result.verifiedInputSnapshots.clear(); result.published = false;
          validationFailure(result.diagnostic); return result;
        }
    }
    return result;
  }

  NativeBuildResult Engine::build(const NativeBuildRequest &request) const
  {
#ifdef _WIN32
    if (!request.environment)
    {
      process::ObservationOptions options; options.stopRequested = request.stopRequested; options.forwardInterrupts = request.forwardInterrupts;
      auto resolved = native::resolve_native_host_environment(request.projectRoot, request.compiler, request.cCompiler, &options);
      if (!resolved.valid())
      {
        NativeBuildResult result;
        fail(result, resolved.cancelled ? "native environment discovery cancelled" : resolved.issue,
            resolved.cancelled ? ExecutionStatus::Cancelled : ExecutionStatus::Unsupported, resolved.cancelled ? 130 : 2);
        return result;
      }
      if (resolved.environment)
      {
        auto configured = request; configured.environment = std::move(resolved.environment);
        return build_impl(configured, std::nullopt);
      }
    }
#endif
    return build_impl(request, std::nullopt);
  }

  NativeLibraryBuildResult Engine::build_native_library(const NativeBuildRequest &request) const
  { return build_native_library(request, false); }

  NativeLibraryBuildResult Engine::build_native_library(const NativeBuildRequest &request,
      bool requireStandardLibraryObservation) const
  {
#ifdef _WIN32
    if (!request.environment)
    {
      process::ObservationOptions options; options.stopRequested = request.stopRequested; options.forwardInterrupts = request.forwardInterrupts;
      auto resolved = native::resolve_native_host_environment(request.projectRoot, request.compiler, request.cCompiler, &options);
      if (!resolved.valid())
      {
        NativeLibraryBuildResult failed;
        fail(failed, resolved.cancelled ? "native environment discovery cancelled" : resolved.issue,
            resolved.cancelled ? ExecutionStatus::Cancelled : ExecutionStatus::Unsupported, resolved.cancelled ? 130 : 2);
        return failed;
      }
      if (resolved.environment)
      {
        auto configured = request; configured.environment = std::move(resolved.environment);
        return build_native_library(configured, requireStandardLibraryObservation);
      }
    }
#endif
    NativeLibraryBuildResult result;
    if (!request.target || request.controls.emit || request.outputPath)
    {
      fail(result, "prepared native libraries require one selected local library and its normal final publication",
          ExecutionStatus::Unsupported, 2);
      return result;
    }
    auto observed = request;
    observed.controls.retainInputSnapshots = true;
    static_cast<NativeBuildResult &>(result) = build_impl(observed, std::nullopt, true, requireStandardLibraryObservation);
    if (!result.success()) return result;
    const auto reject = [&](std::string message, ExecutionStatus status = ExecutionStatus::Failed, int code = 1) {
      result.published = false; result.verifiedInputSnapshots.clear();
      fail(result, std::move(message), status, code);
    };
    if (request.stopRequested && request.stopRequested->load())
    { reject("native library preparation cancelled", ExecutionStatus::Cancelled, 130); return result; }
    const auto declaration = std::find_if(result.project.targets.begin(), result.project.targets.end(),
        [&](const auto &target) { return target.name == *request.target; });
    const auto artifact = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(),
        [&](const auto &value) { return value.target == result.plan.requestedTarget; });
    if (declaration == result.project.targets.end() || native::native_target_is_imported(*declaration) ||
        (declaration->kind != native::TargetKind::static_library && declaration->kind != native::TargetKind::shared_library) ||
        artifact == result.plan.artifacts.end() || artifact->imported || artifact->kind != declaration->kind ||
        result.verifiedInputSnapshots.empty())
    {
      reject("prepared native libraries require a selected static/shared target owned by the source project", ExecutionStatus::Unsupported, 2);
      return result;
    }
    native::NativePreparedLibraryData data;
    data.sourceRoot = result.plan.projectRoot; data.localName = declaration->name;
    data.artifact = *artifact; data.linkFile = artifact->linkFile;
    if (data.linkFile.empty())
    { reject("published native library lacks its backend-selected link operand"); return result; }
    data.profile = request.profile; data.diagnosticMode = request.diagnosticMode;
    data.toolchain = result.context.toolchain;
    if (request.environment) data.closedEnvironmentIdentity = request.environment->identity();
    data.sdkUsage = result.plan.sdkUsage;
    data.language = result.plan.minimumCxxStandards.contains(artifact->target) ? native::NativeLanguage::cxx : native::NativeLanguage::c;
    data.inputs = result.plan.preparedInputSnapshots;
    const auto hostInputs = result.plan.inheritedInputSnapshots.size();
    const auto preparedInputs = data.inputs.size();
    if (hostInputs > result.verifiedInputSnapshots.size() ||
        preparedInputs > result.verifiedInputSnapshots.size() - hostInputs)
    { reject("published native library has an incomplete input snapshot closure"); return result; }
    for (std::size_t index = 0; index < result.verifiedInputSnapshots.size(); ++index)
      if (index < hostInputs || index - hostInputs >= preparedInputs)
        data.inputs.push_back(std::make_shared<const native::NativeBuildInputSnapshot>(result.verifiedInputSnapshots[index]));
    if (const auto definitions = result.plan.resolvedPathDefinitions.find(artifact->target);
        definitions != result.plan.resolvedPathDefinitions.end())
      for (const auto &group : definitions->second)
        if (group.visibility != native::UsageVisibility::private_) data.pathDefinitions.push_back(group);
    if (const auto generated = result.preparation.inputs.targets.find(artifact->target);
        generated != result.preparation.inputs.targets.end())
      for (const auto &include : generated->second.includes)
        if (include.visibility != native::UsageVisibility::private_) data.generatedIncludes.push_back(include);
    for (const auto &header : result.plan.configuredHeaders)
      if (header.target == artifact->target && header.visibility != native::UsageVisibility::private_)
        data.generatedIncludes.push_back({header.visibility, {native::detail::native_command_path(header.path.parent_path())}});
    if (artifact->kind == native::TargetKind::shared_library)
    {
      const auto platform = native::native_source_platform_from_compiler_target(data.toolchain.compilerTarget);
      std::string issue;
      const auto runtime = native::inspect_native_runtime(artifact->path, platform, issue);
      if (!runtime || !runtime->sharedLibrary)
      { reject("cannot retain published shared-library runtime evidence: " + issue); return result; }
      auto name = runtime->name.value_or(native::detail::native_command_path(artifact->path.filename()));
      if (platform.operatingSystem == native::NativeOperatingSystem::macos && name.starts_with("@rpath/"))
        name.erase(0, std::string_view{"@rpath/"}.size());
      native::NativeImportedRuntime imported{name, {}, {}};
      std::set<std::string> provided;
      const auto provide = [&](std::string_view value) {
        if (const auto key = native::detail::dependency_key(value, platform)) provided.insert(*key);
      };
      for (const auto &other : result.plan.artifacts)
        if (other.kind == native::TargetKind::shared_library && other.path != artifact->path)
        {
          provide(native::detail::native_command_path(other.path.filename()));
          for (const auto &alias : other.aliases) provide(native::detail::native_command_path(alias.filename()));
        }
      for (const auto &requirement : result.plan.runtimeRequirements)
      {
        for (const auto &library : requirement.names) provide(library);
        if (requirement.artifact != artifact->path || requirement.searchPath.empty()) continue;
        const auto fingerprint = native::detail::native_command_path(requirement.directory.filename());
        const auto expectedDirectory = artifact->path.parent_path() / ".vix-runtime" / native::detail::native_environment_path(fingerprint);
        const auto prefix = platform.operatingSystem == native::NativeOperatingSystem::macos ? "@loader_path/" : "$ORIGIN/";
        if (requirement.directory.lexically_normal() != expectedDirectory.lexically_normal() ||
            requirement.searchPath != std::string{prefix} + ".vix-runtime/" + fingerprint)
        { reject("published shared library has an unowned runtime directory layout"); return result; }
        data.runtimeDirectoryAliases.insert(fingerprint);
        data.runtimeDirectoryAliases.insert(requirement.directoryAliases.begin(), requirement.directoryAliases.end());
      }
      for (const auto &dependency : runtime->dependencies)
        if (const auto key = native::detail::dependency_key(dependency, platform);
            key && (native::native_platform_runtime_name(*key, platform) ||
                (platform.operatingSystem == native::NativeOperatingSystem::android && !provided.contains(*key))) &&
            std::find(imported.system.begin(), imported.system.end(), *key) == imported.system.end())
          imported.system.push_back(*key);
      if (platform.operatingSystem == native::NativeOperatingSystem::windows)
      {
        imported.file = native::detail::native_command_path(artifact->path);
      }
      data.runtime = std::move(imported);
    }
    const auto retained = [&](const std::filesystem::path &file) {
      return std::any_of(data.inputs.begin(), data.inputs.end(), [&](const auto &snapshot) {
        return snapshot && snapshot->artifactContents.contains(file);
      });
    };
    if (!retained(data.artifact.path) || !retained(data.linkFile))
    { reject("published library or its link operand lacks verified publication evidence"); return result; }
    process::ObservationOptions observation; observation.stopRequested = request.stopRequested;
    for (const auto &snapshot : data.inputs)
    {
      std::string issue;
      if (!snapshot || !native::native_input_snapshot_matches(*snapshot, issue, &observation))
      {
        if (request.stopRequested && request.stopRequested->load())
          reject("native library preparation cancelled", ExecutionStatus::Cancelled, 130);
        else reject("published native library changed before dependent use: " + issue);
        return result;
      }
    }
    if (request.stopRequested && request.stopRequested->load())
    { reject("native library preparation cancelled", ExecutionStatus::Cancelled, 130); return result; }
    result.library = std::shared_ptr<const native::NativePreparedLibrary>{new native::NativePreparedLibrary{std::move(data)}};
    return result;
  }

  NativeBuildResult Engine::check_native_compile_test(const NativeBuildRequest &request, const std::string &registration) const
  {
#ifdef _WIN32
    if (!request.environment)
    {
      process::ObservationOptions options; options.stopRequested = request.stopRequested; options.forwardInterrupts = request.forwardInterrupts;
      auto resolved = native::resolve_native_host_environment(request.projectRoot, request.compiler, request.cCompiler, &options);
      if (!resolved.valid())
      {
        NativeBuildResult result;
        fail(result, resolved.cancelled ? "native environment discovery cancelled" : resolved.issue,
            resolved.cancelled ? ExecutionStatus::Cancelled : ExecutionStatus::Unsupported, resolved.cancelled ? 130 : 2);
        return result;
      }
      if (resolved.environment)
      {
        auto configured = request; configured.environment = std::move(resolved.environment);
        return build_impl(configured, registration);
      }
    }
#endif
    return build_impl(request, registration);
  }

  NativeBuildResult Engine::build_impl(const NativeBuildRequest &request, const std::optional<std::string> &compileTestName,
      bool localLibraryOnly, bool requireStandardLibraryObservation) const
  {
    auto outcome = [&]() -> NativeBuildResult
    {
      NativeBuildResult result;
      result.environment = request.environment;
      InterruptionScope signals(request.forwardInterrupts);
      if (!signals.valid())
      { fail(result, "process interruption ownership is unavailable", ExecutionStatus::Unsupported, 2); return result; }
      StopObservation stop{request.stopRequested, &signals};
      const auto cancelled = [&] {
        if (!StopObservation::stopped(&stop)) return false;
        fail(result, "native Engine build cancelled", ExecutionStatus::Cancelled, 130); return true;
      };
      if (cancelled()) return result;
      const auto *environment = request.environment ? &*request.environment : nullptr;
      if (environment && !environment->issue().empty())
      { fail(result, environment->issue(), ExecutionStatus::Unsupported, 2); return result; }
      if (const auto issue = native::native_build_controls_issue(request.controls); !issue.empty())
      { fail(result, issue, ExecutionStatus::Unsupported, 2); return result; }
      if (compileTestName && request.controls.retainInputSnapshots)
      { fail(result, "registered compiler checks do not publish reusable build input snapshots", ExecutionStatus::Unsupported, 2); return result; }
      if (compileTestName && !request.controls.empty())
      { fail(result, "registered compiler checks cannot override their emission or tool arguments", ExecutionStatus::Unsupported, 2); return result; }
      if (request.outputPath && (!request.outputPath->is_absolute() || !request.controls.emit))
      { fail(result, "native output publication requires an absolute path and an explicit emission selection", ExecutionStatus::Unsupported, 2); return result; }
      if (request.outputPath && (!request.sourceProject || request.sourceProject->targets.size() != 1 ||
          request.sourceProject->targets.front().kind != native::TargetKind::executable || native::native_target_is_imported(request.sourceProject->targets.front())))
      { fail(result, "native scalar output publication requires one standalone source target; native project artifacts remain in their build context", ExecutionStatus::Unsupported, 2); return result; }
      if (compileTestName && request.target)
      { fail(result, "compiler checks select their registered target; do not also select a build target", ExecutionStatus::Unsupported, 2); return result; }
      for (const char *name : {"CXXFLAGS", "CPPFLAGS"})
        if (!native::native_environment_value(environment, name).value_or("").empty())
        { fail(result, std::string{name} + " is not supported by the native Engine planner because its effects cannot be validated",
            ExecutionStatus::Unsupported, 2); return result; }
      if (const auto issue = validate_gnu_native_link_options(split_compile_command(native::native_environment_value(environment, "LDFLAGS").value_or(""))))
      { fail(result, "LDFLAGS: " + issue->message, ExecutionStatus::Unsupported, 2); return result; }
      if (request.profile != "debug" && request.profile != "release")
      { fail(result, "native profile must be debug or release", ExecutionStatus::Unsupported, 2); return result; }
      std::error_code error;
      const auto root = std::filesystem::absolute(request.projectRoot, error).lexically_normal();
      if (error) { fail(result, "cannot resolve native project root"); return result; }
      if (!std::filesystem::is_directory(root, error) || error)
      { fail(result, "native project root is not a directory"); return result; }
      const auto stateOwner = request.stateDirectory.empty() ? root : std::filesystem::absolute(request.stateDirectory, error).lexically_normal();
      if (error) { fail(result, "cannot resolve native build-state owner"); return result; }
      native::NativeBuildLock lock(stateOwner, request.stopRequested, &signals);
      if (!lock.valid())
      { fail(result, lock.cancelled() ? "native Engine build cancelled" : "cannot lock native Engine build-state root",
          lock.cancelled() ? ExecutionStatus::Cancelled : ExecutionStatus::Failed, lock.cancelled() ? 130 : 1); return result; }
      process::ObservationOptions observation;
      observation.stopRequested = request.stopRequested;
      observation.stopContext = &stop;
      observation.pollStop = &StopObservation::stopped;
      observation.ownProcessGroup = true;
      const auto manifest = root / "vix.toml";
      auto document = request.sourceProject ? native::NativeProjectReadResult{} : native::read_native_project(root, &observation);
      if (request.sourceProject)
      {
        if (!request.resolvedTargets.empty() || !request.sourceProject->packages.empty() || !request.sourceProject->members.empty() ||
            std::any_of(request.sourceProject->targets.begin(), request.sourceProject->targets.end(), [](const auto &target) { return !target.localUses.empty(); }))
        { fail(result, "in-memory source projects require local targets without package/workspace acquisition; use a verified manifest build for resolved dependencies", ExecutionStatus::Unsupported, 2); return result; }
        document.value = native::NativeWorkspaceProject{".", root, *request.sourceProject, {}, 0, root};
      }
      if (document.cancelled)
      { fail(result, "native Engine build cancelled", ExecutionStatus::Cancelled, 130); return result; }
      if (!document.valid())
      { manifest_failure(result, document.issues.front()); return result; }
      const auto documentIdentity = std::move(document.value->manifestIdentity);
      const auto manifestBytes = document.value->manifestBytes;
      result.project = std::move(document.value->project);
      const auto validated = native::validate_native_project(result.project);
      if (!validated.valid())
      { constraint_failure(result, validated); return result; }
      const bool workspaceDeclared = !result.project.members.empty() || std::any_of(result.project.targets.begin(), result.project.targets.end(),
          [](const auto &target) { return !target.localUses.empty(); });
      const bool featuresInWorkspace = workspaceDeclared && native::has_native_feature_configuration(result.project);
      const auto sourcePlatform = request.targetTriple
          ? native::native_source_platform_from_compiler_target(*request.targetTriple) : native::native_host_source_platform();
      if (!featuresInWorkspace && native::has_native_feature_configuration(result.project))
      {
        auto configured = native::configure_native_features(result.project);
        if (!configured.valid()) { constraint_failure(result, configured.validation); return result; }
        result.project = std::move(*configured.project);
      }
      if (!featuresInWorkspace)
      {
        const auto paths = native::validate_native_build_paths(result.project, root, &sourcePlatform,
            native::ConditionalInputAvailability::deferred_to_native_plan);
        if (!paths.valid())
        { constraint_failure(result, paths); return result; }
      }
      if (localLibraryOnly)
      {
        const auto library = std::find_if(result.project.targets.begin(), result.project.targets.end(),
            [&](const auto &target) { return request.target && target.name == *request.target; });
        if (library == result.project.targets.end() || native::native_target_is_imported(*library) ||
            (library->kind != native::TargetKind::static_library && library->kind != native::TargetKind::shared_library))
        {
          fail(result, "prepared native libraries require a selected static/shared target owned by the source project",
              ExecutionStatus::Unsupported, 2);
          return result;
        }
      }
      if (!request.resolvedTargets.empty() && request.resolvedManifestIdentity != documentIdentity)
      { fail(result, "resolved native dependencies do not match the current root manifest"); return result; }
      std::optional<native::NativeWorkspace> workspace;
      const auto *resolvedTargets = &request.resolvedTargets;
      auto requestedTarget = request.target;
      std::set<std::string> defaultTargets;
      std::optional<native::TestRegistration> compileTest;
      if (workspaceDeclared)
      {
        if (!request.resolvedTargets.empty())
        { fail(result, "local workspace loading cannot be combined with an external dependency graph", ExecutionStatus::Unsupported, 2); return result; }
        auto loaded = native::resolve_native_workspace(
            {".", root, result.project, documentIdentity, manifestBytes}, &observation, &sourcePlatform,
            native::ConditionalInputAvailability::deferred_to_native_plan);
        if (loaded.cancelled)
        { fail(result, "native Engine build cancelled", ExecutionStatus::Cancelled, 130); return result; }
        if (!loaded.valid())
        { manifest_failure(result, loaded.issues.front()); return result; }
        workspace = std::move(*loaded.value);
        if (featuresInWorkspace) result.project = workspace->projects.front().project;
        if (requestedTarget)
        {
          const auto found = workspace->targetIdentities.find(*requestedTarget);
          if (found == workspace->targetIdentities.end())
          { fail(result, "workspace target was not found: " + *requestedTarget, ExecutionStatus::Unsupported, 2); return result; }
          requestedTarget = found->second;
        }
        defaultTargets = workspace->defaultTargets;
        resolvedTargets = &workspace->targets;
      }
      if (compileTestName)
      {
        if (workspace)
        {
          for (const auto &member : workspace->projects)
            for (const auto &test : member.project.tests)
              if (native::workspace_qualified_name(member.member, test.name) == *compileTestName)
              {
                compileTest = test;
                const auto target = native::workspace_qualified_name(member.member, test.target);
                compileTest->target = workspace->targetIdentities.at(target);
              }
        }
        else
          for (const auto &test : result.project.tests)
            if (test.name == *compileTestName)
            {
              compileTest = test;
              if (!resolvedTargets->empty())
                for (const auto &target : *resolvedTargets)
                  if (target.packageNodeId.empty() && target.localName == test.target) compileTest->target = target.buildName;
            }
        if (!compileTest || (compileTest->kind != native::NativeTestKind::compile_fail && compileTest->kind != native::NativeTestKind::compile_pass))
        { fail(result, "compiler-check test registration was not found", ExecutionStatus::Unsupported, 2); return result; }
        requestedTarget = compileTest->target;
      }
      const bool foreignIntermediate = sourcePlatform.operatingSystem &&
          sourcePlatform.operatingSystem != native::NativeOperatingSystem::linux_;
      if (const auto issue = native::gnu_native_target_capability_issue(sourcePlatform, request.controls, request.diagnosticMode, compileTest.has_value()); !issue.empty())
      { fail(result, issue, ExecutionStatus::Unsupported, 2); return result; }
      if (foreignIntermediate && sourcePlatform.operatingSystem != native::native_host_source_platform().operatingSystem && !request.targetTriple)
      { fail(result, "non-Linux native emission requires an explicit targetTriple assertion", ExecutionStatus::Unsupported, 2); return result; }
      auto languages = native::native_source_languages(result.project, *resolvedTargets, requestedTarget, defaultTargets,
          compileTest.has_value() || (request.controls.emit && !native::native_emission_requires_final_artifact(request.controls)),
          &sourcePlatform);
      if (!languages.valid())
      { fail(result, languages.issues.front(), ExecutionStatus::Unsupported, 2); return result; }
      if (result.project.format == 1 && !std::any_of(resolvedTargets->begin(), resolvedTargets->end(),
          [](const auto &entry) { return entry.projectFormat >= 2; }))
      { languages.c = false; languages.cxx = true; } // Preserve format 1's C++ backend contract.
      const bool targetRuntimeLink = (sourcePlatform.operatingSystem == native::NativeOperatingSystem::android ||
          sourcePlatform.operatingSystem == native::NativeOperatingSystem::wasi ||
          sourcePlatform.operatingSystem == native::NativeOperatingSystem::macos ||
          sourcePlatform.operatingSystem == native::NativeOperatingSystem::windows) && languages.linkRequired;
      const bool runtimeFreeTarget = (sourcePlatform.operatingSystem == native::NativeOperatingSystem::wasi ||
          sourcePlatform.operatingSystem == native::NativeOperatingSystem::macos) && native::native_disables_default_libraries(request.controls,
          split_compile_command(native::native_environment_value(environment, "LDFLAGS").value_or("")));
      const bool windowsLink = sourcePlatform.operatingSystem == native::NativeOperatingSystem::windows && targetRuntimeLink;
      auto probeMode = (requireStandardLibraryObservation || request.requireStandardLibraryObservation) ?
          native::NativeToolchainProbeMode::standard_library :
          windowsLink ? native::NativeToolchainProbeMode::compiler_only :
          native::native_toolchain_probe_mode(sourcePlatform, languages.linkRequired, runtimeFreeTarget);
      const auto primaryLanguage = languages.cxx ? native::NativeLanguage::cxx : native::NativeLanguage::c;
      InputFingerprintSession compilerInputs;
      auto tools = native::native_toolchain_identity(root,
          languages.cxx ? request.compiler : request.cCompiler, &observation, primaryLanguage, environment, stateOwner, &compilerInputs, probeMode, request.sysroot);
      if (cancelled()) return result;
      if (windowsLink)
      {
        // Identify the actual command dialect without requiring headers from
        // an unsupported backend. Supported MSVC linkage still observes the
        // selected standard library and SDK before any build task is planned.
        if (const auto finding = native::native_toolchain_observation_diagnostic(tools, primaryLanguage))
        { fail(result, finding->title, ExecutionStatus::Unsupported, 2); result.execution.diagnostics.back() = *finding; return result; }
        if (native::native_toolchain_matches(tools, sourcePlatform))
        {
          if (const auto issue = native::native_final_artifact_toolchain_issue(sourcePlatform, tools.compilerFamily); !issue.empty())
          { fail(result, issue, ExecutionStatus::Unsupported, 2); return result; }
          probeMode = native::NativeToolchainProbeMode::standard_library;
          tools = native::native_toolchain_identity(root, languages.cxx ? request.compiler : request.cCompiler,
              &observation, primaryLanguage, environment, stateOwner, &compilerInputs, probeMode, request.sysroot);
          if (cancelled()) return result;
        }
      }
      if (tools.compilerPath.starts_with("unresolved-sha256:") || !tools.compilerProgramsIssue.empty())
      {
        const auto finding = native::native_toolchain_observation_diagnostic(tools, primaryLanguage);
        fail(result, finding->title, ExecutionStatus::Unsupported, 2);
        result.execution.diagnostics.back() = *finding;
        return result;
      }
      if (!request.sysroot.empty() && tools.compilerFamily == "unknown")
      {
        fail(result, "cannot qualify the selected native sysroot, compiler or target headers", ExecutionStatus::Unsupported, 2);
        result.execution.diagnostics.back().category = vix::diagnostics::Category::toolchain;
        result.execution.diagnostics.back().domainCode = "invalid_sysroot";
        return result;
      }
      if (targetRuntimeLink && !runtimeFreeTarget && tools.compilerFamily == "unknown")
      { fail(result, sourcePlatform.operatingSystem == native::NativeOperatingSystem::android ?
          "Android target SDK headers or compiler facts could not be observed; intermediate-only emission does not establish final-link support" :
          sourcePlatform.operatingSystem == native::NativeOperatingSystem::macos ?
          "macOS target SDK headers or compiler facts could not be observed; compiler-only emission does not establish final-link support" :
          sourcePlatform.operatingSystem == native::NativeOperatingSystem::windows ?
          "Windows target SDK headers or compiler facts could not be observed; compiler-only emission does not establish final-link support" :
          "WASI target SDK headers or compiler facts could not be observed; compiler-only emission does not establish final-link support", ExecutionStatus::Unsupported, 2); return result; }
      const auto platform = native::native_host_toolchain_compatible(tools)
          ? native::native_platform_identity() : tools.compilerTarget;
      if (request.targetTriple ? (!native::native_compiler_targets_equivalent(*request.targetTriple, tools.compilerTarget) || !native::native_toolchain_matches(tools, sourcePlatform)) :
          !native::native_host_toolchain_compatible(tools))
      { fail(result, "native compiler target and observed data layout must match the declared targetTriple; without it the selected native compiler must target the supported host", ExecutionStatus::Unsupported, 2); return result; }
      if (const auto issue = native::native_toolchain_instrumentation_issue(tools, request.diagnosticMode); !issue.empty())
      { fail(result, issue, ExecutionStatus::Unsupported, 2); return result; }
      if (!request.controls.empty())
        if (const auto issue = native::native_toolchain_build_controls_issue(request.controls, request.diagnosticMode, tools.compilerFamily); !issue.empty())
        { fail(result, issue, ExecutionStatus::Unsupported, 2); return result; }
      if (tools.compilerFamily == "msvc")
      {
        const auto configured = native::detail::resolve_msvc_compiler_environment(root, environment);
        if (const auto issue = native::detail::msvc_environment_sanitizer_issue(configured, request.diagnosticMode); !issue.empty())
        { fail(result, issue, ExecutionStatus::Unsupported, 2); return result; }
        if (languages.linkRequired && !compileTest)
        {
          const auto linkEnvironment = native::detail::resolve_msvc_link_environment(root, environment);
          if (!linkEnvironment.valid()) { fail(result, linkEnvironment.issue, ExecutionStatus::Unsupported, 2); return result; }
          if (const auto issue = native::detail::msvc_link_environment_sanitizer_issue(linkEnvironment, request.diagnosticMode); !issue.empty())
          { fail(result, issue, ExecutionStatus::Unsupported, 2); return result; }
        }
      }
      std::optional<native::NativeToolchainIdentity> cTools;
      if (languages.c)
        cTools = primaryLanguage == native::NativeLanguage::c ? tools :
            native::native_toolchain_identity(root, request.cCompiler, &observation, native::NativeLanguage::c, environment, stateOwner, &compilerInputs, probeMode, request.sysroot);
      if (cancelled()) return result;
      if (cTools)
        if (const auto finding = native::native_toolchain_observation_diagnostic(*cTools, native::NativeLanguage::c))
        {
          fail(result, finding->title, ExecutionStatus::Unsupported, 2);
          result.execution.diagnostics.back() = *finding;
          return result;
        }
      if (cTools)
        if (const auto issue = native::native_toolchain_instrumentation_issue(*cTools, request.diagnosticMode); !issue.empty())
        { fail(result, issue, ExecutionStatus::Unsupported, 2); return result; }
      if (cTools && (!cTools->dataLayout.valid() || cTools->dataLayout != tools.dataLayout))
      { fail(result, "native C and C++ compiler data layouts must match the selected build context", ExecutionStatus::Unsupported, 2); return result; }
      if (cTools && request.targetTriple && (!native::native_compiler_targets_equivalent(*request.targetTriple, cTools->compilerTarget) || !native::native_toolchain_matches(*cTools, sourcePlatform)))
      { fail(result, "native C compiler does not match targetTriple", ExecutionStatus::Unsupported, 2); return result; }
      const auto compiler = tools.compilerPath;
      const auto identity = native::native_toolchain_identity_material(tools);
      auto contextTools = tools;
      contextTools.buildEnvironmentIdentity = sha256_hex(native::native_compiler_environment_identity(compiler, &observation, root, cTools ? &*cTools : nullptr, environment, &compilerInputs, nullptr, tools.compilerTarget, tools.sysroot, tools.compilerFamily));
      if (!request.stateDirectory.empty()) contextTools.buildEnvironmentIdentity = sha256_hex(contextTools.buildEnvironmentIdentity + "\nsource-owner=" + native::detail::native_command_path(root));
      result.context = native::make_native_build_state_context(stateOwner, request.profile, platform, contextTools,
          "native-engine", request.diagnosticMode);
      if (request.clean && !native::reset_native_build_state_context(result.context, result.diagnostic))
      { fail(result, result.diagnostic); return result; }
      auto configurationInputs = request.configurationInputs;
      if (workspace)
        configurationInputs.insert(configurationInputs.end(), workspace->configurationInputs.begin(), workspace->configurationInputs.end());
      else if (!request.sourceProject) configurationInputs.push_back({manifest, documentIdentity, false, root});
      const bool needsPreparation = native::has_native_generation(result.project) ||
          std::any_of(resolvedTargets->begin(), resolvedTargets->end(), [](const auto &entry) {
            return entry.generation || entry.target.hostTool || !entry.target.generatedSources.empty() ||
                !entry.target.generatedIncludes.empty() || !entry.target.generatorUses.empty();
          });
      const native::NativeGeneratedInputs *generated = nullptr;
      if (needsPreparation)
      {
        NativePreparationRequest preparation;
        preparation.plan = native::plan_native_generation(result.project, *resolvedTargets, root, requestedTarget, defaultTargets,
            !compileTest && native::native_emission_requires_final_artifact(request.controls), &sourcePlatform);
        preparation.projectRoot = root; preparation.stateRoot = result.context.backendDir / ".vix-generators";
        preparation.configurationIdentity = result.context.id;
        preparation.targetPlatform = sourcePlatform;
        preparation.configurationInputs = configurationInputs;
        preparation.host = request.host;
        preparation.stateDirectory = request.stateDirectory.empty() ? std::filesystem::path{} : stateOwner;
        Options options; options.jobs = request.jobs; options.stopRequested = request.stopRequested;
        result.preparation = prepare_native_inputs(preparation, options, signals);
        if (!result.preparation.success())
        {
          result.execution = result.preparation.execution; result.diagnostic = result.preparation.diagnostic; return result;
        }
        generated = &result.preparation.inputs;
        // Producer execution ends the earlier compiler observation phase.
        compilerInputs = InputFingerprintSession{};
      }
      if (compilerInputs.file_content_identity(tools.compilerPath) != tools.executableContentIdentity ||
          (cTools && compilerInputs.file_content_identity(cTools->compilerPath) != cTools->executableContentIdentity))
      { fail(result, "selected native compiler changed after toolchain observation"); return result; }
      const auto prefix = request.usage ? request.usage->prefix : std::filesystem::path{};
      if (resolvedTargets->empty())
        result.plan = native::plan_native_project(result.project, root, result.context.backendDir, compiler,
            identity, request.profile, request.diagnosticMode, requestedTarget, prefix, tools.libstdcxxAbi, request.usage, &observation, cTools ? &*cTools : nullptr,
            compileTest ? &*compileTest : nullptr, generated, environment, native::NativeBuildRole::target,
            request.controls.empty() ? nullptr : &request.controls, request.outputPath.value_or(std::filesystem::path{}), &compilerInputs, &tools);
      else
        result.plan = native::plan_resolved_native_graph(result.project, *resolvedTargets, root,
            result.context.backendDir, compiler, identity, request.profile, request.diagnosticMode,
            requestedTarget, prefix, tools.libstdcxxAbi, request.usage, &observation, cTools ? &*cTools : nullptr, defaultTargets,
            compileTest ? &*compileTest : nullptr, generated, environment, native::NativeBuildRole::target,
            request.controls.empty() ? nullptr : &request.controls, request.outputPath.value_or(std::filesystem::path{}), &compilerInputs, &tools);
      if (compilerInputs.file_content_identity(tools.compilerPath) != tools.executableContentIdentity ||
          (cTools && compilerInputs.file_content_identity(cTools->compilerPath) != cTools->executableContentIdentity))
      {
        std::string ignored; (void)native::publish_native_plan_outputs(result.plan, result.execution, ignored);
        fail(result, "selected native compiler changed during planning"); return result;
      }
      result.plan.configurationInputs.insert(result.plan.configurationInputs.end(), configurationInputs.begin(), configurationInputs.end());
      if (workspace) native::name_workspace_artifacts(result.plan, *workspace, request.target);
      if (request.outputPath && result.plan.valid() && result.plan.emittedArtifacts.size() + result.plan.inspections.size() != 1)
      {
        std::string ignored; (void)native::publish_native_plan_outputs(result.plan, result.execution, ignored);
        fail(result, "native output path is ambiguous: the emission request must produce exactly one file", ExecutionStatus::Unsupported, 2); return result;
      }
      if (cancelled())
      { (void)native::publish_native_plan_outputs(result.plan, result.execution, result.diagnostic); return result; }
      Options options;
      options.jobs = request.jobs;
      options.stopRequested = request.stopRequested;
      auto completed = execute_native_plan_impl(result.plan, options, &signals);
      static_cast<NativePlanExecution &>(result) = std::move(completed);
      if (result.success() && request.outputPath)
      {
        if (cancelled()) { result.emittedArtifacts.clear(); return result; }
        auto &emitted = result.emittedArtifacts.front();
        bool executable = false;
        if (emitted.category == native::NativeArtifactKind::artifact)
          for (const auto &artifact : result.plan.artifacts)
            if (artifact.path == emitted.path) executable = artifact.kind == native::TargetKind::executable;
        SdkRuntimeBundle runtime;
        if (executable)
        {
          std::string issue;
          auto projected = native::project_native_runtime_bundle(result.plan, emitted.path, issue);
          if (!projected)
          { result.emittedArtifacts.clear(); result.published = false; fail(result, issue); return result; }
          runtime = std::move(*projected);
        }
        auto publicationOwner = request.sourceProject ? root : manifest;
        if (request.sourceProject && request.sourceProject->targets.size() == 1 && request.sourceProject->targets.front().sources.size() == 1)
          publicationOwner = root / request.sourceProject->targets.front().sources.front();
        const auto published = publish_standalone_artifact(emitted.path, emitted.source.empty() ? publicationOwner : emitted.source,
            *request.outputPath, runtime.libraries.empty() ? nullptr : &runtime,
            executable ? StandaloneArtifactMode::executable : StandaloneArtifactMode::data);
        if (!published.succeeded)
        { result.emittedArtifacts.clear(); result.published = false; fail(result, published.diagnostic); }
        else
        {
          InputFingerprintSession publishedIdentity;
          const auto outputIdentity = publishedIdentity.file_content_identity(published.output);
          if (!outputIdentity || *outputIdentity != emitted.contentIdentity)
          { result.emittedArtifacts.clear(); result.published = false; fail(result, "published output changed before its identity could be returned"); }
          else emitted.path = published.output;
        }
        if (cancelled()) result.emittedArtifacts.clear();
      }
      if (needsPreparation)
      {
        result.execution.tasksRun += result.preparation.execution.tasksRun;
        result.execution.tasksSkipped += result.preparation.execution.tasksSkipped;
        result.execution.diagnosticsComplete = result.execution.diagnosticsComplete && result.preparation.execution.diagnosticsComplete;
        result.execution.events.insert(result.execution.events.begin(), result.preparation.execution.events.begin(), result.preparation.execution.events.end());
        result.execution.diagnostics.insert(result.execution.diagnostics.begin(), result.preparation.execution.diagnostics.begin(), result.preparation.execution.diagnostics.end());
        result.execution.taskResults.insert(result.execution.taskResults.begin(), result.preparation.execution.taskResults.begin(), result.preparation.execution.taskResults.end());
      }
      if (!result.success()) result.verifiedInputSnapshots.clear();
      return result;
    }();
    // The transaction lock and process-wide signal ownership have both ended.
    if (request.onEvent)
      for (const auto &event : outcome.execution.events)
        try { request.onEvent(event); } catch (...) {}
    return outcome;
  }
}
