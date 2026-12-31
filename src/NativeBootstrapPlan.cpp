#include <vix/engine/NativeBootstrapPlan.hpp>
#include <vix/engine/BuildScheduler.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/DependencyFile.hpp>
#include <vix/engine/ObjectCache.hpp>
#include "PhysicalPath.hpp"
#include "NativeEnvironmentValue.hpp"
#include "BootstrapDirectoryNamespace.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>

namespace vix::engine::bootstrap
{
  namespace
  {
    namespace fs = std::filesystem;
    std::optional<fs::path> below(const fs::path &path, const fs::path &root)
    {
      const auto value = path.lexically_relative(root);
      if (value.empty() || value.is_absolute()) return std::nullopt;
      for (const auto &part : value) if (part == "..") return std::nullopt;
      return value;
    }
    void replace(std::string &value, std::string_view from, std::string_view to)
    {
      std::size_t position = 0;
      while ((position = value.find(from, position)) != value.npos)
      {
        const auto end = position + from.size();
        if (end != value.size() && value[end] != '/' && value[end] != '\\')
        { position = end; continue; }
        value.replace(position, from.size(), to); position += to.size();
      }
    }
  }

  ReadResult export_native_plan(const NativeBuildResult &build)
  {
    if (!build.success() || !build.plan.valid() || build.plan.tasks.empty() || !build.plan.cachedObjects.empty() ||
        build.execution.tasksSkipped != 0 || build.execution.tasksRun != build.plan.tasks.size())
      return {{}, "bootstrap export requires a complete successful cold native build"};
    if (!build.preparation.plan.tasks.empty() || !build.plan.generatedFileSets.empty() ||
        !build.plan.configuredHeaders.empty() || !build.plan.configuredSources.empty() || !build.plan.inspections.empty() ||
        !build.plan.runtimeRequirements.empty() || !build.plan.compilerChecks.empty())
      return {{}, "bootstrap export requires a prepared compile/archive/link source closure"};
    if (!build.plan.inheritedInputSnapshots.empty() || !build.plan.preparedInputSnapshots.empty())
      return {{}, "bootstrap export cannot discard inherited native input snapshots"};
    try
    {
      const auto &native = build.plan;
      if (std::any_of(native.configurationInputs.begin(), native.configurationInputs.end(), [](const auto &input) { return input.expectAbsent; }) ||
          std::any_of(native.toolchainInputs.begin(), native.toolchainInputs.end(), [](const auto &input) { return input.expectAbsent; }))
        return {{}, "bootstrap export requires a prepared closure without absent configuration prerequisites"};
      std::string issue;
      if (!native::native_plan_configuration_matches(native, issue)) return {{}, issue};
      const auto source = fs::canonical(native.projectRoot);
      const auto declaredSource = fs::absolute(native.projectRoot);
      const auto output = fs::canonical(native.buildRoot);
      Plan plan; plan.format = 3; plan.host = host_identity(); plan.configuration = native.configurationIdentity;
      for (const auto &[name, identity] : native.inputSnapshot.inheritedEnvironment)
      {
        const auto value = native::detail::inherited_environment_value(name);
        if (value && detail::source_root_reference(*value, declaredSource, source))
          return {{}, "bootstrap source paths must be declared in the manifest, not inherited tool environment: " + name};
        plan.environment.push_back({name, identity});
      }
      std::map<std::string, std::string> substitutions;
      std::map<std::string, const native::NativeBuildPlan::Publication *> publications;
      std::set<fs::path> files;
      std::set<fs::path> directories;
      const auto existing_parent = [&](fs::path path) {
        for (std::size_t depth = 0; depth < 256; ++depth)
        {
          std::error_code error;
          const auto status = fs::status(path, error);
          if (!error && fs::is_directory(status)) { directories.insert(path); return; }
          if (error && error != std::errc::no_such_file_or_directory && error != std::errc::not_a_directory)
            throw std::runtime_error("cannot observe bootstrap compiler search namespace");
          const auto parent = path.parent_path();
          if (parent.empty() || parent == path) break;
          path = parent;
        }
        throw std::runtime_error("bootstrap compiler search namespace is unavailable or too deep");
      };
      const auto observe_tools = [&](const auto &observations) {
        if (!observations) return;
        if (observations->size() > maximum_entries)
          throw std::runtime_error("bootstrap compiler observation count exceeds its limit");
        for (const auto &[locator, identity] : *observations)
        {
          (void)identity; // Native validation checks the operation-scoped witness.
          const auto path = fs::absolute(locator);
          if (below(path, output))
            throw std::runtime_error("bootstrap compiler observations contain an unprepared build input");
          std::error_code error;
          const auto binding = fs::symlink_status(path, error);
          if (error && error != std::errc::no_such_file_or_directory && error != std::errc::not_a_directory)
            throw std::runtime_error("cannot observe bootstrap compiler input binding");
          // Persist a symlink's literal target through its parent's structural
          // witness, in addition to the bytes reached through that locator.
          if (!error && fs::is_symlink(binding)) existing_parent(path.parent_path());
          error.clear();
          const auto status = fs::status(path, error);
          if (!error && fs::is_regular_file(status)) files.insert(path);
          else if (!error && fs::is_directory(status)) directories.insert(path);
          else if ((!error && !fs::exists(status)) || error == std::errc::no_such_file_or_directory ||
                   error == std::errc::not_a_directory)
          {
            // An absent candidate has no bytes to hash. Its nearest existing
            // parent records insertion of the first missing path component.
            existing_parent(path.parent_path());
          }
          else throw std::runtime_error("bootstrap compiler input has an unsupported type or cannot be read");
        }
      };
      observe_tools(native.compilerObservations);
      observe_tools(native.inputSnapshot.toolFileObservations);
      const auto input_name = [&](const fs::path &path) {
        const auto absolute = fs::absolute(path);
        if (below(absolute, output)) throw std::runtime_error("bootstrap source closure contains an unprepared build input");
        if (const auto relative = detail::source_relative_locator(absolute, declaredSource, source))
        {
          if (!detail::physical_relative_locator(fs::canonical(absolute), source, 256))
            throw std::runtime_error("bootstrap source locator resolves outside its prepared closure");
          if (*relative == ".") return std::string{"@source@"};
          return std::string{"@source@/"} + escape_literal(path_to_utf8(*relative));
        }
        return escape_literal(path_to_utf8(absolute));
      };
      const auto output_name = [&](const fs::path &path) {
        const auto relative = below(path.lexically_normal(), output);
        if (!relative || *relative == ".") throw std::runtime_error("bootstrap output escapes its native build context");
        return path_to_utf8(*relative);
      };
      const auto substitute = [&](const fs::path &from, std::string to) {
        substitutions.emplace(escape_literal(path_to_utf8(from)), to);
#ifdef _WIN32
        const auto bytes = from.u8string();
        substitutions.emplace(escape_literal(std::string{bytes.begin(), bytes.end()}), std::move(to));
#endif
      };
      for (const auto &publication : native.publications)
      {
        if (!publication.temporaryAuxiliaryOutputs.empty())
          return {{}, "bootstrap export does not admit auxiliary inspection outputs"};
        if (!publications.emplace(publication.taskId, &publication).second)
          return {{}, "bootstrap task has multiple publication records"};
        substitute(publication.temporaryPath, "@build@/" + escape_literal(output_name(publication.finalPath)));
        if (!publication.temporaryDependencyFile.empty())
          substitute(publication.temporaryDependencyFile, "@build@/" + escape_literal(output_name(publication.finalDependencyFile)));
        for (const auto &additional : publication.additionalOutputs)
        {
          if (additional.symbolicTarget || additional.kind == native::NativeAssociatedArtifactKind::optional_import_library)
            return {{}, "bootstrap export requires unconditional regular associated outputs"};
          substitute(additional.temporaryPath, "@build@/" + escape_literal(output_name(additional.finalPath)));
        }
        if (publication.compileObject)
        {
          std::vector<fs::path> dependencies;
          if (!compiler_dependency_file_matches(publication.finalDependencyFile, publication.dependencyFormat,
              publication.source, publication.finalPath, dependencies, issue)) return {{}, "bootstrap dependency evidence: " + issue};
          files.insert(publication.source); files.insert(dependencies.begin(), dependencies.end());
        }
        for (const auto &input : publication.linkInputs)
          if (!below(input.stablePath.lexically_normal(), output)) files.insert(input.actualPath);
      }
      for (const auto &[path, identity] : native.inputSnapshot.files)
      { (void)identity; if (!below(path.lexically_normal(), output)) files.insert(path); }
      for (const auto &input : native.configurationInputs) if (!input.expectAbsent) files.insert(input.path);
      for (const auto &input : native.toolchainInputs) if (!input.expectAbsent) files.insert(input.path);
      for (const auto &task : native.tasks) if (!task.command.empty()) files.insert(path_from_utf8(task.command.front()));
      const auto source_substitution = [&](const fs::path &path) {
        if (const auto relative = detail::source_relative_locator(path, declaredSource, source))
          substitute(path, *relative == "." ? "@source@" : "@source@/" + escape_literal(path_to_utf8(*relative)));
      };
      for (const auto &file : files) source_substitution(file);
      for (const auto &record : native.inputSnapshot.includeNamespaces)
        for (const auto &directory : record.paths) source_substitution(directory);
      std::vector<std::pair<std::string, std::string>> orderedSubstitutions(substitutions.begin(), substitutions.end());
      std::sort(orderedSubstitutions.begin(), orderedSubstitutions.end(), [](const auto &a, const auto &b) {
        return a.first.size() != b.first.size() ? a.first.size() > b.first.size() : a.first < b.first;
      });
      const auto rewrite = [&](std::string value) {
        value = escape_literal(value);
        for (const auto &[from, to] : orderedSubstitutions) replace(value, from, to);
        replace(value, escape_literal(path_to_utf8(output)), "@build@");
        replace(value, escape_literal(path_to_utf8(source)), "@source@");
        replace(value, escape_literal(path_to_utf8(declaredSource)), "@source@");
#ifdef _WIN32
        const auto native_bytes = [](const fs::path &path) { const auto bytes = path.u8string(); return std::string{bytes.begin(), bytes.end()}; };
        replace(value, escape_literal(native_bytes(output)), "@build@");
        replace(value, escape_literal(native_bytes(source)), "@source@");
        replace(value, escape_literal(native_bytes(declaredSource)), "@source@");
#endif
        return value;
      };
      BuildScheduler scheduler({1, true, true});
      scheduler.add_tasks(native.tasks);
      if (scheduler.has_missing_dependencies()) return {{}, "bootstrap graph has missing task dependencies"};
      const auto summary = scheduler.run([&](BuildTask &task) {
        BuildTaskResult result; result.taskId = task.id; result.state = BuildTaskState::Failed;
        const auto publication = publications.find(task.id);
        if (task.generation || task.expectedExitCode != 0 || task.expectNonzeroExit || task.alternateExitCode || task.command.empty() ||
            publication == publications.end() || (task.kind != BuildTaskKind::Compile && task.kind != BuildTaskKind::Archive && task.kind != BuildTaskKind::Link))
        { issue = "bootstrap export requires ordinary native compile/archive/link tasks"; return result; }
        if (publication->second->machineOutput &&
            (publication->second->machinePlatform.operatingSystem != native::native_host_source_platform().operatingSystem ||
             publication->second->machinePlatform.architecture != native::native_host_source_platform().architecture))
        { issue = "bootstrap export cannot execute a foreign target toolchain"; return result; }
        Step step; step.id = task.id; step.dependencies = task.deps;
        step.machineOutput = publication->second->machineOutput;
        step.archiveOutput = publication->second->archiveOutput;
        step.linkImage = task.kind == BuildTaskKind::Link;
        for (const auto &artifact : native.artifacts)
          if (artifact.path == publication->second->finalPath) step.sharedImage = artifact.kind == native::TargetKind::shared_library;
        step.directory = rewrite(path_to_utf8(task.workingDirectory));
        step.inheritEnvironment = task.inheritEnvironment; step.msvcArgumentFile = task.msvcArgumentFile;
        bool macroValue = false;
        for (const auto &argument : task.command)
        {
          const bool macro = task.kind == BuildTaskKind::Compile &&
              (argument.starts_with("-D") || (task.msvcArgumentFile && argument.starts_with("/D")));
          step.arguments.push_back(macroValue || macro ? escape_literal(argument) : rewrite(argument));
          macroValue = task.kind == BuildTaskKind::Compile &&
              (argument == "-D" || (task.msvcArgumentFile && argument == "/D"));
        }
        for (const auto &[name, value] : task.environment)
        {
          if (detail::source_root_reference(value, declaredSource, source))
          { issue = "bootstrap source paths must be declared in the manifest, not closed tool environment: " + name; return result; }
          step.environment.emplace_back(name, escape_literal(value));
        }
        step.outputs.push_back(output_name(publication->second->finalPath));
        if (!publication->second->finalDependencyFile.empty()) step.outputs.push_back(output_name(publication->second->finalDependencyFile));
        if (publication->second->compileObject)
        {
          if (publication->second->finalDependencyFile.empty())
          { issue = "bootstrap compilation requires its actual dependency report"; return result; }
          step.compileEvidence = CompileEvidence{publication->second->dependencyFormat,
              input_name(publication->second->source), output_name(publication->second->finalDependencyFile)};
        }
        for (const auto &additional : publication->second->additionalOutputs) step.outputs.push_back(output_name(additional.finalPath));
        files.insert(path_from_utf8(task.command.front()));
        plan.steps.push_back(std::move(step));
        result.state = BuildTaskState::Done;
        return result;
      });
      if (!summary.success() || plan.steps.size() != native.tasks.size()) return {{}, issue.empty() ? "bootstrap graph is incomplete or cyclic" : issue};
      if (files.size() > maximum_entries) return {{}, "bootstrap input count exceeds its limit"};
      std::uintmax_t totalBytes = 0;
      std::map<std::string, std::string> inputRecords;
      for (const auto &file : files)
      {
        const auto size = fs::file_size(file);
        if (size > 256ULL * 1024 * 1024 || size > 2ULL * 1024 * 1024 * 1024 - totalBytes)
          return {{}, "bootstrap source closure exceeds its byte budget"};
        totalBytes += size;
        const auto hash = sha256_file_bounded(file, 256ULL * 1024 * 1024);
        if (!hash) return {{}, "cannot identify a complete bootstrap input"};
        const auto [previous, inserted] = inputRecords.emplace(input_name(file), *hash);
        if (!inserted && previous->second != *hash) return {{}, "bootstrap source aliases have contradictory content identities"};
      }
      for (const auto &[path, hash] : inputRecords) plan.inputs.push_back({path, hash});
      if (native.includeNamespaceDirectoryObservations)
        for (const auto &[path, identity] : *native.includeNamespaceDirectoryObservations)
        { (void)identity; if (detail::source_relative_locator(path, declaredSource, source) && !below(path.lexically_normal(), output)) directories.insert(path); }
      if (directories.size() > maximum_entries) return {{}, "bootstrap directory count exceeds its limit"};
      DirectoryBudget directoryBudget;
      std::map<std::string, std::string> directoryRecords;
      std::map<std::string, std::string> lookupRecords;
      InputFingerprintSession access;
      const auto accessContext = access.namespace_access_identity();
      if (!accessContext) return {{}, "cannot identify bootstrap lookup access context"};
      plan.lookupAccess = sha256_hex(*accessContext);
      for (const auto &directory : directories)
      {
        std::string lookup;
        const auto identity = namespace_observation::observe(directory, directoryBudget, nullptr,
            [&](const fs::path &entry) { return access.namespace_entry_identity(entry); }, &lookup);
        if (!identity) return {{}, "cannot identify a bootstrap source namespace"};
        const auto name = input_name(directory);
        const auto [previous, inserted] = directoryRecords.emplace(name, *identity);
        if (!inserted && previous->second != *identity) return {{}, "bootstrap source aliases have contradictory namespace identities"};
        const auto [oldLookup, newLookup] = lookupRecords.emplace(name, lookup);
        if (!newLookup && oldLookup->second != lookup) return {{}, "bootstrap source lookup permissions changed"};
      }
      for (const auto &[path, identity] : directoryRecords) plan.directories.push_back({path, identity});
      for (const auto &[path, identity] : lookupRecords) plan.lookupDirectories.push_back({path, identity});
      for (const auto &artifact : native.artifacts)
      {
        if (artifact.imported) continue;
        if (!artifact.aliases.empty()) return {{}, "bootstrap export requires artifacts without publication aliases"};
        plan.artifacts.push_back(output_name(artifact.path));
      }
      if (!native::native_plan_configuration_matches(native, issue)) return {{}, issue};
      issue = validate(plan);
      if (!issue.empty()) return {{}, issue};
      return {std::move(plan), {}};
    }
    catch (const std::exception &error) { return {{}, error.what()}; }
  }
}
