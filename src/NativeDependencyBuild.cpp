#include <vix/engine/NativeDependencyBuild.hpp>
#include <vix/engine/NativeHostEnvironment.hpp>
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeLinkOptions.hpp>
#include <vix/engine/CompileCommands.hpp>
#include <vix/engine/DependencyFile.hpp>
#include <vix/engine/NativeValidation.hpp>
#include "NativeEnvironmentValue.hpp"
#include "NativeCompileCommand.hpp"
#include <algorithm>
namespace vix::engine
{
  NativeDependencyPreparation prepare_native_dependency_libraries(const Engine &engine,
      const NativeBuildRequest &request, const std::map<std::string, std::filesystem::path> &stateOwners,
      const std::set<std::string> &defaultTargets)
  try
  {
    namespace n = native;
    NativeDependencyPreparation result; result.targets = request.resolvedTargets;
    const auto fail = [&](std::string reason, ExecutionStatus status = ExecutionStatus::Unsupported) {
      result.status = status; result.diagnostic = std::move(reason);
    };
    if (stateOwners.empty()) return result;
    if (request.stopRequested && request.stopRequested->load())
    { fail("native dependency preparation cancelled", ExecutionStatus::Cancelled); return result; }
    if (result.targets.size() > 100000 || stateOwners.size() > result.targets.size())
    { fail("shared native dependency graph exceeds its target/owner budget"); return result; }
    if (request.controls.emit && !n::native_emission_requires_final_artifact(request.controls)) return result;
    const auto root = n::read_native_project(request.projectRoot);
    if (!root.valid()) { fail("cannot read dependency consumer manifest"); return result; }
    if (root.value->manifestIdentity != request.resolvedManifestIdentity)
    { fail("resolved native dependencies do not match the current root manifest"); return result; }
#ifdef _WIN32
    if (!request.environment)
    {
      process::ObservationOptions observation;
      observation.stopRequested = request.stopRequested; observation.forwardInterrupts = request.forwardInterrupts;
      auto environment = n::resolve_native_host_environment(request.projectRoot, request.compiler, request.cCompiler, &observation);
      if (!environment.valid())
      {
        fail(environment.cancelled ? "native environment discovery cancelled" : environment.issue,
            environment.cancelled ? ExecutionStatus::Cancelled : ExecutionStatus::Unsupported);
        return result;
      }
      if (environment.environment)
      {
        auto configured = request; configured.environment = std::move(environment.environment);
        return prepare_native_dependency_libraries(engine, configured, stateOwners, defaultTargets);
      }
    }
#endif
    std::map<std::string, std::filesystem::path> sources;
    std::map<std::string, std::size_t> indices;
    for (std::size_t index = 0; index != result.targets.size(); ++index)
    {
      const auto &entry = result.targets[index];
      if (!indices.emplace(entry.buildName, index).second)
      { fail("duplicate resolved native dependency target identity"); return result; }
      if (entry.packageNodeId.empty()) continue;
      const auto [source, inserted] = sources.emplace(entry.packageNodeId, entry.sourceRoot);
      if (!entry.sourceRoot.is_absolute() || (!inserted && source->second != entry.sourceRoot))
      { fail("resolved dependency owner requires one absolute source root"); return result; }
    }
    for (const auto &[owner, state] : stateOwners)
      if (owner.empty() || !sources.contains(owner) || !state.is_absolute() || state.lexically_normal() == sources.at(owner).lexically_normal())
      { fail("shared dependency storage requires a known owner and a distinct absolute build-state root"); return result; }
    std::vector<n::NativeConfigurationInput> manifests;
    for (const auto &[owner, source] : sources)
    {
      (void)owner;
      const auto document = n::read_native_project(source);
      if (!document.valid()) { fail("cannot observe resolved dependency owner manifest"); return result; }
      manifests.push_back({source / "vix.toml", document.value->manifestIdentity});
      for (const auto &[identity, state] : stateOwners)
      {
        (void)identity;
        const auto relative = state.lexically_normal().lexically_relative(source.lexically_normal());
        if (!relative.empty() && !relative.is_absolute() && *relative.begin() != "..")
        { fail("shared dependency build state cannot be placed inside a source owner"); return result; }
      }
    }
    auto bound = n::resolve_native_target_bindings(result.targets);
    if (!bound.valid()) { fail(bound.issues.front()); return result; }
    const auto platform = request.targetTriple ? n::native_source_platform_from_compiler_target(*request.targetTriple) : n::native_host_source_platform();
    for (auto &target : bound.targets)
      if (!target.artifactUses.empty())
      {
        auto selected = n::select_native_artifact_uses(target, platform);
        if (!selected.valid()) { fail(selected.issues.front()); return result; }
        target = std::move(*selected.target);
      }
    auto roots = defaultTargets;
    if (roots.empty())
      for (const auto &entry : result.targets)
        if (entry.packageNodeId.empty() && entry.target.defaultBuild && !entry.target.hostTool &&
            !n::native_target_is_imported(entry.target) && entry.target.kind != n::TargetKind::interface_library)
          roots.insert(entry.buildName);
    const auto selection = n::resolve_targets(bound.targets, request.target, roots);
    if (!selection.valid()) { fail(selection.issues.front()); return result; }
    const auto languages = n::native_source_languages(root.value->project, result.targets, request.target, roots, false, &platform);
    if (!languages.valid()) { fail(languages.issues.front()); return result; }
    const auto *environment = request.environment ? &*request.environment : nullptr;
    const bool requireStandardLibrary = n::native_toolchain_probe_mode(platform, languages.linkRequired,
        n::native_disables_default_libraries(request.controls,
            split_compile_command(n::native_environment_value(environment, "LDFLAGS").value_or("")))) ==
        n::NativeToolchainProbeMode::standard_library;
    auto compiler = request.compiler; auto cCompiler = request.cCompiler;
    const auto resolve = [&](std::string &command, n::NativeLanguage language) {
      if (command.empty() && !environment) return true;
      if (!command.empty())
      {
        const auto executable = n::resolve_native_executable(n::detail::native_environment_path(command), request.projectRoot, environment);
        if (!executable) { fail("selected compiler is unavailable in the dependency consumer context"); return false; }
        command = n::detail::native_command_path(*executable); return true;
      }
      // A closed environment's relative PATH and compiler selections belong
      // to the requesting project. Resolve with the existing tool observer
      // before each child changes its project directory.
      process::ObservationOptions observation; observation.stopRequested = request.stopRequested;
      const auto tool = n::native_toolchain_identity(request.projectRoot, {}, &observation, language, environment,
          request.stateDirectory, nullptr, n::NativeToolchainProbeMode::compiler_only, request.sysroot);
      if (const auto issue = n::native_toolchain_observation_diagnostic(tool, language))
      { fail(issue->title); return false; }
      command = tool.compilerPath; return true;
    };
    if ((languages.cxx && !resolve(compiler, n::NativeLanguage::cxx)) ||
        (languages.c && !resolve(cCompiler, n::NativeLanguage::c))) return result;
    for (const auto &name : selection.dependencyOrder)
    {
      if (request.stopRequested && request.stopRequested->load())
      { fail("native dependency preparation cancelled", ExecutionStatus::Cancelled); return result; }
      auto &entry = result.targets.at(indices.at(name));
      if (!stateOwners.contains(entry.packageNodeId) || entry.target.hostTool || n::native_target_is_imported(entry.target) ||
          (entry.target.kind != n::TargetKind::static_library && entry.target.kind != n::TargetKind::shared_library)) continue;
      const auto document = n::read_native_project(entry.sourceRoot);
      if (!document.valid()) { fail("cannot read shared dependency owner manifest: " + entry.packageNodeId); return result; }
      const auto validation = n::validate_native_project(document.value->project);
      if (!validation.valid()) { fail(validation.issues.front().message); return result; }
      NativeBuildRequest child = request;
      child.compiler = compiler; child.cCompiler = cCompiler;
      if (!child.sysroot.empty()) child.sysroot = normalize_dependency_path(std::filesystem::absolute(request.projectRoot / child.sysroot));
      if (!child.host.sysroot.empty()) child.host.sysroot = normalize_dependency_path(std::filesystem::absolute(request.projectRoot / child.host.sysroot));
      child.projectRoot = entry.sourceRoot; child.target = entry.localName;
      child.stateDirectory = stateOwners.at(entry.packageNodeId);
      child.clean = false; child.controls = {}; child.outputPath.reset(); child.sourceProject.reset();
      child.configurationInputs = manifests; child.resolvedTargets.clear();
      child.resolvedManifestIdentity = document.value->manifestIdentity;
      std::map<std::string, std::string> names;
      std::map<const n::NativeGenerationCatalog *, std::shared_ptr<const n::NativeGenerationCatalog>> catalogs;
      for (const auto &node : result.targets)
        if (!node.packageNodeId.empty()) names.emplace(node.buildName,
            node.packageNodeId == entry.packageNodeId ? node.localName : node.buildName);
      std::set<std::string> unique;
      for (const auto &[identity, local] : names)
      {
        (void)identity;
        if (!unique.insert(local).second)
        { fail("shared dependency local target identity collides with another resolved target"); return result; }
      }
      const auto remap = [&](const std::string &identity) -> std::string {
        const auto found = names.find(identity); return found == names.end() ? identity : found->second;
      };
      for (const auto &node : result.targets)
      {
        if (node.packageNodeId.empty()) continue;
        auto projected = node; projected.buildName = remap(node.buildName);
        if (node.buildName == entry.buildName) projected.preparedLibrary.reset();
        if (node.packageNodeId == entry.packageNodeId) projected.packageNodeId.clear();
        for (auto &use : projected.resolvedUses) use.target = remap(use.target);
        for (auto &target : projected.resolvedArtifactTargets) target = remap(target);
        if (projected.generation)
        {
          auto &catalog = catalogs[projected.generation.get()];
          if (!catalog)
          {
            auto adapted = std::make_shared<n::NativeGenerationCatalog>(*projected.generation);
            for (auto &[generator, target] : adapted->hostTargets) { (void)generator; target = remap(target); }
            catalog = std::move(adapted);
          }
          projected.generation = catalog;
        }
        child.resolvedTargets.push_back(std::move(projected));
      }
      auto built = engine.build_native_library(child, requireStandardLibrary);
      if (!built.success() || !built.library)
      {
        fail(built.diagnostic.empty() ? "native dependency library preparation failed" : built.diagnostic,
            built.execution.status == ExecutionStatus::Succeeded ? ExecutionStatus::Failed : built.execution.status);
        result.libraries.push_back({entry.packageNodeId, name, std::move(built)}); return result;
      }
      entry.preparedLibrary = built.library;
      result.libraries.push_back({entry.packageNodeId, name, std::move(built)});
    }
    return result;
  }
  catch (const std::exception &error)
  {
    NativeDependencyPreparation result; result.status = ExecutionStatus::Failed;
    result.diagnostic = "cannot prepare native dependency libraries: " + std::string{error.what()};
    return result;
  }
}
