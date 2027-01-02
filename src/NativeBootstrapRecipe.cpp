#include <vix/engine/NativeBootstrapRecipe.hpp>
#include <vix/engine/NativeBootstrapPlan.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/ArtifactPublication.hpp>
#include "BootstrapInputVerification.hpp"
#include "BootstrapNativeInputs.hpp"
#include "BootstrapCompilerCompatibility.hpp"
#include "CompilerToolQueryDirectory.hpp"
#include "PhysicalPath.hpp"
#include "NativeLinkInputOperation.hpp"
#include "MsvcBootstrapDependencyProbe.hpp"
#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>

namespace vix::engine::bootstrap
{
  namespace
  {
    namespace fs = std::filesystem;
    [[noreturn]] void reject(std::string message) { throw std::runtime_error(std::move(message)); }
    struct Root
    {
      std::string name;
      fs::path declared, physical;
    };
    bool source_field(std::string_view field)
    {
      for (std::size_t index = 0; index < field.size(); ++index)
      {
        const auto remaining = field.substr(index);
        if (remaining.starts_with("@@")) ++index;
        else if (remaining.starts_with("@source@") || remaining.starts_with("@build@")) return true;
      }
      return false;
    }
    struct Export
    {
      std::vector<Root> roots;
      fs::path source, build;
      std::string locator(const std::string &value, bool directory) const
      {
        if (value == "@source@" || value.starts_with("@source@/")) return value;
        const auto path = path_from_utf8(expand(value, source, build));
        for (const auto &root : roots)
          if (const auto relative = detail::source_relative_locator(path, root.declared, root.physical))
          {
            if (!input_verification::inside(fs::canonical(path), root.physical) &&
                std::none_of(roots.begin(), roots.end(), [&](const auto &other) {
                  return input_verification::inside(fs::canonical(path), other.physical);
                })) reject("bootstrap input resolves outside the declared tool/SDK roots");
            if (*relative == ".")
            {
              if (!directory) reject("bootstrap file input names a tool root directory");
              return "@root:" + root.name + '@';
            }
            return "@root:" + root.name + "@/" + escape_literal(path_to_utf8(*relative));
          }
        reject("bootstrap input has no explicit tool/SDK root: " + value);
      }
      std::string field(std::string value) const
      {
        // Source/build fragments are already relocatable. A source directory
        // named 'usr', for example, is not a reference to the host /usr tree.
        if (source_field(value)) return value;
        for (const auto &root : roots)
        {
          const auto from = escape_literal(path_to_utf8(root.declared));
          const auto to = "@root:" + root.name + '@';
          std::size_t position = 0;
          while ((position = value.find(from, position)) != value.npos)
          {
            const auto end = position + from.size();
            if (end != value.size() && value[end] != '/' && value[end] != '\\') { position = end; continue; }
            value.replace(position, from.size(), to); position += to.size();
          }
        }
        return value;
      }
      Step step(const Step &original, bool compile) const
      {
        auto result = original;
        bool macroValue = false;
        for (auto &argument : result.arguments)
        {
          const bool macro = compile && (argument.starts_with("-D") || (result.msvcArgumentFile && argument.starts_with("/D")));
          const bool following = compile && (argument == "-D" || (result.msvcArgumentFile && argument == "/D"));
          if (!macro && !macroValue) argument = field(argument);
          macroValue = following;
        }
        result.arguments.front() = locator(original.arguments.front(), false);
        result.directory = field(result.directory);
        for (auto &[name, value] : result.environment) { (void)name; value = field(value); }
        return result;
      }
    };
  }

  static RecipeExportResult export_recipe(const NativeBuildResult &build,
      const std::vector<RecipeRoot> &bindings, std::string_view variant, const LaunchOptions &options,
      const std::optional<fs::path> &destination)
  {
    InterruptionScope signals(options.forwardInterrupts);
    if (!signals.valid()) return {{}, "cannot own bootstrap recipe export interruption policy"};
    input_verification::StopState stop{signals, options.stopRequested};
    try
    {
      stop.check();
      const auto exported = export_native_plan(build);
      if (!exported.plan) return {{}, exported.issue};
      const auto &plan = *exported.plan;
      std::string issue;
      if (!encode(plan, issue)) reject(issue);
      if (!build.project.packages.empty())
        reject("bootstrap recipes require a prepared package-free local source closure");
      Export operation{{}, fs::canonical(build.plan.projectRoot), fs::canonical(build.plan.buildRoot)};
      for (const auto &input : build.plan.configurationInputs)
        if (!input_verification::inside(fs::canonical(input.path), operation.source))
          reject("bootstrap recipes require source-owned configuration inputs");
      if (destination && input_verification::inside(fs::weakly_canonical(fs::absolute(*destination)), operation.source))
        reject("bootstrap recipe publication must be outside its immutable source tree");
      for (const auto &artifact : build.plan.artifacts)
        if (artifact.imported && !input_verification::inside(fs::canonical(artifact.path), operation.source))
          reject("bootstrap imported libraries must belong to the verified prepared source closure");
      if (bindings.empty() || bindings.size() > 32) reject("bootstrap recipe export requires bounded explicit tool/SDK roots");
      std::set<std::string> rootNames;
      for (const auto &binding : bindings)
      {
        const auto declared = fs::absolute(binding.directory), physical = fs::canonical(declared);
        if (!rootNames.insert(binding.name).second || !fs::is_directory(physical) || physical == physical.root_path() ||
            input_verification::inside(physical, operation.source) || input_verification::inside(operation.source, physical))
          reject("bootstrap recipe requires separate bounded tool roots with unique names");
        operation.roots.push_back({binding.name, declared, physical});
      }
      std::sort(operation.roots.begin(), operation.roots.end(), [](const Root &a, const Root &b) {
        return a.declared.native().size() != b.declared.native().size() ? a.declared.native().size() > b.declared.native().size() : a.name < b.name;
      });
      Recipe recipe;
      recipe.format = 2;
      recipe.host = plan.host; recipe.variant = variant; recipe.manifestFormat = build.project.format;
      for (const auto &root : operation.roots) recipe.roots.push_back(root.name);
      for (const auto &input : plan.inputs)
      {
        if (input.path.starts_with("@source@/")) recipe.sourceInputs.push_back(input);
      }
      for (const auto &directory : plan.directories)
      {
        if (directory.path == "@source@" || directory.path.starts_with("@source@/")) recipe.sourceDirectories.push_back(directory);
      }
      for (const auto &variable : plan.environment) recipe.inheritedEnvironment.push_back(variable.path);
      recipe.artifacts = plan.artifacts;
      std::map<std::string, const native::NativeBuildPlan::Publication *> publications;
      for (const auto &publication : build.plan.publications) publications.emplace(publication.taskId, &publication);
      std::set<std::string> queryIdentities;
      std::size_t number = 0;
      input_verification::InputObservations observations;
      input_verification::verify(plan, operation.source, operation.build, stop, observations);
      const auto compatibility = [&](const Step &prototype, const std::vector<std::string> &arguments,
                                     RecipeProbeKind kind = RecipeProbeKind::content_identity) {
        std::string identity;
        const auto append = [&](std::string_view value) {
          if (value.size() > maximum_plan_bytes - identity.size()) reject("bootstrap query identity exceeds its byte limit");
          identity += std::to_string(value.size()) + ':' + std::string{value};
          if (identity.size() > maximum_plan_bytes) reject("bootstrap query identity exceeds its byte limit");
        };
        for (const auto &argument : arguments) append(argument);
        append(prototype.directory); append(prototype.inheritEnvironment ? "inherited" : "closed");
        for (const auto &[name, value] : prototype.environment) { append(name); append(value); }
        if (!queryIdentities.insert(sha256_hex(identity)).second) return;
        stop.check();
        process::Command command;
        command.mergeStdErr = false; command.inheritEnvironment = prototype.inheritEnvironment;
        command.workingDirectory = path_from_utf8(expand(prototype.directory, operation.source, operation.build));
        for (const auto &argument : arguments) command.argv.push_back(expand(argument, operation.source, operation.build));
        for (const auto &[name, value] : prototype.environment)
          command.environment.emplace_back(name, expand(value, operation.source, operation.build));
        process::ObservationOptions observation;
        observation.retainedBytes = 1024 * 1024; observation.standardInput = std::string_view{};
        observation.ownProcessGroup = true; observation.retireDescendantsOnExit = true;
        observation.timeout = std::chrono::seconds{60}; observation.stopContext = &stop; observation.pollStop = &input_verification::StopState::poll;
        const auto ran = process::observe(command, observation);
        stop.check();
        if (!ran.started || ran.exitCode || ran.terminatingSignal || ran.interrupted || ran.timedOut ||
            !ran.evidenceComplete || !ran.captureComplete || !ran.inputComplete)
          reject("cannot observe complete bootstrap compiler compatibility evidence: " + ran.errorMessage + "\n" + ran.stderrEvidence);
        RecipeProbe probe;
        auto query = prototype; query.arguments = arguments;
        query.compileEvidence.reset();
        probe.step = operation.step(query, true); probe.step.id = "recipe-query-" + std::to_string(number++);
        probe.step.dependencies.clear(); probe.step.machineOutput = false; probe.step.archiveOutput = false;
        probe.step.linkImage = false; probe.step.sharedImage = false;
        probe.step.outputs = {"recipe-queries/" + std::to_string(number) + ".stdout"};
        probe.kind = kind;
        if (kind == RecipeProbeKind::compiler_macros)
        {
          const auto expected = compiler_compatibility::macro_identity(ran.stdoutEvidence);
          if (!expected) reject("compiler did not provide bounded bootstrap macro compatibility evidence");
          probe.expected = *expected;
          recipe.format = 3;
        }
        else probe.expected = sha256_hex(ran.stdoutEvidence);
        recipe.probes.push_back(std::move(probe));
      };
      std::set<std::string> produced;
      for (const auto &step : plan.steps)
        for (const auto &output : step.outputs) produced.insert("@build@/" + escape_literal(output));
      std::map<std::string, native::NativeToolchainIdentity> compilerContexts;
      // Engine derives this finite substitution from its actual native graph.
      // The Launcher executes explicit probes, without resolving an archive
      // graph or planning compilation of its own.
      std::map<std::string, std::vector<std::string>> msvcProbeOperands;
      const Step *msvcCompiler = nullptr;
      for (const auto &step : plan.steps)
        if (step.compileEvidence && step.msvcArgumentFile &&
            (!msvcCompiler || expand(step.arguments.front(), operation.source, operation.build) == build.plan.compiler))
          msvcCompiler = &step;
      const auto native_probe = [&](const Step &metadata, bool compile) {
        RecipeProbe probe;
        probe.kind = RecipeProbeKind::native_inputs;
        auto context = metadata;
        context.compileEvidence.reset();
        context.dependencies.clear(); context.machineOutput = false; context.archiveOutput = false;
        context.linkImage = false; context.sharedImage = false;
        context.id = "recipe-native-" + std::to_string(number++);
        context.outputs = {"recipe-queries/" + std::to_string(number) + ".native"};
        probe.step = operation.step(context, compile);
        RecipeNativeInputs request;
        const auto &driver = metadata.msvcArgumentFile && !compile && msvcCompiler ? *msvcCompiler : metadata;
        request.compiler = operation.locator(driver.arguments.front(), false); request.linking = !compile;
        request.language = expand(driver.arguments.front(), operation.source, operation.build) == build.plan.cCompiler && build.plan.cCompiler != build.plan.compiler ?
            RecipeSourceLanguage::c : RecipeSourceLanguage::cxx;
        std::string sysroot;
        for (std::size_t index = 1; index < driver.arguments.size(); ++index)
        {
          const auto &argument = driver.arguments[index];
          if (argument.starts_with("-std=") || argument.starts_with("/std:"))
            request.language = argument.find("++") != argument.npos ? RecipeSourceLanguage::cxx : RecipeSourceLanguage::c;
          if (argument.starts_with("--sysroot=")) sysroot = argument.substr(10);
          if ((argument == "--sysroot" || argument == "-isysroot") && index + 1 < driver.arguments.size()) sysroot = driver.arguments[++index];
        }
        request.sysroot = sysroot.empty() ? std::string{} : operation.locator(sysroot, true);
        std::optional<native::NativeToolchainEnvironment> environment;
        if (!metadata.inheritEnvironment)
        {
          environment.emplace();
          for (const auto &[name, value] : metadata.environment)
            environment->variables.emplace_back(name, expand(value, operation.source, operation.build));
        }
        std::string key = driver.arguments.front() + ':' + std::to_string(static_cast<unsigned>(request.language)) + ':' + sysroot;
        key += environment ? environment->identity() : ":inherited";
        auto known = compilerContexts.find(key);
        if (known == compilerContexts.end())
        {
          process::ObservationOptions metadataOptions;
          metadataOptions.ownProcessGroup = true; metadataOptions.retireDescendantsOnExit = true;
          metadataOptions.timeout = std::chrono::seconds{60}; metadataOptions.retainedBytes = 1024 * 1024;
          metadataOptions.stopContext = &stop; metadataOptions.pollStop = &input_verification::StopState::poll;
          const auto observed = native::native_toolchain_identity(
              path_from_utf8(expand(metadata.directory, operation.source, operation.build)),
              expand(driver.arguments.front(), operation.source, operation.build), &metadataOptions,
              request.language == RecipeSourceLanguage::c ? native::NativeLanguage::c : native::NativeLanguage::cxx,
              environment ? &*environment : nullptr, operation.build / "bootstrap-recipe-metadata", nullptr,
              native::NativeToolchainProbeMode::standard_library,
              sysroot.empty() ? fs::path{} : path_from_utf8(expand(sysroot, operation.source, operation.build)));
          if (!native::native_host_toolchain_compatible(observed)) reject("bootstrap export cannot establish a compatible native compiler context");
          known = compilerContexts.emplace(key, observed).first;
        }
        const auto &identity = known->second;
        request.compilerFamily = identity.compilerFamily; request.compilerTarget = identity.compilerTarget;
        request.dataLayout = sha256_hex(identity.dataLayout.identity());
        request.standardLibrary = identity.cxxStandardLibrary; request.standardLibraryAbi = identity.libstdcxxAbi;
        if (metadata.msvcArgumentFile && !compile)
        {
          if (!msvcCompiler) reject("bootstrap MSVC linkage requires a source-built compiler context");
          const auto task = std::find_if(build.plan.tasks.begin(), build.plan.tasks.end(), [&](const auto &value) { return value.id == metadata.id; });
          if (task == build.plan.tasks.end()) reject("bootstrap MSVC linkage lacks its native input request");
          std::string tuningIssue;
          const auto tuning = detail::native_link_input_task_options(*task, tuningIssue);
          if (!tuning) reject(tuningIssue);
          request.linkerSelection = probe.step.arguments.front();
          for (const auto &option : *tuning) request.toolOptions.push_back(operation.field(escape_literal(option)));
          std::size_t operands = 0;
          for (std::size_t index = 1; index < metadata.arguments.size(); ++index)
          {
            const auto &argument = metadata.arguments[index];
            if (const auto found = msvcProbeOperands.find(argument); found != msvcProbeOperands.end())
            { request.operands.insert(request.operands.end(), found->second.begin(), found->second.end()); ++operands; }
            else if (std::any_of(plan.inputs.begin(), plan.inputs.end(), [&](const auto &input) { return input.path == argument; }))
            { request.operands.push_back(operation.field(argument)); ++operands; }
          }
          if (operands != task->nativeLinkInputs->operands.size())
            reject("bootstrap MSVC runtime proof cannot map every declared native link operand");
          probe.nativeInputs = std::move(request); recipe.probes.push_back(std::move(probe)); return;
        }
        for (std::size_t index = 1; index < metadata.arguments.size(); ++index)
        {
          const auto &argument = metadata.arguments[index];
          if (argument == "-flto" || argument.starts_with("-flto=")) request.interprocedural = true;
          else if (argument == "-fno-lto") request.interprocedural = false;
          if (argument.starts_with("-fuse-ld=")) request.linkerSelection = operation.field(argument.substr(9));
          if (!compile && (produced.contains(argument) || std::any_of(plan.inputs.begin(), plan.inputs.end(), [&](const auto &input) {
                return input.path == argument;
              })))
          { request.operands.push_back(operation.field(argument)); continue; }
          if (argument == "-o") { ++index; continue; }
          if (!compile) request.toolOptions.push_back(operation.field(argument));
        }
        probe.nativeInputs = std::move(request);
        recipe.probes.push_back(std::move(probe));
      };
      for (const auto &step : plan.steps)
      {
        stop.check();
        const auto publication = publications.find(step.id);
        if (publication == publications.end()) reject("bootstrap recipe task lacks its native publication role");
        const bool compile = publication->second->compileObject;
        recipe.steps.push_back(operation.step(step, compile));
        if (step.msvcArgumentFile && step.archiveOutput)
        {
          auto &members = msvcProbeOperands["@build@/" + escape_literal(step.outputs.front())];
          for (const auto &argument : step.arguments)
            if (const auto found = msvcProbeOperands.find(argument); found != msvcProbeOperands.end())
              members.insert(members.end(), found->second.begin(), found->second.end());
          if (members.empty()) reject("bootstrap MSVC archive has no explicit source-built probe operands");
        }
        if (!compile && !step.linkImage) continue;
        if (!step.msvcArgumentFile && publication->second->dependencyFormat != CompilerDependencyFormat::make)
          reject("native bootstrap recipes require an explicitly supported compiler dependency dialect");
        auto metadata = step;
        const auto locale = std::find_if(metadata.environment.begin(), metadata.environment.end(), [](const auto &entry) { return entry.first == "LC_ALL"; });
        if (locale == metadata.environment.end()) metadata.environment.emplace_back("LC_ALL", "C");
        else locale->second = "C";
        // Match Engine's compiler-evidence locale without changing the actual
        // compilation environment retained in recipe.steps.
        native_probe(metadata, compile);
        if (!compile) continue;
        if (step.msvcArgumentFile)
        {
          const auto id = "recipe-msvc-compile-" + std::to_string(number++);
          const auto object = "recipe-queries/" + std::to_string(number) + ".obj";
          const auto report = "recipe-queries/" + std::to_string(number) + ".json";
          std::string probeIssue;
          auto probe = msvc::dependency_probe(operation.step(metadata, true), id, object, report, probeIssue);
          if (!probe) reject(probeIssue);
          msvcProbeOperands.emplace("@build@/" + escape_literal(step.outputs.front()), std::vector<std::string>{"@build@/" + object});
          recipe.probes.push_back(std::move(*probe)); continue;
        }
        compatibility(metadata, {step.arguments.front(), "-dumpmachine"});
        RecipeProbe probe;
        probe.kind = RecipeProbeKind::make_dependencies;
        probe.step = operation.step(metadata, true); probe.step.id = "recipe-preprocess-" + std::to_string(number++);
        probe.step.compileEvidence.reset();
        probe.step.dependencies.clear(); probe.step.machineOutput = false;
        probe.step.archiveOutput = false; probe.step.linkImage = false; probe.step.sharedImage = false;
        const auto output = "recipe-queries/" + std::to_string(number) + ".ii";
        const auto report = "recipe-queries/" + std::to_string(number) + ".d";
        probe.step.outputs = {output, report}; probe.expected = report;
        const auto sourceLocator = detail::source_relative_locator(publication->second->source,
            fs::absolute(build.plan.projectRoot), operation.source);
        if (!sourceLocator) reject("bootstrap compiler source does not belong to its prepared closure");
        probe.source = "@source@/" + escape_literal(path_to_utf8(*sourceLocator));
        probe.dependencyTarget = step.outputs.front();
        std::vector<std::string> macros{step.arguments.front()};
        std::string language;
        unsigned phases = 0, dependencyFiles = 0, targets = 0, outputs = 0;
        for (std::size_t index = 1; index < step.arguments.size(); ++index)
        {
          const auto &argument = step.arguments[index];
          if (argument.starts_with("-std=")) language = argument.find("++") != argument.npos ? "c++" : "c";
          if (argument == "-c") { probe.step.arguments[index] = "-E"; ++phases; continue; }
          if (argument == "-MD" || argument == "-MMD" || argument == "-MP") continue;
          if (argument == "-MF" || argument == "-MQ" || argument == "-MT" || argument == "-o")
          {
            if (index + 1 == step.arguments.size()) reject("native bootstrap compiler output option is incomplete");
            if (argument == "-MF") { probe.step.arguments[index + 1] = "@build@/" + report; ++dependencyFiles; }
            else if (argument == "-o") { probe.step.arguments[index + 1] = "@build@/" + output; ++outputs; }
            else { probe.step.arguments[index] = "-MQ"; probe.step.arguments[index + 1] = "@build@/" + escape_literal(probe.dependencyTarget); ++targets; }
            ++index; continue;
          }
          if (argument != probe.source) macros.push_back(argument);
        }
        if (phases != 1 || dependencyFiles != 1 || outputs != 1 || targets != 1 || language.empty())
          reject("native bootstrap compiler invocation cannot supply an unambiguous preprocessing probe");
        probe.step.arguments.push_back("-v");
        // Native commands already request system dependency evidence with -MD.
        // Preserve their complete option order, replacing only declared output
        // roles and the compilation phase; no shell or new compile policy.
        for (auto &argument : probe.step.arguments) if (argument == "-MMD") argument = "-MD";
        macros.insert(macros.end(), {"-dM", "-E", "-x", language, "-"});
        compatibility(metadata, macros, RecipeProbeKind::compiler_macros);
        recipe.probes.push_back(std::move(probe));
      }
      // Preparation-time header, runtime and lookup filenames describe that
      // machine, not every compatible local SDK layout. Declare the actual
      // tool entrypoints needed to start observation. The typed native-input
      // and dependency probes discover, corroborate and retain the selected
      // machine's complete observed closure before publishing its local plan.
      std::set<std::string> executables;
      const auto retain_executable = [&](const std::string &locator) {
        if (!locator.starts_with("@source@/")) executables.insert(locator);
      };
      for (const auto &step : recipe.steps) retain_executable(step.arguments.front());
      for (const auto &probe : recipe.probes)
      {
        retain_executable(probe.step.arguments.front());
        if (probe.nativeInputs) retain_executable(probe.nativeInputs->compiler);
      }
      recipe.localInputs.assign(executables.begin(), executables.end());
      input_verification::verify(plan, operation.source, operation.build, stop, observations);
      if (!native::native_plan_configuration_matches(build.plan, issue)) reject(issue);
      const auto encoded = encode_recipe(recipe, issue);
      if (!encoded) reject(issue);
      fs::path output;
      if (destination)
      {
        native::detail::CompilerToolQueryDirectory temporary;
        if (temporary.path.empty() || input_verification::inside(temporary.path, operation.source))
          reject("cannot own bootstrap publication staging outside its immutable sources");
        const auto staged = temporary.path / "bootstrap.recipe";
        std::ofstream stream(staged, std::ios::binary); stream << *encoded; stream.close();
        if (!stream) reject("cannot stage complete bootstrap recipe");
        stop.check();
        const auto published = publish_standalone_artifact(staged, operation.source / "vix.toml",
            fs::absolute(*destination), nullptr, StandaloneArtifactMode::data);
        if (!published.succeeded) reject(published.diagnostic);
        output = published.output;
      }
      return {std::move(recipe), {}, false, std::move(output)};
    }
    catch (const std::exception &error)
    {
      const bool interrupted = stop.stopped();
      return {{}, interrupted ? "bootstrap recipe export interrupted" : error.what(), interrupted};
    }
  }

  RecipeExportResult export_native_recipe(const NativeBuildResult &build,
      const std::vector<RecipeRoot> &roots, std::string_view variant, const LaunchOptions &options)
  { return export_recipe(build, roots, variant, options, std::nullopt); }

  RecipeExportResult publish_native_recipe(const NativeBuildResult &build,
      const std::vector<RecipeRoot> &roots, std::string_view variant, const fs::path &destination,
      const LaunchOptions &options)
  { return export_recipe(build, roots, variant, options, destination); }
}
