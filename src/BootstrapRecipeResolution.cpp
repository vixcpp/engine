#include <vix/engine/BootstrapRecipe.hpp>
#include <vix/engine/detail/NativeObservationIdentity.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/DependencyFile.hpp>
#include <vix/engine/ExecutableLookup.hpp>
#include <vix/engine/Process.hpp>
#include "BootstrapDirectoryNamespace.hpp"
#include "BootstrapInputVerification.hpp"
#include "BootstrapNativeInputs.hpp"
#include "BootstrapCompilerCompatibility.hpp"
#include "NativePathBindings.hpp"
#include "CompilerIncludeSearch.hpp"
#include "MsvcArgumentFile.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>

namespace vix::engine::bootstrap
{
  namespace
  {
    namespace fs = std::filesystem;
    using input_verification::inside;
    using input_verification::StopState;
    using input_verification::InputObservations;
    using input_verification::maximumFileBytes;
    using input_verification::verify;
    [[noreturn]] void reject(std::string message) { throw std::runtime_error(std::move(message)); }

    struct Resolution
    {
      const StopState &stop;
      fs::path source, operation;
      std::map<std::string, fs::path> roots;
      Plan plan;
      InputObservations observations;
      std::map<fs::path, std::string> sourceFiles;
      std::map<fs::path, std::string> sourceNamespaces;
      std::map<std::string, std::string> files, directories;
      std::map<std::string, std::string> dependencyEvidence;
      std::set<fs::path> walked;
      std::set<fs::path> probeObjects;
      std::map<fs::path, std::string> nativeWitnesses;
      InputFingerprintSession access;
      std::size_t nativeWitnessBytes{0};
      explicit Resolution(const StopState &requestedStop, fs::path sourceRoot)
        : stop(requestedStop), source(std::move(sourceRoot)) {}
      void check_native()
      {
        InputFingerprintSession current;
        for (const auto &[path, expected] : nativeWitnesses)
        {
          stop.check();
          if (current.file_observation_identity(path, !vix::engine::detail::is_native_file_binding_identity(expected)) != std::optional{expected})
            reject("bootstrap tool/runtime observation changed: " + path_to_utf8(path));
        }
      }
      void lookup_identity(const std::string &locator, const fs::path &path,
          std::vector<namespace_observation::Child> *children = nullptr)
      {
        observations.check(path);
        std::string lookup;
        const auto hash = namespace_observation::observe(path, namespaceBudget, children,
            [&](const fs::path &entry) { return access.namespace_entry_identity(entry); }, &lookup,
            [&](const fs::path &entry) { stop.check(); observations.check(entry); });
        observations.check(path);
        if (!hash || *hash != directories.at(locator)) reject("bootstrap lookup namespace changed during resolution");
        plan.lookupDirectories.push_back({locator, std::move(lookup)});
      }
      DirectoryBudget namespaceBudget;
      std::size_t pathBytes{0};
      std::uintmax_t inputBytes{0};

      std::string bind(std::string_view text) const
      {
        std::string result;
        for (std::size_t offset = 0; offset < text.size();)
        {
          if (text.substr(offset).starts_with("@@")) { result += "@@"; offset += 2; }
          else if (text.substr(offset).starts_with("@root:"))
          {
            const auto end = text.find('@', offset + 6);
            if (end == text.npos) reject("invalid bootstrap root fragment");
            const auto root = roots.find(std::string{text.substr(offset + 6, end - offset - 6)});
            if (root == roots.end()) reject("bootstrap root has no local binding");
            result += escape_literal(path_to_utf8(root->second)); offset = end + 1;
          }
          else result.push_back(text[offset++]);
          if (result.size() > maximum_text_bytes) reject("resolved bootstrap field exceeds its byte limit");
        }
        return result;
      }
      fs::path physical(std::string_view locator) const
      { return fs::weakly_canonical(path_from_utf8(expand(bind(locator), source, operation))); }
      bool authorized(const fs::path &path) const
      {
        if (inside(path, source)) return true;
        return std::any_of(roots.begin(), roots.end(), [&](const auto &root) { return inside(path, root.second); });
      }
      void authorize(const fs::path &path) const
      {
        if (!authorized(fs::weakly_canonical(path))) reject("bootstrap local input escapes its authorized roots: " + path_to_utf8(path));
      }
      void charge(std::string_view value)
      {
        if (value.size() > maximum_text_bytes || value.size() > maximum_plan_bytes / 2 - pathBytes)
          reject("bootstrap local closure exceeds its path byte limit");
        pathBytes += value.size();
      }
      void binding_namespace(const fs::path &path, bool authorizedAliasChain = false)
      {
        const auto canonical = fs::canonical(path);
        if (authorized(canonical)) { directory(path, false); return; }
        if (!authorizedAliasChain && !inside(source, canonical) && std::none_of(roots.begin(), roots.end(), [&](const auto &root) {
              return inside(root.second, canonical);
            })) reject("bootstrap native namespace is outside its authorized roots: " + path_to_utf8(path));
        // A finite alias/negative-lookup parent witness authorizes no content
        // reads and no traversal of the parent's descendants. An intermediate
        // alias may have a different parent (e.g. /etc/alternatives); this
        // exception is reached only while following an authorized file's
        // actual alias chain, never an arbitrary compiler-reported namespace.
        directory(path, false, 0, true);
      }
      void file_bindings(const fs::path &path)
      {
        // Even an ordinary executable's access/mode can affect execution.
        // Retain its local lookup namespace without relying on producer hints.
        binding_namespace(path.parent_path());
        std::string issue;
        std::size_t visits = 0;
        if (!native::detail::observe_native_path_bindings(path,
            [&](const fs::path &binding, bool) {
              std::error_code error;
              const auto status = fs::status(binding, error);
              if (error) return false;
              binding_namespace(fs::is_directory(status) ? binding : binding.parent_path(), true);
              return true;
            }, [&] { stop.check(); return ++visits <= 65536; }, issue))
          reject(issue.empty() ? "cannot retain bootstrap input path bindings" : issue);
      }
      void file(const std::string &locator, bool discovered)
      {
        stop.check();
        const auto path = path_from_utf8(expand(locator, source, operation));
        observations.check(path);
        authorize(path);
        const auto canonical = fs::canonical(path);
        file_bindings(path);
        observations.check(path);
        if (fs::canonical(path) != canonical) reject("bootstrap input binding changed during authorization");
        if (discovered && inside(canonical, source))
        {
          if (!sourceFiles.contains(canonical)) reject("compiler reported a source outside the verified recipe closure: " + path_to_utf8(path));
          return;
        }
        if (files.contains(locator)) return;
        if (files.size() >= maximum_entries) reject("bootstrap local closure exceeds its input count limit");
        observations.check(path);
        const auto size = fs::file_size(path);
        if (!fs::is_regular_file(path) || size > maximumFileBytes || size > input_verification::maximumInputBytes - inputBytes)
          reject("bootstrap local input exceeds its byte limit or is not a regular file");
        inputBytes += size;
        const auto hash = sha256_file_bounded(path, maximumFileBytes);
        observations.check(path);
        if (!hash) reject("cannot identify bootstrap local input");
        charge(locator); files.emplace(locator, *hash); plan.inputs.push_back({locator, *hash});
      }
      void directory(const fs::path &path, bool recurse, unsigned depth = 0, bool negativeLookupParent = false)
      {
        stop.check();
        if (!negativeLookupParent) authorize(path);
        else if (recurse) reject("negative bootstrap lookup cannot authorize a recursive namespace walk");
        if (depth > 256) reject("bootstrap lookup namespace exceeds its depth limit");
        const auto canonical = fs::canonical(path);
        const auto knownSource = sourceNamespaces.find(canonical);
        if (inside(canonical, source) && knownSource == sourceNamespaces.end())
          reject("compiler searched a source namespace outside the verified recipe closure");
        const auto locator = knownSource != sourceNamespaces.end() ? knownSource->second : escape_literal(path_to_utf8(path));
        std::vector<namespace_observation::Child> children;
        if (!directories.contains(locator))
        {
          if (directories.size() >= maximum_entries) reject("bootstrap local closure exceeds its namespace limit");
          observations.check(path);
          std::string lookup;
          const auto hash = namespace_observation::observe(path, namespaceBudget, recurse ? &children : nullptr,
              [&](const fs::path &entry) { return access.namespace_entry_identity(entry); }, &lookup,
              [&](const fs::path &entry) { stop.check(); observations.check(entry); });
          observations.check(path);
          if (!hash) reject("cannot identify bounded bootstrap lookup namespace");
          charge(locator); directories.emplace(locator, *hash); plan.directories.push_back({locator, *hash});
          plan.lookupDirectories.push_back({locator, std::move(lookup)});
        }
        else if (recurse && !walked.contains(canonical))
        {
          // Source namespaces are preparation-time expectations, never replaced
          // by observations of the machine performing the resolution.
          const auto hash = namespace_observation::observe(path, namespaceBudget, &children);
          if (!hash || *hash != directories.at(locator)) reject("bootstrap lookup namespace changed during resolution");
        }
        if (!recurse || !walked.insert(canonical).second) return;
        for (const auto &child : children)
        {
          stop.check();
          const auto candidate = path / child.name;
          std::error_code error;
          const auto status = fs::status(candidate, error);
          if (error == std::errc::no_such_file_or_directory) continue;
          if (error) reject("cannot observe bootstrap lookup child");
          if (fs::is_directory(status)) directory(candidate, true, depth + 1);
        }
      }
      void lookup(fs::path path, bool ignored)
      {
        path = normalize_dependency_path(fs::absolute(path));
        std::error_code error;
        bool missing = false;
        unsigned depth = 0;
        while (!fs::exists(path, error))
        {
          if (++depth > 256) reject("bootstrap missing lookup candidate exceeds its depth limit");
          missing = true;
          if (error && error != std::errc::no_such_file_or_directory) reject("cannot inspect bootstrap missing lookup candidate");
          const auto parent = path.parent_path();
          if (parent == path || parent.empty()) reject("bootstrap lookup candidate has no authorized ancestor");
          path = parent; error.clear();
        }
        // Some driver defaults, such as Clang's absent /include, live outside
        // the selected tool roots. Only an explicitly ignored, still-absent
        // candidate permits its nearest parent's bounded name/type witness.
        // This grants no file-content access and never walks that parent tree.
        if (ignored && !missing) reject("compiler reported an ignored include directory that is now present");
        directory(path, !missing, 0, ignored && missing);
      }
      Step step(const Step &original) const
      {
        auto result = original;
        for (auto &argument : result.arguments) argument = bind(argument);
        result.directory = bind(result.directory);
        for (auto &[name, value] : result.environment) { (void)name; value = bind(value); }
        if (result.compileEvidence) result.compileEvidence->source = bind(result.compileEvidence->source);
        return result;
      }
      void dependencies(const RecipeProbe &probe, const process::Observation &ran, bool initial)
      {
        const auto reportPath = operation / path_from_utf8(probe.expected);
        const auto reportSize = fs::file_size(reportPath);
        if (reportSize > maximum_plan_bytes) reject("bootstrap compiler dependency report exceeds its byte limit");
        std::ifstream stream(reportPath, std::ios::binary);
        std::string text(static_cast<std::size_t>(reportSize), '\0');
        if (!stream.read(text.data(), static_cast<std::streamsize>(text.size())) ||
            stream.peek() != std::char_traits<char>::eof() || stream.bad())
          reject("bootstrap compiler dependency report changed during its bounded read");
        const bool msvc = probe.kind == RecipeProbeKind::msvc_dependencies;
        std::string issue;
        const auto format = msvc ? CompilerDependencyFormat::msvc_source_dependencies : CompilerDependencyFormat::make;
        const auto object = operation / path_from_utf8(probe.dependencyTarget);
        const auto parsed = parse_compiler_dependency_file_text(text, format, object, issue, reportPath);
        std::vector<fs::path> reported;
        if (!parsed || !parsed_compiler_dependency_file_matches(*parsed, format, physical(probe.source),
            object, reported, issue) || reported.size() > maximum_entries)
          reject("bootstrap compiler dependency evidence does not match its declared source and output");
        const auto search = msvc ? std::optional{native::detail::CompilerIncludeSearch{}} :
            native::detail::compiler_include_search(ran.stderrEvidence);
        if (!search) reject("bootstrap compiler did not provide complete include-search evidence");
        const auto working = physical(probe.step.directory);
        std::string evidence;
        const auto append = [&](std::string_view kind, const fs::path &path) {
          const auto value = path_to_utf8(path);
          evidence += std::string{kind} + std::to_string(value.size()) + ":" + value;
        };
        for (const auto &path : reported) append("dependency:", fs::weakly_canonical(path.is_absolute() ? path : working / path));
        for (const auto &path : search->directories) append("search:", path);
        for (const auto &path : search->ignoredDirectories) append("missing:", path);
        const auto evidenceHash = sha256_hex(evidence);
        const auto [previous, inserted] = dependencyEvidence.emplace(probe.step.id, evidenceHash);
        if ((!initial && inserted) || (!inserted && previous->second != evidenceHash))
          reject("bootstrap compiler dependency evidence changed between observations");
        for (const auto &path : reported)
        {
          const auto full = path.is_absolute() ? path : working / path;
          const auto locator = escape_literal(path_to_utf8(normalize_dependency_path(fs::absolute(full))));
          if (!initial && !inside(fs::canonical(full), source) && !files.contains(locator))
            reject("bootstrap compiler dependency closure changed between observations");
          file(locator, true);
        }
        if (initial)
        {
          for (const auto &path : search->directories) lookup(path.is_absolute() ? path : working / path, false);
          for (const auto &path : search->ignoredDirectories) lookup(path.is_absolute() ? path : working / path, true);
        }
      }
      void native_inputs_query(const RecipeProbe &probe, const process::Command &command,
          const process::ObservationOptions &options, bool initial)
      {
        auto context = *probe.nativeInputs;
        context.compiler = expand(bind(context.compiler), source, operation);
        if (!context.sysroot.empty()) context.sysroot = expand(bind(context.sysroot), source, operation);
        context.linkerSelection = expand(bind(context.linkerSelection), source, operation);
        for (auto &argument : context.toolOptions) argument = expand(bind(argument), source, operation);
        for (auto &operand : context.operands) operand = expand(bind(operand), source, operation);
        std::optional<native::NativeToolchainEnvironment> environment;
        if (!command.inheritEnvironment) environment = native::NativeToolchainEnvironment{command.environment};
        check_native();
        const auto observed = native_inputs::observe(context, command.argv, command.workingDirectory,
            operation / "native-tool-metadata", environment ? &*environment : nullptr, options);
        stop.check();
        if (!observed.issue.empty()) reject(observed.issue);
        check_native();
        std::string evidence;
        const auto transient = [&](const fs::path &path) {
          if (!inside(path, operation)) return false;
          if (probeObjects.contains(path) || (fs::is_directory(path) &&
              std::any_of(probeObjects.begin(), probeObjects.end(), [&](const auto &object) { return inside(object, path); }))) return true;
          reject("bootstrap native input unexpectedly refers to private query state: " + path_to_utf8(path));
        };
        for (const auto &[path, expected] : observed.witnesses)
        {
          // MSVC runtime observation consumes COFF objects produced by the
          // declared compatibility probes. Their lifetime belongs to this
          // query operation, not to the subsequent build's input closure.
          if (transient(path)) continue;
          const auto bytes = path_to_utf8(path).size() + expected.size();
          if (!nativeWitnesses.contains(path))
          {
            if (bytes > 64 * 1024 * 1024 - nativeWitnessBytes) reject("bootstrap native witness byte budget exceeded");
            nativeWitnessBytes += bytes;
          }
          const auto [previous, inserted] = nativeWitnesses.emplace(path, expected);
          if ((!initial && inserted) || (!inserted && previous->second != expected))
            reject("bootstrap native tool/runtime closure changed between observations");
          if (nativeWitnesses.size() > maximum_fields) reject("bootstrap native witness count exceeds its limit");
          std::error_code error;
          const auto status = fs::status(path, error);
          if (error && error != std::errc::no_such_file_or_directory && error != std::errc::not_a_directory)
            reject("cannot inspect bootstrap native tool/runtime witness");
          if (!error && fs::is_regular_file(status)) file(escape_literal(path_to_utf8(path)), true);
          else if (!error && fs::is_directory(status) && !authorized(fs::canonical(path)))
          {
            // Tool aliases retain their enclosing lookup bindings (for
            // example / for /lib -> usr/lib). This permits only the bounded
            // parent name/type/permission witness, never a root-tree walk.
            binding_namespace(path);
          }
          else if (!error && fs::is_directory(status)) directory(path, false);
          else lookup(path, error || !fs::exists(status));
          evidence += path_to_utf8(path) + '\n' + expected + '\n';
          if (evidence.size() > maximum_plan_bytes) reject("bootstrap native evidence exceeds its byte limit");
        }
        for (const auto &input : observed.files)
        {
          if (transient(input.path)) continue;
          if (input.expectAbsent) lookup(input.path, true);
          else
          {
            const auto locator = escape_literal(path_to_utf8(input.path));
            file(locator, true);
            const auto hash = sha256_file_bounded(input.path, maximumFileBytes);
            if (!hash || *hash != input.sha256) reject("bootstrap native input changed after its tool query");
          }
        }
        check_native();
        const auto output = operation / path_from_utf8(probe.step.outputs.front());
        std::ofstream stream(output, std::ios::binary); stream << evidence; stream.close();
        if (!stream) reject("cannot retain bootstrap native input evidence");
      }
      void query(const RecipeProbe &probe, bool initial)
      {
        stop.check();
        const auto resolved = step(probe.step);
        process::Command command;
        command.mergeStdErr = false;
        command.inheritEnvironment = resolved.inheritEnvironment;
        for (const auto &argument : resolved.arguments) command.argv.push_back(expand(argument, source, operation));
        command.workingDirectory = path_from_utf8(expand(resolved.directory, source, operation));
        if (!inside(fs::canonical(command.workingDirectory), source)) reject("bootstrap query working directory escapes its source root");
        for (const auto &[name, value] : resolved.environment)
          command.environment.emplace_back(name, expand(value, source, operation));
        for (const auto &output : resolved.outputs)
        {
          const auto path = operation / path_from_utf8(output);
          if (fs::exists(path)) fs::remove(path);
          fs::create_directories(path.parent_path());
        }
        detail::MsvcArgumentFile transport(command, resolved.msvcArgumentFile);
        if (!transport.issue().empty()) reject(transport.issue());
        process::ObservationOptions options;
        options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
        options.standardInput = probe.standardInput; options.retainedBytes = 1024 * 1024;
        options.timeout = std::chrono::seconds{60}; options.stopContext = const_cast<StopState *>(&stop); options.pollStop = &StopState::poll;
        if (probe.kind == RecipeProbeKind::native_inputs)
        { native_inputs_query(probe, command, options, initial); return; }
        const auto ran = process::observe(command, options);
        stop.check();
        if (ran.interrupted) reject("bootstrap query interrupted");
        if (!transport.validate()) reject("bootstrap query argument transport changed");
        if (!ran.started || ran.exitCode || ran.terminatingSignal || ran.timedOut || !ran.captureComplete || !ran.evidenceComplete || !ran.inputComplete)
          reject("bootstrap compatibility query failed: " + probe.step.id + ": " + ran.errorMessage + "\n" + ran.stderrEvidence);
        if (probe.kind == RecipeProbeKind::content_identity)
        {
          if (sha256_hex(ran.stdoutEvidence) != probe.expected)
            reject("local toolchain does not match bootstrap recipe compatibility evidence: " + probe.step.id);
        }
        else if (probe.kind == RecipeProbeKind::compiler_macros)
        {
          const auto identity = compiler_compatibility::macro_identity(ran.stdoutEvidence);
          if (!identity || *identity != probe.expected)
            reject("local compiler macros do not match bootstrap recipe compatibility evidence: " + probe.step.id);
        }
        else if (probe.kind == RecipeProbeKind::executable_location)
        {
          auto evidence = ran.stdoutEvidence;
          while (!evidence.empty() && (evidence.back() == '\n' || evidence.back() == '\r')) evidence.pop_back();
          if (evidence.empty() || evidence.find_first_of("\n\r") != std::string::npos) reject("invalid bootstrap executable-location evidence");
          ExecutableSearchEnvironment environment;
          if (command.inheritEnvironment)
          { environment.path = native::detail::inherited_environment_value("PATH"); environment.pathExtensions = native::detail::inherited_environment_value("PATHEXT"); }
          for (const auto &[name, value] : command.environment)
          {
            if (name == "PATH") environment.path = value;
            if (name == "PATHEXT") environment.pathExtensions = value;
          }
          const auto executable = resolve_executable_on_path(path_from_utf8(evidence), command.workingDirectory, environment);
          if (!executable || fs::canonical(*executable) != physical(probe.expected))
            reject("local toolchain selected a different bootstrap executable");
        }
        else dependencies(probe, ran, initial);
        if (probe.kind != RecipeProbeKind::make_dependencies && probe.kind != RecipeProbeKind::msvc_dependencies)
        {
          if (resolved.outputs.size() != 1) reject("bootstrap text query requires one declared evidence output");
          std::ofstream stream(operation / path_from_utf8(resolved.outputs.front()), std::ios::binary);
          stream << ran.stdoutEvidence; stream.close();
          if (!stream) reject("cannot retain bootstrap compatibility evidence");
        }
        for (const auto &output : resolved.outputs)
        {
          const auto path = operation / path_from_utf8(output);
          if (fs::symlink_status(path).type() != fs::file_type::regular || !inside(fs::canonical(path), operation) ||
              fs::file_size(path) > maximumFileBytes) reject("bootstrap query did not produce complete regular outputs");
        }
      }
    };
  }

  RecipeResolution resolve_recipe(const Recipe &recipe, const fs::path &sourceRoot, const fs::path &stateRoot,
      const std::vector<RecipeRoot> &bindings, const LaunchOptions &options)
  {
    RecipeResolution result;
    if (const auto issue = validate_recipe_document(recipe); !issue.empty()) { result.issue = issue; return result; }
    if (recipe.host != host_identity()) { result.issue = "bootstrap recipe requires a different host"; return result; }
    InterruptionScope signals(options.forwardInterrupts);
    if (!signals.valid()) { result.issue = "cannot own bootstrap recipe interruption policy"; return result; }
    const StopState stop{signals, options.stopRequested};
    try
    {
      stop.check();
      const auto source = fs::canonical(sourceRoot);
      if (!fs::is_directory(source)) reject("bootstrap recipe source root is not a directory");
      Resolution state{stop, source};
      if (bindings.size() != recipe.roots.size()) reject("bootstrap recipe root bindings do not match its declared roots");
      for (const auto &binding : bindings)
      {
        if (std::find(recipe.roots.begin(), recipe.roots.end(), binding.name) == recipe.roots.end()) reject("undeclared bootstrap root binding");
        const auto root = fs::canonical(binding.directory);
        if (!fs::is_directory(root) || root == root.root_path() || inside(root, source) || inside(source, root))
          reject("bootstrap tool root must be a separate bounded directory");
        if (!state.roots.emplace(binding.name, root).second) reject("duplicate bootstrap root binding");
      }
      const auto requestedState = fs::weakly_canonical(fs::absolute(stateRoot));
      if (inside(requestedState, source) || inside(source, requestedState) || state.authorized(requestedState))
        reject("bootstrap recipe state must be separate from its source and tool roots");
      for (const auto &[name, root] : state.roots)
      { (void)name; if (inside(root, requestedState)) reject("bootstrap state contains a tool root"); }
      fs::create_directories(requestedState);
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = requestedState / ("resolve-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { state.operation = candidate; result.operation = candidate; break; }
      }
      if (state.operation.empty()) reject("cannot create private bootstrap recipe operation");
      fs::permissions(state.operation, fs::perms::owner_all, fs::perm_options::replace);
      state.plan.host = recipe.host; state.plan.format = recipe.format >= 2 ? 3u : 2u;
      const auto access = state.access.namespace_access_identity();
      if (!access) reject("cannot observe bootstrap lookup access context");
      state.plan.lookupAccess = sha256_hex(*access);
      std::string issue;
      const auto document = encode_recipe(recipe, issue);
      if (!document) reject(issue);
      state.plan.configuration = sha256_hex(*document);
      for (const auto &input : recipe.sourceInputs)
      {
        state.charge(input.path); state.plan.inputs.push_back(input); state.files.emplace(input.path, input.sha256);
        const auto path = state.physical(input.path);
        if (!inside(path, source)) reject("bootstrap recipe source input escapes its root");
        const auto [previous, inserted] = state.sourceFiles.emplace(path, input.sha256);
        if (!inserted && previous->second != input.sha256) reject("bootstrap source aliases have contradictory identities");
      }
      for (const auto &directory : recipe.sourceDirectories)
      {
        state.charge(directory.path); state.plan.directories.push_back(directory); state.directories.emplace(directory.path, directory.sha256);
        const auto path = state.physical(directory.path);
        if (!inside(path, source)) reject("bootstrap source namespace escapes its root");
        state.sourceNamespaces.emplace(path, directory.path);
        state.lookup_identity(directory.path, path);
      }
      for (const auto &input : recipe.localInputs) state.file(state.bind(input), false);
      for (const auto &directory : recipe.localDirectories)
        state.directory(path_from_utf8(expand(state.bind(directory), source, state.operation)), false);
      for (const auto &name : recipe.inheritedEnvironment)
        state.plan.environment.push_back({name, native::detail::inherited_environment_identity(name)});
      for (const auto &step : recipe.steps) state.plan.steps.push_back(state.step(step));
      state.plan.artifacts = recipe.artifacts;
      // Admission includes every probe and final step before the first tool is
      // executed, including output geometry, order and declared executables.
      Plan admission = state.plan;
      std::vector<Step> ordered;
      for (const auto &probe : recipe.probes) ordered.push_back(state.step(probe.step));
      ordered.insert(ordered.end(), admission.steps.begin(), admission.steps.end()); admission.steps = std::move(ordered);
      if (!encode(admission, issue)) reject(issue);
      for (const auto &probe : recipe.probes)
        if (probe.kind == RecipeProbeKind::msvc_dependencies)
          state.probeObjects.insert(state.operation / path_from_utf8(probe.dependencyTarget));
      for (const auto &step : admission.steps)
        for (const auto &output : step.outputs)
        {
          auto first = path_to_utf8(*path_from_utf8(output).begin());
          std::transform(first.begin(), first.end(), first.begin(), [](char c) {
            return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
          });
          if (first == "bootstrap.plan" || first == ".bootstrap-plan.tmp")
            reject("bootstrap query or build output collides with local plan publication");
        }
      state.check_native();
      verify(state.plan, source, state.operation, stop, state.observations);
      for (const auto &probe : recipe.probes) state.query(probe, true);
      state.check_native();
      verify(state.plan, source, state.operation, stop, state.observations);
      for (const auto &probe : recipe.probes) state.query(probe, false);
      state.check_native();
      verify(state.plan, source, state.operation, stop, state.observations);
      stop.check();
      const auto encoded = encode(state.plan, issue);
      if (!encoded) reject(issue);
      const auto temporary = state.operation / ".bootstrap-plan.tmp";
      if (fs::exists(fs::symlink_status(temporary))) reject("bootstrap query contaminated local plan publication");
      std::ofstream stream(temporary, std::ios::binary); stream << *encoded; stream.close();
      if (!stream) reject("cannot write complete local bootstrap plan");
      stop.check();
      const auto published = state.operation / "bootstrap.plan";
      if (fs::exists(fs::symlink_status(published))) reject("bootstrap query contaminated local plan publication");
      fs::rename(temporary, published);
      result.planFile = published; result.plan = std::move(state.plan);
    }
    catch (const std::exception &error)
    {
      result.cancelled = stop.stopped(); result.issue = result.cancelled ? "bootstrap recipe resolution interrupted" : error.what();
      result.plan.reset(); result.planFile.clear();
    }
    return result;
  }
}
