#include <vix/engine/Engine.hpp>
#include "NativeArtifactNaming.hpp"
#include "NativePathDefinitions.hpp"
#include <vix/engine/NativeSourceSelection.hpp>
#include "NativePlatformEnvironment.hpp"
#include <vix/engine/InterruptionScope.hpp>
#include <vix/engine/NativeBuildLock.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeRuntime.hpp>
#include <vix/engine/NativeHostEnvironment.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <vix/env/Get.hpp>
#include <algorithm>
#include <iterator>
#include <map>
#include <set>
namespace vix::engine
{
  namespace
  {
    namespace fs = std::filesystem;
    std::string path_text(const fs::path &path)
    { const auto bytes = path.generic_u8string(); return {bytes.begin(), bytes.end()}; }
    fs::path source_path(const std::string &name)
    { std::u8string bytes; for (const char c : name) bytes.push_back(static_cast<char8_t>(static_cast<unsigned char>(c))); return fs::path{bytes}; }
    void fail(NativePreparationResult &result, std::string message,
        ExecutionStatus status = ExecutionStatus::Unsupported, int exitCode = 2)
    {
      result.execution.status = status; result.execution.exitCode = exitCode;
      result.diagnostic = std::move(message); result.published = false;
      Diagnostic finding; finding.identity = "engine.native_preparation"; finding.title = result.diagnostic;
      finding.origin = "engine"; finding.category = vix::diagnostics::Category::build;
      finding.basis = vix::diagnostics::ClaimBasis::observed; result.execution.diagnostics.push_back(std::move(finding));
    }
    struct Stop
    {
      const Options &options;
      const InterruptionScope &signals;
      static bool requested(void *context) noexcept
      {
        const auto &state = *static_cast<const Stop *>(context);
        return (state.options.stopRequested && state.options.stopRequested->load()) || state.signals.signal();
      }
    };
    native::NativeToolchainEnvironment host_environment(
        std::optional<native::NativeToolchainEnvironment> selected = std::nullopt)
    {
      native::NativeToolchainEnvironment result;
      // OS process essentials only. Target search paths, flags and runtimes
      // never become host compilation settings through ambient inheritance.
      if (!selected)
        for (const auto *name : {"PATH", "PATHEXT", "SystemRoot", "WINDIR", "COMSPEC", "TMP", "TEMP", "TMPDIR"})
          if (const auto value = vix::env::get(name)) result.variables.emplace_back(name, value.value());
      for (const auto *name : {"AR", "LDFLAGS", "CFLAGS", "CPPFLAGS", "CXXFLAGS", "CPATH", "C_INCLUDE_PATH",
          "CPLUS_INCLUDE_PATH", "LIBRARY_PATH", "COMPILER_PATH", "GCC_EXEC_PREFIX"})
        if (const auto value = vix::env::get(std::string{"HOST_"} + name)) result.variables.emplace_back(name, value.value());
      for (const auto names : {std::span<const std::string_view>{native::detail::apple_tool_environment},
          std::span<const std::string_view>{native::detail::windows_tool_environment}})
        for (const auto name : names)
          if (const auto value = vix::env::get(std::string{"HOST_"} + std::string{name})) result.variables.emplace_back(name, value.value());
      const auto epoch = vix::env::get("HOST_SOURCE_DATE_EPOCH");
      if (epoch) result.variables.emplace_back("SOURCE_DATE_EPOCH", epoch.value());
      else if (const auto common = vix::env::get("SOURCE_DATE_EPOCH")) result.variables.emplace_back("SOURCE_DATE_EPOCH", common.value());
      if (selected)
      {
        process::Command command; command.environment = std::move(result.variables);
        selected->apply(command); result.variables = std::move(command.environment);
      }
      return result;
    }
    std::string tool_identity(const native::NativeToolchainIdentity &tool)
    {
      return native::native_toolchain_identity_material(tool);
    }
  }
  NativePreparationResult Engine::prepare_native_inputs(const NativePreparationRequest &request,
      const Options &options) const
  {
    if (!request.projectRoot.is_absolute() || !request.stateRoot.is_absolute() ||
        (!request.stateDirectory.empty() && !request.stateDirectory.is_absolute()) || !request.plan.valid() || options.taskExecutor)
    {
      NativePreparationResult failed;
      fail(failed, !request.plan.valid() ? request.plan.selection.issues.front() :
          "native preparation requires absolute roots, a resolved graph and Engine-owned execution");
      return failed;
    }
    if (options.stopRequested && options.stopRequested->load())
    { NativePreparationResult cancelled; fail(cancelled, "native preparation cancelled", ExecutionStatus::Cancelled, 130); return cancelled; }
    std::error_code rootError;
    if (!fs::is_directory(request.projectRoot, rootError) || rootError)
    { NativePreparationResult failed; fail(failed, "native preparation project root is not an accessible directory"); return failed; }
    auto result = [&] {
      InterruptionScope signals(options.forwardInterrupts);
      if (!signals.valid()) { NativePreparationResult failed; fail(failed, "process interruption ownership is unavailable"); return failed; }
      native::NativeBuildLock lock(request.stateDirectory.empty() ? request.projectRoot : request.stateDirectory, options.stopRequested, &signals);
      if (!lock.valid())
      {
        NativePreparationResult failed;
        fail(failed, lock.cancelled() ? "native preparation cancelled" : "cannot lock native preparation context",
            lock.cancelled() ? ExecutionStatus::Cancelled : ExecutionStatus::Failed, lock.cancelled() ? 130 : 1);
        return failed;
      }
      auto execution = options; execution.onEvent = {};
      return prepare_native_inputs(request, execution, signals);
    }();
    if (options.onEvent)
      for (const auto &event : result.execution.events) try { options.onEvent(event); } catch (...) {}
    return result;
  }
  NativePreparationResult Engine::prepare_native_inputs(const NativePreparationRequest &request,
      const Options &options, const InterruptionScope &signals) const
  {
    NativePreparationResult result;
    if (options.taskExecutor) { fail(result, "native preparation requires Engine-owned process execution"); return result; }
    if (!request.plan.valid()) { fail(result, request.plan.selection.issues.front()); return result; }
    if (!signals.valid()) { fail(result, "process interruption ownership is unavailable"); return result; }
    if (!request.projectRoot.is_absolute() || !request.stateRoot.is_absolute())
    { fail(result, "native preparation requires absolute project and state roots"); return result; }
    result.plan.projectRoot = request.projectRoot; result.plan.buildRoot = request.stateRoot;
    result.plan.configurationInputs = request.configurationInputs;
    result.execution.status = ExecutionStatus::Succeeded;
    Stop stop{options, signals};
    process::ObservationOptions observation; observation.stopContext = &stop; observation.pollStop = &Stop::requested;
    observation.ownProcessGroup = true; observation.standardInput = std::string_view{}; observation.timeout = std::chrono::milliseconds{2000};
    const auto cancelled = [&] {
      if (!Stop::requested(&stop)) return false;
      fail(result, "native preparation cancelled", ExecutionStatus::Cancelled, 130); return true;
    };
    std::map<std::string, const native::ResolvedNativeTarget *> targets;
    std::vector<native::NativeTarget> targetGraph;
    native::detail::NativeArtifactTargetBindings artifactBindings(request.plan.targets);
    for (const auto &entry : request.plan.targets)
    {
      targets.emplace(entry.buildName, &entry);
      auto target = entry.target; target.name = entry.buildName; target.uses = entry.resolvedUses;
      std::vector<std::string> issues;
      if (!artifactBindings.apply(entry, target, issues)) { fail(result, issues.front()); return result; }
      if (!target.artifactUses.empty())
      {
        auto projected = native::select_native_artifact_uses(target, native::native_host_source_platform());
        if (!projected.valid()) { fail(result, projected.issues.front()); return result; }
        target = std::move(*projected.target);
      }
      targetGraph.push_back(std::move(target));
    }
    std::set<std::string> ordered;
    for (const auto &node : request.plan.selection.dependencyOrder)
    {
      const auto dependencies = request.plan.dependencies.find(node);
      const auto kinds = static_cast<unsigned>(request.plan.targetNodes.contains(node)) +
          static_cast<unsigned>(request.plan.hostNodes.contains(node)) + static_cast<unsigned>(request.plan.generators.contains(node));
      if (!request.plan.selection.selected.contains(node) || !ordered.insert(node).second || kinds != 1 ||
          dependencies == request.plan.dependencies.end() ||
          !std::all_of(dependencies->second.begin(), dependencies->second.end(), [&](const auto &dependency) { return ordered.contains(dependency) && dependency != node; }))
      { fail(result, "native preparation requires an unchanged resolved generation graph"); return result; }
      const auto checkTarget = [&](const auto &nodes) {
        const auto found = nodes.find(node); return found == nodes.end() || targets.contains(found->second);
      };
      if (!checkTarget(request.plan.targetNodes) || !checkTarget(request.plan.hostNodes))
      { fail(result, "native preparation target identity is not present in its resolved source graph"); return result; }
    }
    if (ordered != request.plan.selection.selected)
    { fail(result, "native preparation order does not cover its selected graph"); return result; }
    auto hostPlatform = request.host.targetTriple ? native::native_source_platform_from_compiler_target(*request.host.targetTriple) :
        native::native_host_source_platform();
    if (request.host.targetTriple)
    {
      const auto host = native::native_host_source_platform();
      if (!hostPlatform.operatingSystem || !hostPlatform.architecture || hostPlatform.operatingSystem != host.operatingSystem ||
          hostPlatform.architecture != host.architecture)
      { fail(result, "host targetTriple must identify the native host operating system and architecture"); return result; }
    }
    const bool needsHost = std::any_of(request.plan.selection.selected.begin(), request.plan.selection.selected.end(),
        [&](const auto &node) { return request.plan.hostNodes.contains(node); });
    native::NativeToolchainEnvironment hostEnvironment;
    native::NativeToolchainIdentity hostTools;
    InputFingerprintSession hostProbeInputs;
    std::optional<native::NativeToolchainIdentity> hostCTools;
    if (needsHost)
    {
      if (request.host.profile != "debug" && request.host.profile != "release")
      { fail(result, "host profile must be debug or release"); return result; }
      std::set<std::string> hostRoots;
      for (const auto &[node, identity] : request.plan.hostNodes)
        if (request.plan.selection.selected.contains(node))
        {
          const auto &target = targets.at(identity)->target;
          if (!target.sdkRequirements.empty())
          { fail(result, "host tools cannot inherit target SDK requirements; a verified host SDK context is not yet supported"); return result; }
          if (native::native_target_is_imported(target) && target.artifactRole != native::NativeBuildRole::host)
          { fail(result, "host tools cannot consume a target-role imported library: " + identity); return result; }
          if (!native::native_target_is_imported(target) && target.kind != native::TargetKind::interface_library) hostRoots.insert(identity);
        }
      std::optional<native::NativeToolchainEnvironment> installedHost;
#ifdef _WIN32
      const auto declaredHostEnvironment = host_environment();
      if (!request.host.environment && !declaredHostEnvironment.value("INCLUDE") &&
          !declaredHostEnvironment.value("LIB") && !declaredHostEnvironment.value("LIBPATH"))
      {
        const auto compiler = request.host.compiler.empty() ? native::native_environment_value(nullptr, "HOST_CXX").value_or("") : request.host.compiler;
        const auto cCompiler = request.host.cCompiler.empty() ? native::native_environment_value(nullptr, "HOST_CC").value_or("") : request.host.cCompiler;
        auto resolved = native::resolve_native_host_environment(request.projectRoot, compiler, cCompiler, &observation);
        if (!resolved.valid())
        { fail(result, resolved.cancelled ? "host environment discovery cancelled" : resolved.issue,
            resolved.cancelled ? ExecutionStatus::Cancelled : ExecutionStatus::Unsupported, resolved.cancelled ? 130 : 2); return result; }
        installedHost = std::move(resolved.environment);
      }
#endif
      hostEnvironment = request.host.environment ? *request.host.environment : host_environment(std::move(installedHost));
      if (const auto issue = hostEnvironment.issue(); !issue.empty()) { fail(result, issue); return result; }
      for (const auto *name : {"CFLAGS", "CPPFLAGS", "CXXFLAGS"})
        if (!hostEnvironment.value(name).value_or("").empty())
        { fail(result, std::string{"host "} + name + " requires typed compilation requirements"); return result; }
      native::NativeProject hostProject; hostProject.format = 2; hostProject.name = "native-host-tools";
      const auto languages = native::native_source_languages(hostProject, request.plan.targets, {}, hostRoots, false, &hostPlatform);
      if (!languages.valid()) { fail(result, languages.issues.front()); return result; }
      const auto cxx = request.host.compiler.empty() ? (request.host.environment ? std::string{} : native::native_environment_value(nullptr, "HOST_CXX").value_or("")) : request.host.compiler;
      const auto c = request.host.cCompiler.empty() ? (request.host.environment ? std::string{} : native::native_environment_value(nullptr, "HOST_CC").value_or("")) : request.host.cCompiler;
      hostTools = native::native_toolchain_identity(request.projectRoot, languages.cxx ? cxx : c, &observation,
          languages.cxx ? native::NativeLanguage::cxx : native::NativeLanguage::c, &hostEnvironment, request.stateDirectory, &hostProbeInputs, native::NativeToolchainProbeMode::standard_library, request.host.sysroot);
      if (cancelled()) return result;
      const auto hostIdentity = native::native_platform_identity();
      if (!native::native_host_toolchain_compatible(hostTools))
      { fail(result, "host tool compiler must target the supported host; target artifacts cannot be executed as host tools"); return result; }
      if (request.host.targetTriple && !native::native_compiler_targets_equivalent(*request.host.targetTriple, hostTools.compilerTarget))
      { fail(result, "host compiler does not match the declared host targetTriple"); return result; }
      hostPlatform = native::native_source_platform_from_compiler_target(hostTools.compilerTarget);
      if (languages.c)
        hostCTools = languages.cxx ? native::native_toolchain_identity(request.projectRoot, c, &observation, native::NativeLanguage::c, &hostEnvironment, request.stateDirectory, &hostProbeInputs, native::NativeToolchainProbeMode::standard_library, request.host.sysroot) : hostTools;
      if (cancelled()) return result;
      if (hostCTools && !native::native_host_toolchain_compatible(*hostCTools))
      { fail(result, "host C compiler must target the supported host"); return result; }
      if (hostCTools && request.host.targetTriple && !native::native_compiler_targets_equivalent(*request.host.targetTriple, hostCTools->compilerTarget))
      { fail(result, "host C compiler does not match the declared host targetTriple"); return result; }
      auto contextTools = hostTools;
      contextTools.buildEnvironmentIdentity = sha256_hex(native::native_compiler_environment_identity(hostTools.compilerPath,
          &observation, request.projectRoot, hostCTools ? &*hostCTools : nullptr, &hostEnvironment, &hostProbeInputs, nullptr, hostTools.compilerTarget, hostTools.sysroot, hostTools.compilerFamily));
      if (!request.stateDirectory.empty()) contextTools.buildEnvironmentIdentity = sha256_hex(contextTools.buildEnvironmentIdentity + "\nsource-owner=" + request.projectRoot.generic_string());
      result.hostContext = native::make_native_build_state_context(request.stateDirectory.empty() ? request.projectRoot : request.stateDirectory, request.host.profile, hostIdentity,
          contextTools, "native-host-tools", SanitizerMode::None);
      if (cancelled()) return result;
    }
    if (result.hostContext)
    {
      const auto &root = result.hostContext->backendDir;
      std::set<fs::path> destinations{root / "objects", root / ".vix-runtime", root / ".vix-staging", root / ".vix-generators"};
      for (const auto &[node, name] : request.plan.hostNodes)
        if (request.plan.selection.selected.contains(node))
        {
          const auto &target = targets.at(name)->target;
          if (!target.configuredHeaders.empty() || !target.configuredSources.empty()) destinations.insert(root / ".vix-generated");
        }
      for (const auto &[node, name] : request.plan.hostNodes)
        if (request.plan.selection.selected.contains(node))
        {
          const auto &target = targets.at(name)->target;
          if (native::native_target_is_imported(target) || target.kind == native::TargetKind::interface_library) continue;
          if (!hostPlatform.operatingSystem) { fail(result, "host artifact naming requires an observed operating system"); return result; }
          const auto names = native::detail::native_artifact_names(target, *hostPlatform.operatingSystem, name);
          if (!native::detail::reserve_native_artifact_names(names, root, destinations))
          { fail(result, "host artifacts have conflicting output/alias filenames across preparation stages: " + target.name + ".output-name"); return result; }
        }
    }
    std::map<std::string, std::shared_ptr<const GeneratedFileSet>> outputs;
    std::map<std::string, native::NativePlannedArtifact> hostArtifacts;
    std::map<std::string, std::set<fs::path>> hostRuntimeInputs;
    std::map<fs::path, native::NativeConfigurationInput> observations;
    const auto record = [&](const fs::path &file, const fs::path &resolved, const std::string &sha,
        const std::optional<fs::path> &symbolic = std::nullopt) {
      const auto [found, inserted] = observations.emplace(file, native::NativeConfigurationInput{file, sha, false, {}, resolved, symbolic});
      if (!inserted && (found->second.sha256 != sha || found->second.resolvedPathAtLoad != resolved ||
          (symbolic && found->second.symbolicTargetAtLoad && found->second.symbolicTargetAtLoad != symbolic)))
      { fail(result, "generator input observations changed during native preparation", ExecutionStatus::Failed, 1); return false; }
      // A later byte observation may add evidence; absence of locator facts
      // must never erase an earlier literal alias binding.
      if (symbolic) found->second.symbolicTargetAtLoad = symbolic;
      return true;
    };
    const auto preparedFor = [&](native::NativeBuildRole role) {
      native::NativeGeneratedInputs inputs;
      inputs.hostInputs = result.inputs.hostInputs;
      for (const auto &[node, files] : outputs) { (void)node; inputs.outputSets.push_back(files); }
      for (const auto &[name, input] : observations) { (void)name; inputs.observations.push_back(input); }
      for (const auto &entry : request.plan.targets)
      {
        const auto node = std::string{role == native::NativeBuildRole::host ? "host-target:" : "target:"} + entry.buildName;
        if (!request.plan.selection.selected.contains(node)) continue;
        const auto bindings = request.plan.targetGenerators.find(node);
        if (bindings == request.plan.targetGenerators.end()) { inputs.targets.emplace(entry.buildName, native::NativeGeneratedTargetInputs{}); continue; }
        native::NativeGeneratedTargetInputs prepared;
        bool available = true;
        for (const auto &[name, producer] : bindings->second) { (void)name; if (!outputs.contains(producer)) available = false; }
        if (!available) continue;
        for (const auto &source : entry.target.generatedSources)
          prepared.sources.push_back(outputs.at(bindings->second.at(source.generator))->directory / source_path(source.output));
        for (const auto &include : entry.target.generatedIncludes)
          prepared.includes.push_back({include.visibility, {path_text(outputs.at(bindings->second.at(include.generator))->directory / source_path(include.path))}});
        inputs.targets.emplace(entry.buildName, std::move(prepared));
      }
      return inputs;
    };
    const auto admit = [&](NativePlanExecution stage) {
      result.execution.tasksRun += stage.execution.tasksRun; result.execution.tasksSkipped += stage.execution.tasksSkipped;
      result.execution.diagnosticsComplete = result.execution.diagnosticsComplete && stage.execution.diagnosticsComplete;
      result.execution.events.insert(result.execution.events.end(), std::make_move_iterator(stage.execution.events.begin()), std::make_move_iterator(stage.execution.events.end()));
      result.execution.diagnostics.insert(result.execution.diagnostics.end(), std::make_move_iterator(stage.execution.diagnostics.begin()), std::make_move_iterator(stage.execution.diagnostics.end()));
      result.execution.taskResults.insert(result.execution.taskResults.end(), std::make_move_iterator(stage.execution.taskResults.begin()), std::make_move_iterator(stage.execution.taskResults.end()));
      result.execution.status = stage.execution.status; result.execution.exitCode = stage.execution.exitCode;
      result.published = stage.published; result.diagnostic = std::move(stage.diagnostic);
      return result.success();
    };
    std::set<std::string> completed;
    while (completed.size() < request.plan.selection.selected.size())
    {
      if (cancelled()) return result;
      std::set<std::string> hostBatch, generatorBatch;
      auto available = completed;
      for (const auto &node : request.plan.selection.dependencyOrder)
      {
        if (completed.contains(node)) continue;
        const auto &dependencies = request.plan.dependencies.at(node);
        if (!std::all_of(dependencies.begin(), dependencies.end(), [&](const auto &dependency) { return available.contains(dependency); })) continue;
        if (request.plan.targetNodes.contains(node))
        {
          if (std::all_of(dependencies.begin(), dependencies.end(), [&](const auto &dependency) { return completed.contains(dependency); }))
          { completed.insert(node); available.insert(node); }
          continue;
        }
        if (const auto host = request.plan.hostNodes.find(node); host != request.plan.hostNodes.end())
        {
          if (!std::all_of(dependencies.begin(), dependencies.end(), [&](const auto &dependency) {
                return completed.contains(dependency) || hostBatch.contains(dependency);
              })) continue;
          const auto &target = targets.at(host->second)->target;
          if (native::native_target_is_imported(target) || target.kind == native::TargetKind::interface_library)
          { completed.insert(node); available.insert(node); continue; }
          hostBatch.insert(node); available.insert(node);
        }
        else if (request.plan.generators.contains(node))
        {
          // A generator cannot consume an unpublished host stage. Group whole
          // generator chains only after all their host prerequisites complete.
          if (std::all_of(dependencies.begin(), dependencies.end(), [&](const auto &dependency) {
                return completed.contains(dependency) || generatorBatch.contains(dependency);
              }))
          { generatorBatch.insert(node); available.insert(node); }
        }
      }
      if (!hostBatch.empty())
      {
        InputFingerprintSession compilerInputs;
        auto inputs = preparedFor(native::NativeBuildRole::host);
        std::set<std::string> roots; for (const auto &node : hostBatch) roots.insert(request.plan.hostNodes.at(node));
        native::NativeProject project; project.format = 2; project.name = "native-host-tools";
        const auto plan = [&] {
          if (compilerInputs.file_content_identity(hostTools.compilerPath) != hostTools.executableContentIdentity ||
              (hostCTools && compilerInputs.file_content_identity(hostCTools->compilerPath) != hostCTools->executableContentIdentity))
          {
            native::NativeBuildPlan invalid;
            invalid.issues.push_back("selected host compiler changed after toolchain observation"); return invalid;
          }
          auto planned = native::plan_resolved_native_graph(project, request.plan.targets, request.projectRoot, result.hostContext->backendDir,
              hostTools.compilerPath, tool_identity(hostTools), request.host.profile, SanitizerMode::None, {}, {}, hostTools.libstdcxxAbi,
              {}, &observation, hostCTools ? &*hostCTools : nullptr, roots, nullptr, &inputs, &hostEnvironment, native::NativeBuildRole::host, nullptr, {}, &compilerInputs, &hostTools);
          if (compilerInputs.file_content_identity(hostTools.compilerPath) != hostTools.executableContentIdentity ||
              (hostCTools && compilerInputs.file_content_identity(hostCTools->compilerPath) != hostCTools->executableContentIdentity))
          { planned.issues.push_back("selected host compiler changed during planning"); }
          planned.configurationInputs.insert(planned.configurationInputs.end(), request.configurationInputs.begin(), request.configurationInputs.end());
          return planned;
        };
        auto build = plan();
        result.plan.tasks.insert(result.plan.tasks.end(), build.tasks.begin(), build.tasks.end());
        if (!admit(execute_native_plan(build, options, signals))) return result;
        // A post-publication cache-only plan observes the complete final .d
        // closure, including headers first discovered by this compilation.
        compilerInputs = InputFingerprintSession{};
        auto verified = plan();
        if (!verified.valid() || !verified.tasks.empty())
        {
          std::string ignored; ExecutionResult incomplete; (void)native::publish_native_plan_outputs(verified, incomplete, ignored);
          fail(result, verified.valid() ? "host inputs changed after building their tool" : verified.issues.front(), ExecutionStatus::Failed, 1); return result;
        }
        std::string diagnostic;
        if (!native::native_plan_configuration_matches(verified, diagnostic)) { fail(result, diagnostic, ExecutionStatus::Failed, 1); return result; }
        result.inputs.hostInputs.push_back(std::move(verified.inputSnapshot));
        InputFingerprintSession runtimeInputs;
        for (const auto &artifact : verified.artifacts)
        {
          for (const auto &runtime : verified.runtimeRequirements)
            if (runtime.artifact == artifact.path)
              for (const auto &name : runtime.names)
                hostRuntimeInputs[artifact.target].insert(runtime.directory / name);
          if (!artifact.aliases.empty())
          {
            std::error_code error;
            const auto primary = fs::canonical(artifact.path, error);
            const auto sha = error ? std::nullopt : runtimeInputs.sha256_file_identity_bounded(primary, 64 * 1024 * 1024);
            if (!sha) { fail(result, "cannot observe host library aliases", ExecutionStatus::Failed, 1); return result; }
            for (const auto &alias : artifact.aliases)
            {
              const auto target = fs::read_symlink(alias, error);
              if (error || target != artifact.path.filename() || fs::canonical(alias, error) != primary || error ||
                  !record(alias, primary, *sha, artifact.path.filename()))
              { fail(result, "host library alias changed after publication", ExecutionStatus::Failed, 1); return result; }
            }
          }
          hostArtifacts.insert_or_assign(artifact.target, artifact);
        }
        completed.insert(hostBatch.begin(), hostBatch.end());
        continue;
      }
      if (generatorBatch.empty())
      {
        if (completed.size() == request.plan.selection.selected.size()) break;
        fail(result, "native preparation graph cannot make progress"); return result;
      }
      native::NativeBuildPlan stage;
      stage.projectRoot = request.projectRoot; stage.buildRoot = request.stateRoot;
      stage.configurationInputs = request.configurationInputs;
      const auto known = preparedFor(native::NativeBuildRole::target);
      stage.configurationInputs.insert(stage.configurationInputs.end(), known.observations.begin(), known.observations.end());
      stage.generatedFileSets = known.outputSets; stage.inheritedInputSnapshots = known.hostInputs;
      for (const auto &node : request.plan.selection.dependencyOrder)
      {
        if (!generatorBatch.contains(node)) continue;
        const auto &resolved = request.plan.generators.at(node); const auto &declaration = resolved.declaration;
        const auto &platform = resolved.role == native::NativeBuildRole::host ? hostPlatform : request.targetPlatform;
        if (!declaration.operatingSystems.empty() || !declaration.architectures.empty())
        {
          const auto enabled = native::native_source_group_matches({{}, declaration.operatingSystems, declaration.architectures}, platform);
          if (!enabled || !*enabled) { fail(result, "required generator is not enabled for its build platform: " + declaration.name); return result; }
        }
        BuildTask task; task.id = node; task.kind = BuildTaskKind::Generate;
        task.workingDirectory = resolved.sourceRoot; task.inheritEnvironment = false; task.timeout = declaration.timeout;
        task.commandHash = resolved.role == native::NativeBuildRole::host ? result.hostContext->id : request.configurationIdentity;
        task.environment = declaration.environment;
        for (const auto &name : declaration.inheritedEnvironment)
          if (const auto value = vix::env::get(name)) task.environment.emplace_back(name, value.value());
        auto tool = source_path(declaration.executable);
        if (!resolved.hostTarget.empty())
        {
          const auto artifact = hostArtifacts.find(resolved.hostTarget);
          if (artifact == hostArtifacts.end()) { fail(result, "generator host tool was not published: " + declaration.name); return result; }
          tool = artifact->second.path;
          process::Command runtime;
          runtime.environment = task.environment; runtime.inheritEnvironment = false;
          if (hostPlatform.operatingSystem == native::NativeOperatingSystem::windows)
          {
            // Built host tools need the selected developer runtime search path.
            // External generators retain their explicit environment allowlist.
            const native::NativeToolchainEnvironment overrides{runtime.environment};
            if (!overrides.value("PATH"))
              if (const auto path = hostEnvironment.value("PATH")) runtime.environment.emplace_back("PATH", *path);
          }
          std::string runtimeIssue;
          if (!native::prepare_native_runtime_environment(runtime, hostPlatform.operatingSystem,
              artifact->second.runtimeLibraryDirectories, runtimeIssue))
          { fail(result, "generator host runtime: " + runtimeIssue); return result; }
          task.environment = std::move(runtime.environment);
        }
        else if (tool.is_relative() && tool.has_parent_path()) tool = resolved.sourceRoot / tool;
        task.command = {path_text(tool)}; task.command.insert(task.command.end(), declaration.arguments.begin(), declaration.arguments.end());
        auto recipe = std::make_shared<GeneratedFilesTask>();
        recipe->stateRoot = (resolved.role == native::NativeBuildRole::host ? result.hostContext->backendDir / ".vix-generators" : request.stateRoot) / sha256_hex(node);
        recipe->outputs = declaration.outputs; recipe->stdoutOutput = declaration.stdoutOutput; recipe->isolatedWorkingDirectory = true; recipe->workingSubdirectory = declaration.workingDirectory;
        for (const auto &dependency : resolved.dependencies)
          if (generatorBatch.contains(dependency)) task.deps.push_back(dependency);
          else recipe->priorOutputs.emplace(dependency, outputs.at(dependency));
        for (const auto &input : declaration.inputs)
          if (!input.path.empty()) recipe->inputs.push_back({resolved.sourceRoot / source_path(input.path), {}, {}});
          else
          {
            const auto producer = std::find_if(resolved.dependencies.begin(), resolved.dependencies.end(), [&](const auto &identity) {
              return request.plan.generators.at(identity).declaration.name == input.generator;
            });
            if (producer == resolved.dependencies.end()) { fail(result, "unresolved generator input producer: " + input.generator); return result; }
            recipe->inputs.push_back({{}, *producer, input.output});
          }
        if (!resolved.hostTarget.empty())
        {
          const auto closure = native::resolve_target_closure(targetGraph, {resolved.hostTarget});
          if (!closure.valid()) { fail(result, closure.issues.front()); return result; }
          // The generator cache must bind the actual loader inputs, not only
          // their original import sources. A later outer snapshot check cannot
          // revoke a generated result already admitted under an incorrect key.
          std::set<fs::path> runtimeInputs;
          for (const auto &dependency : closure.selected)
            if (const auto found = hostRuntimeInputs.find(dependency); found != hostRuntimeInputs.end())
              runtimeInputs.insert(found->second.begin(), found->second.end());
          for (const auto &file : runtimeInputs) recipe->inputs.push_back({file, {}, {}});
          for (const auto &dependency : closure.selected)
            if (dependency != resolved.hostTarget)
              if (const auto artifact = hostArtifacts.find(dependency); artifact != hostArtifacts.end())
              {
                recipe->inputs.push_back({artifact->second.path, {}, {}});
                for (const auto &alias : artifact->second.aliases) recipe->inputs.push_back({alias, {}, {}});
              }
        }
        task.generation = std::move(recipe); stage.tasks.push_back(std::move(task));
      }
      result.plan.tasks.insert(result.plan.tasks.end(), stage.tasks.begin(), stage.tasks.end());
      auto executed = execute_native_plan(stage, options, signals);
      for (const auto &task : executed.execution.taskResults)
        if (task.generatedFiles)
        {
          outputs.emplace(task.taskId, task.generatedFiles);
          for (const auto &file : task.generatedFiles->files)
            if (!record(task.generatedFiles->directory / source_path(file.name), task.generatedFiles->directory / source_path(file.name), file.sha256)) return result;
          for (const auto &input : task.generatedFiles->observedInputs)
            if (!record(input.path, input.resolvedPath, input.sha256)) return result;
        }
      if (!admit(std::move(executed))) return result;
      for (const auto &node : generatorBatch)
        if (!outputs.contains(node)) { fail(result, "native generator completed without verified output evidence"); return result; }
      completed.insert(generatorBatch.begin(), generatorBatch.end());
    }
    auto finalInputs = preparedFor(native::NativeBuildRole::target);
    native::NativeBuildPlan gate; gate.projectRoot = request.projectRoot; gate.buildRoot = request.stateRoot;
    gate.configurationInputs = request.configurationInputs;
    gate.configurationInputs.insert(gate.configurationInputs.end(), finalInputs.observations.begin(), finalInputs.observations.end());
    gate.generatedFileSets = finalInputs.outputSets; gate.inheritedInputSnapshots = finalInputs.hostInputs;
    std::string diagnostic;
    if (!native::native_plan_configuration_matches(gate, diagnostic)) { fail(result, diagnostic, ExecutionStatus::Failed, 1); return result; }
    result.inputs = std::move(finalInputs);
    for (auto &[name, artifact] : hostArtifacts) { (void)name; result.hostArtifacts.push_back(std::move(artifact)); }
    result.published = true;
    return result;
  }
}
