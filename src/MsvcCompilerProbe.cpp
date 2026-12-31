#include "MsvcCompilerProbe.hpp"
#include <vix/engine/detail/NativeObservationIdentity.hpp>
#include "CompilerToolQueryDirectory.hpp"
#include "MsvcNativeEnvironment.hpp"
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/ContentHash.hpp>
#include <algorithm>
#include <array>
#include <fstream>

namespace vix::engine::native::detail
{
  namespace fs = std::filesystem;
  namespace
  {
    std::string text(const fs::path &path)
    { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }
    bool inside(const fs::path &path, const fs::path &root)
    { const auto relative = path.lexically_relative(root); return !relative.empty() && !relative.is_absolute() && *relative.begin() != ".."; }
  }
  namespace
  {
    NativeLtoTools observe_msvc_programs(const fs::path &compiler, InputFingerprintSession &inputs,
        std::string_view role, std::string_view domain, const std::vector<std::string_view> &candidates)
    {
      NativeLtoTools result;
      if (!compiler.is_absolute() || compiler.native().find(fs::path::value_type{}) != fs::path::string_type::npos)
      { result.issue = "MSVC toolset observation requires an absolute selected program path"; return result; }
      std::string material{domain};
      constexpr std::uintmax_t fileBytes = 256 * 1024 * 1024, totalBytes = 512 * 1024 * 1024;
      std::uintmax_t consumed = 0;
      // A finite conventional MSVC toolset closure, not a claim about every DLL
      // a wrapper or the Windows loader might load. PATH/environment remain
      // separate identity inputs. Missing candidates are observed too.
      std::vector<fs::path> paths{compiler};
      for (const auto name : candidates) paths.push_back(compiler.parent_path() / name);
      const auto directory = inputs.file_observation_identity(compiler.parent_path());
      if (!directory) { result.issue = "cannot observe selected MSVC toolset directory"; return result; }
      result.observations.emplace(compiler.parent_path(), *directory);
      for (const auto &path : paths)
      {
        const auto observed = inputs.file_observation_identity(path);
        if (!observed) { result.issue = "cannot observe selected MSVC toolset file"; return result; }
        result.observations.emplace(path, *observed);
        std::size_t visits = 0;
        if (!observe_native_path_bindings(path, [&](const auto &entry, bool follow) {
              const auto value = inputs.file_observation_identity(entry, follow);
              if (!value) return false;
              const auto [old, inserted] = result.observations.emplace(entry, *value);
              if (inserted || old->second == *value) return true;
              // A full fact contains its link binding. Verify the preceding
              // contract before retaining the stronger observation.
              const bool previousFollow = !vix::engine::detail::is_native_file_binding_identity(old->second);
              if (previousFollow == follow || inputs.file_observation_identity(entry, previousFollow) != old->second) return false;
              if (follow) old->second = *value;
              return true;
            }, [&] { return ++visits <= 4096; }, result.issue))
        { if (result.issue.empty()) result.issue = "MSVC toolset binding changed or exceeded its observation limit"; return result; }
        std::error_code error; const auto status = fs::status(path, error);
        if (error == std::errc::no_such_file_or_directory || (!error && !fs::exists(status)))
        {
          if (path == compiler) { result.issue = "selected MSVC " + std::string{role} + " is missing"; return result; }
          material += text(path) + ":missing\n"; continue;
        }
        if (error || !fs::is_regular_file(status)) { result.issue = "selected MSVC toolset file is not a readable regular file"; return result; }
        const auto size = fs::file_size(path, error);
        if (error || size > fileBytes || size > totalBytes - consumed)
        { result.issue = "MSVC toolset exceeds its 256 MiB file or 512 MiB total content observation limit"; return result; }
        const auto input = observe_native_tool_file(path, inputs, std::min(fileBytes, totalBytes - consumed));
        if (!input) { result.issue = "cannot verify selected MSVC toolset bytes"; return result; }
        if (fs::file_size(path, error) != size || error)
        { result.issue = "selected MSVC toolset file changed during bounded observation"; return result; }
        consumed += size;
        material += native_tool_input_identity(*input) + '\n'; result.inputs.push_back(*input);
      }
      result.identity = sha256_hex(material); return result;
    }
  }

  NativeLtoTools observe_msvc_compiler_programs(const fs::path &compiler, InputFingerprintSession &inputs, NativeLanguage language)
  {
    if (language != NativeLanguage::c && language != NativeLanguage::cxx)
    { NativeLtoTools result; result.issue = "MSVC toolset observation requires a known source language"; return result; }
    return observe_msvc_programs(compiler, inputs, "compiler", "native-msvc-sibling-tools-v1\n",
        {language == NativeLanguage::c ? "c1.dll" : "c1xx.dll", "c2.dll", "mspdbcore.dll", "mspdb140.dll",
            "msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll"});
  }

  NativeLtoTools observe_msvc_linker_programs(const fs::path &linker, InputFingerprintSession &inputs, bool debug)
  {
    std::vector<std::string_view> candidates{"msobj140.dll", "msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll"};
    if (debug) candidates.insert(candidates.end(), {"mspdbcore.dll", "mspdb140.dll"});
    return observe_msvc_programs(linker, inputs, "linker", "native-msvc-linker-tools-v1\n", candidates);
  }

  std::optional<MsvcCompilerFacts> observe_msvc_compiler_facts(const std::string &compiler, const fs::path &projectRoot,
      NativeLanguage language, NativeToolchainProbeMode mode, const process::ObservationOptions *observation,
      const NativeToolchainEnvironment *environment, CompilerProbeInputs &inputs, std::string &issue)
  {
    issue.clear(); inputs = {};
    const auto fail = [&](std::string message) -> std::optional<MsvcCompilerFacts> { issue = std::move(message); return std::nullopt; };
    const auto source = msvc_compiler_probe_source(language, mode);
    if (source.empty() || compiler.empty() || compiler.size() > CompilerProbeInputs::pathLimit || compiler.find('\0') != compiler.npos ||
        !projectRoot.is_absolute() || projectRoot.native().find(fs::path::value_type{}) != fs::path::string_type::npos ||
        (observation && observation->timeout < std::chrono::milliseconds::zero())) return fail("invalid MSVC compiler observation request");
    if (environment && !environment->issue().empty()) return fail(environment->issue());
    const auto compilerEnvironment = resolve_msvc_compiler_environment(projectRoot, environment,
        mode == NativeToolchainProbeMode::standard_library);
    if (!compilerEnvironment.valid()) return fail(compilerEnvironment.issue);
    CompilerToolQueryDirectory temporary;
    if (temporary.path.empty()) return fail("cannot claim isolated MSVC observation directory");
    std::error_code error;
    const auto sourceRoot = fs::canonical(temporary.path, error) / "source";
    if (error || !fs::create_directory(sourceRoot, error) || error) return fail("cannot create isolated MSVC observation source");
    std::array<fs::path, 2> outputs{sourceRoot.parent_path() / "first", sourceRoot.parent_path() / "verified"};
    for (const auto &output : outputs) if (!fs::create_directory(output, error) || error) return fail("cannot create isolated MSVC observation output");
    const auto sourcePath = sourceRoot / (language == NativeLanguage::c ? "probe.c" : "probe.cpp");
    { std::ofstream file(sourcePath, std::ios::binary); file.write(source.data(), static_cast<std::streamsize>(source.size())); file.close();
      if (!file) return fail("cannot write isolated MSVC observation source"); }
    std::vector<fs::path> roots{sourceRoot};
    for (const auto *group : {&compilerEnvironment.prependIncludes, &compilerEnvironment.appendIncludes, &compilerEnvironment.systemIncludes})
      for (const auto &path : *group)
        if (std::find(roots.begin(), roots.end(), path) == roots.end()) roots.push_back(path);
    auto options = observation ? *observation : process::ObservationOptions{};
    options.standardInput = std::string_view{}; options.inheritOutput = false; options.sink = {};
    options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
    options.retainedBytes = std::min(options.retainedBytes, std::size_t{1024 * 1024});
    if (options.timeout <= std::chrono::milliseconds::zero() || options.timeout > std::chrono::seconds{15}) options.timeout = std::chrono::seconds{15};
    const auto deadline = std::chrono::steady_clock::now() + options.timeout;
    std::optional<MsvcCompilerFacts> previous;
    CompilerProbeInputs discovered;
    for (const auto &output : outputs)
    {
      InputFingerprintSession before;
      if (previous && !discovered.matches(before)) return fail("MSVC probe inputs changed before verification");
      CompilerProbeInputs lookup;
      if (!lookup.capture_dependencies({sourcePath}, roots, projectRoot, before) ||
          lookup.files.at(sourcePath) != sha256_hex(source)) return fail("cannot observe the owned MSVC metadata source or include roots");
      const auto object = output / "probe.obj", report = output / "probe.json";
      process::Command command;
      command.argv = {compiler, "/nologo", "/utf-8", language == NativeLanguage::c ? "/std:c17" : "/std:c++20", "/MD", "/c",
          "/Fo" + text(object), "/sourceDependencies", text(report), (language == NativeLanguage::c ? "/Tc" : "/Tp") + text(sourcePath)};
      command.workingDirectory = projectRoot; command.mergeStdErr = false;
      if (environment) environment->apply(command);
      options.timeout = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
      if (options.timeout <= std::chrono::milliseconds::zero()) return fail("MSVC compiler observation timed out");
      const auto observed = process::observe(command, options);
      if (observed.timedOut) return fail("MSVC compiler observation timed out");
      if (observed.interrupted) return fail("MSVC compiler observation interrupted");
      if (!observed.started || observed.exitCode != 0 || !observed.evidenceComplete || !observed.captureComplete || !observed.inputComplete)
        return fail("MSVC compiler observation did not produce complete successful evidence: " +
            (observed.errorMessage + observed.stdoutEvidence + observed.stderrEvidence).substr(0, 4096));
      const auto facts = parse_msvc_compiler_facts(observed.stdoutEvidence + observed.stderrEvidence, language, mode);
      if (!facts) return fail("MSVC compiler observation has incomplete, contradictory or unsupported compiler facts");
      const auto machine = inspect_native_artifact(object);
      if (!machine.valid() || !machine.machineEvidenceComplete || machine.archive || machine.machines.size() != 1 ||
          machine.machines.front().format != NativeObjectFormat::coff ||
          !native_artifact_target_issue(machine, native_source_platform_from_compiler_target(facts->target)).empty())
        return fail("MSVC compiler observation produced an incompatible or missing COFF object");
      std::string dependencyIssue;
      const auto parsed = read_msvc_dependency_file(report, object, dependencyIssue);
      if (!parsed || parsed->dependencies.empty() || !fs::equivalent(parsed->dependencies.front(), sourcePath, error) || error)
        return fail("MSVC compiler observation requires sourceDependencies 1.2 bound to the owned source: " + dependencyIssue);
      std::vector<fs::path> dependencies(parsed->dependencies.begin() + 1, parsed->dependencies.end());
      if (std::any_of(dependencies.begin(), dependencies.end(), [&](const auto &path) { return inside(path, sourceRoot.parent_path()); }))
        return fail("MSVC compiler observation reported undeclared temporary headers");
      InputFingerprintSession fresh;
      CompilerProbeInputs captured;
      dependencies.push_back(sourcePath);
      if (!lookup.matches(fresh) || !captured.capture_dependencies(dependencies, roots, projectRoot, fresh))
        return fail("MSVC compiler metadata inputs changed or exceed the finite observation limits");
      if (previous && (previous->material != facts->material || discovered.files != captured.files || discovered.observations != captured.observations))
        return fail("MSVC compiler metadata is not stable across verified observations");
      previous = facts; discovered = std::move(captured);
    }
    if (mode == NativeToolchainProbeMode::standard_library && discovered.files.size() <= 1)
      return fail("MSVC standard-library observation did not report any SDK headers");
    std::erase_if(discovered.observations, [&](const auto &entry) { return inside(entry.first, sourceRoot.parent_path()); });
    discovered.files.erase(sourcePath);
    inputs = std::move(discovered); return previous;
  }
}
