#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/NativeBuildLock.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/env/GetOr.hpp>
#include <array>
#include <algorithm>
#include <iterator>
#include <fstream>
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
    if (!plan.valid())
    { fail(result, plan.issues.front(), ExecutionStatus::Unsupported, 2); return result; }
    if (!native::native_plan_configuration_matches(plan, result.diagnostic))
    { fail(result, result.diagnostic); return result; }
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
    if (result.execution.success() && !native::native_plan_configuration_matches(plan, result.diagnostic))
      fail(result, result.diagnostic);
    // A failed/cancelled execution still passes through publication to retire
    // this operation's temporary files. Existing final artifacts stay intact.
    const auto previousFailure = result.diagnostic;
    result.published = native::publish_native_plan_outputs(plan, result.execution, result.diagnostic);
    if (!previousFailure.empty() && !result.execution.success()) result.diagnostic = previousFailure;
    if (!result.published && result.execution.success()) fail(result, result.diagnostic);
    if (result.published && ((options.stopRequested && options.stopRequested->load()) ||
        (signals && signals->signal())))
      fail(result, "native Engine build cancelled", ExecutionStatus::Cancelled, 130);
    return result;
  }

  NativeBuildResult Engine::build(const NativeBuildRequest &request) const
  {
    auto outcome = [&]() -> NativeBuildResult
    {
      NativeBuildResult result;
      InterruptionScope signals(request.forwardInterrupts);
      if (!signals.valid())
      { fail(result, "process interruption ownership is unavailable", ExecutionStatus::Unsupported, 2); return result; }
      StopObservation stop{request.stopRequested, &signals};
      const auto cancelled = [&] {
        if (!StopObservation::stopped(&stop)) return false;
        fail(result, "native Engine build cancelled", ExecutionStatus::Cancelled, 130); return true;
      };
      if (cancelled()) return result;
      for (const char *name : {"CXXFLAGS", "CPPFLAGS"})
        if (!vix::env::get_or(name).empty())
        { fail(result, std::string{name} + " is not supported by the native Engine planner because its effects cannot be validated",
            ExecutionStatus::Unsupported, 2); return result; }
      if (request.profile != "debug" && request.profile != "release")
      { fail(result, "native profile must be debug or release", ExecutionStatus::Unsupported, 2); return result; }
      std::error_code error;
      const auto root = std::filesystem::absolute(request.projectRoot, error).lexically_normal();
      if (error) { fail(result, "cannot resolve native project root"); return result; }
      if (!std::filesystem::is_directory(root, error) || error)
      { fail(result, "native project root is not a directory"); return result; }
      native::NativeBuildLock lock(root, request.stopRequested, &signals);
      if (!lock.valid())
      { fail(result, lock.cancelled() ? "native Engine build cancelled" : "cannot lock native Engine build-state root",
          lock.cancelled() ? ExecutionStatus::Cancelled : ExecutionStatus::Failed, lock.cancelled() ? 130 : 1); return result; }
      const auto manifest = root / "vix.toml";
      if (!std::filesystem::is_regular_file(manifest, error) || error)
      { fail(result, "native project manifest is not a regular file: " + manifest.string()); return result; }
      std::ifstream input(manifest, std::ios::binary);
      std::string text;
      std::array<char, 8192> buffer{};
      constexpr std::size_t maximumManifestBytes = 16 * 1024 * 1024;
      while (input.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) || input.gcount())
      {
        const auto count = static_cast<std::size_t>(input.gcount());
        if (count > maximumManifestBytes - text.size())
        { fail(result, "native project manifest exceeds the supported size limit"); return result; }
        text.append(buffer.data(), count);
      }
      if (input.bad() || !input.eof())
      { fail(result, "cannot read native project manifest: " + manifest.string()); return result; }
      const auto documentIdentity = sha256_hex(text);
      auto parsed = native::parse_native_manifest_text(text, manifest.string());
      if (!parsed.valid())
      {
        fail(result, parsed.issues.front().message, ExecutionStatus::Unsupported, 2);
        auto &finding = result.execution.diagnostics.back();
        finding.domainCode = native::to_string(parsed.issues.front().code);
        finding.notes.push_back("field: " + parsed.issues.front().fieldPath);
        if (const auto &location = parsed.issues.front().location)
        {
          vix::diagnostics::SourceLocation primary;
          primary.file = location->source;
          primary.line = location->line; primary.column = location->column;
          finding.primary = std::move(primary);
        }
        return result;
      }
      result.project = std::move(*parsed.value);
      const auto validated = native::validate_native_project(result.project);
      if (!validated.valid())
      { constraint_failure(result, validated); return result; }
      const auto paths = native::validate_native_project_paths(result.project, root);
      if (!paths.valid())
      { constraint_failure(result, paths); return result; }
      if (!request.resolvedTargets.empty() && request.resolvedManifestIdentity != documentIdentity)
      { fail(result, "resolved native dependencies do not match the current root manifest"); return result; }
      process::ObservationOptions observation;
      observation.stopRequested = request.stopRequested;
      observation.stopContext = &stop;
      observation.pollStop = &StopObservation::stopped;
      observation.ownProcessGroup = true;
      native::NativeSourceLanguages languages;
      languages.cxx = true; // Format 1 has only the C++ native backend contract.
      if (result.project.format >= 2 || std::any_of(request.resolvedTargets.begin(), request.resolvedTargets.end(),
          [](const auto &entry) { return entry.projectFormat >= 2; }))
        languages = native::native_source_languages(result.project, request.resolvedTargets, request.target);
      if (!languages.valid())
      { fail(result, languages.issues.front(), ExecutionStatus::Unsupported, 2); return result; }
      const auto primaryLanguage = languages.cxx ? native::NativeLanguage::cxx : native::NativeLanguage::c;
      const auto tools = native::native_toolchain_identity(root,
          languages.cxx ? request.compiler : request.cCompiler, &observation, primaryLanguage);
      if (cancelled()) return result;
      const auto platform = native::native_platform_identity();
      const auto architecture = platform.substr(0, platform.find('-'));
      if ((tools.compilerFamily != "gcc" && tools.compilerFamily != "clang") ||
          tools.compilerTarget.find("linux") == std::string::npos || !tools.compilerTarget.starts_with(architecture))
      { fail(result, "native Engine currently requires GCC or Clang targeting the Linux host", ExecutionStatus::Unsupported, 2); return result; }
      std::optional<native::NativeToolchainIdentity> cTools;
      if (languages.c)
        cTools = primaryLanguage == native::NativeLanguage::c ? tools :
            native::native_toolchain_identity(root, request.cCompiler, &observation, native::NativeLanguage::c);
      const auto compiler = tools.compilerPath;
      const auto identity = tools.compilerPath + "\n" + tools.compilerFamily + "\n" +
          tools.compilerVersion + "\n" + tools.compilerTarget + "\n" +
          tools.cxxStandardLibrary + "\n" + tools.libstdcxxAbi + "\n" +
          std::to_string(tools.executableSize) + ":" + std::to_string(tools.executableMtimeTicks);
      auto contextTools = tools;
      contextTools.buildEnvironmentIdentity = sha256_hex(native::native_compiler_environment_identity(compiler, &observation, root, cTools ? &*cTools : nullptr));
      result.context = native::make_native_build_state_context(root, request.profile, platform, contextTools,
          "native-engine", request.diagnosticMode);
      if (request.clean && !native::reset_native_build_state_context(result.context, result.diagnostic))
      { fail(result, result.diagnostic); return result; }
      const auto prefix = request.usage ? request.usage->prefix : std::filesystem::path{};
      if (request.resolvedTargets.empty())
        result.plan = native::plan_native_project(result.project, root, result.context.backendDir, compiler,
            identity, request.profile, request.diagnosticMode, request.target, prefix, tools.libstdcxxAbi, request.usage, &observation, cTools ? &*cTools : nullptr);
      else
        result.plan = native::plan_resolved_native_graph(result.project, request.resolvedTargets, root,
            result.context.backendDir, compiler, identity, request.profile, request.diagnosticMode,
            request.target, prefix, tools.libstdcxxAbi, request.usage, &observation, cTools ? &*cTools : nullptr);
      result.plan.configurationInputs = request.configurationInputs;
      result.plan.configurationInputs.push_back({manifest, documentIdentity});
      if (cancelled())
      { (void)native::publish_native_plan_outputs(result.plan, result.execution, result.diagnostic); return result; }
      Options options;
      options.jobs = request.jobs;
      options.stopRequested = request.stopRequested;
      auto completed = execute_native_plan_impl(result.plan, options, &signals);
      static_cast<NativePlanExecution &>(result) = std::move(completed);
      return result;
    }();
    // The transaction lock and process-wide signal ownership have both ended.
    if (request.onEvent)
      for (const auto &event : outcome.execution.events)
        try { request.onEvent(event); } catch (...) {}
    return outcome;
  }
}
