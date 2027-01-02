#include "NativeLtoTools.hpp"
#include "MsvcCompilerProbe.hpp"
#include "NativeEnvironmentValue.hpp"
#include "CompilerToolQueryDirectory.hpp"
#include <vix/engine/CompileCommands.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/ExecutableLookup.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <vix/engine/ToolIdentity.hpp>
#include <chrono>
#include <algorithm>
#include <map>
#include <sstream>
#include <system_error>
namespace vix::engine::native::detail
{
  namespace
  {
    bool complete_tool_observation(const process::Observation &observed)
    {
      return observed.started && observed.exitCode == 0 && !observed.terminatingSignal && !observed.timedOut &&
        !observed.interrupted && observed.evidenceComplete && observed.captureComplete && observed.inputComplete && observed.errorMessage.empty();
    }
  }

  std::optional<NativeConfigurationInput> observe_native_tool_file(
      const std::filesystem::path &path, InputFingerprintSession &fingerprints, std::optional<std::uintmax_t> maximumBytes)
  {
    namespace fs = std::filesystem;
    if (path.empty() || path.native().find(fs::path::value_type{}) != fs::path::string_type::npos) return std::nullopt;
    std::error_code error;
    const auto absolute = fs::absolute(path, error);
    if (error) return std::nullopt;
    const auto resolved = fs::canonical(absolute, error);
    if (error || !fs::is_regular_file(resolved, error) || error) return std::nullopt;
    const auto digest = maximumBytes ? fingerprints.sha256_file_identity_bounded(resolved, *maximumBytes) : fingerprints.sha256_file_identity(resolved);
    if (!digest || fs::canonical(absolute, error) != resolved || error) return std::nullopt;
    NativeConfigurationInput input{absolute, *digest};
    input.resolvedPathAtLoad = resolved;
    input.maximumBytes = maximumBytes;
    return input;
  }

  std::string native_tool_input_identity(const NativeConfigurationInput &input)
  {
    const auto pathBytes = input.path.generic_u8string();
    const std::string path{pathBytes.begin(), pathBytes.end()};
    const auto resolvedBytes = input.resolvedPathAtLoad ? input.resolvedPathAtLoad->generic_u8string() : std::u8string{};
    const std::string resolved{resolvedBytes.begin(), resolvedBytes.end()};
    return sha256_hex(std::to_string(path.size()) + ":" + path + ":" + input.sha256 + ":" +
        std::to_string(resolved.size()) + ":" + resolved);
  }

  NativeLtoTools observe_native_driver_tools(std::string_view compiler,
      NativeLanguage language, const std::filesystem::path &root,
      const std::vector<std::string> &linkOptions, bool linking, bool interprocedural,
      std::string_view compilerFamily, std::string_view compilerTarget,
      const process::ObservationOptions *observation, InputFingerprintSession *fingerprints,
      const NativeToolchainEnvironment *environment, const std::filesystem::path &sysroot,
      NativeArtifactKind emission)
  {
    namespace fs = std::filesystem;
    NativeLtoTools result;
    std::optional<InputFingerprintSession> localFingerprints;
    if (!fingerprints) { localFingerprints.emplace(); fingerprints = &*localFingerprints; }
    if (compilerFamily == "msvc")
    {
      if (observation && ((observation->stopRequested && observation->stopRequested->load()) ||
          (observation->pollStop && observation->pollStop(observation->stopContext))))
      { result.issue = "MSVC compiler stage observation interrupted"; return result; }
      if (observation && observation->timeout < std::chrono::milliseconds::zero())
      { result.issue = "MSVC compiler stage observation requires a nonnegative time limit"; return result; }
      if (linking || interprocedural || !linkOptions.empty() || !sysroot.empty() ||
          (emission != NativeArtifactKind::preprocessed && emission != NativeArtifactKind::assembly && emission != NativeArtifactKind::object))
      { result.issue = "MSVC compiler stage observation does not establish linker, LTCG or GNU sysroot capabilities"; return result; }
      const auto platform = native_source_platform_from_compiler_target(compilerTarget);
      if (platform.operatingSystem != NativeOperatingSystem::windows || !platform.architecture)
      { result.issue = "MSVC compiler stage requires an observed Windows target"; return result; }
      const auto path = resolve_native_executable(fs::path{std::u8string{compiler.begin(), compiler.end()}}, root, environment);
      if (!path) { result.issue = "cannot resolve the selected MSVC compiler stage executable"; return result; }
      return observe_msvc_compiler_programs(*path, *fingerprints, language);
    }
    auto options = observation ? *observation : process::ObservationOptions{};
    options.retainedBytes = std::min(options.retainedBytes, std::size_t{1024 * 1024});
    const auto timeoutLimit = std::chrono::milliseconds{interprocedural ? 2000 : 15000};
    options.timeout = options.timeout.count() > 0 ? std::min(options.timeout, timeoutLimit) : timeoutLimit;
    options.standardInput = std::string_view{};
    options.ownProcessGroup = true;
    options.retireDescendantsOnExit = true;
    options.sink = {};
    options.inheritOutput = false;
    std::map<fs::path, NativeConfigurationInput> inputs;
    std::map<fs::path, std::string> programs;
    std::uintmax_t configurationBytes = 0;
    const auto admit = [&](const fs::path &name, bool executable) {
      if (name.empty() || name.native().find(fs::path::value_type{}) != fs::path::string_type::npos) return false;
      auto path = name.is_absolute() ? name : root / name;
      if (executable)
      {
        const auto selected = resolve_native_executable(name, root, environment);
        if (!selected) return false;
        path = *selected;
        if (!interprocedural)
        {
          if (!programs.contains(path) && programs.size() >= 64) return false;
          const auto identity = executable_file_identity(vix::engine::detail::tool_identity_path_text(path), root, environment, fingerprints, &result.observations);
          if (identity.starts_with("unresolved:") || identity.starts_with("unreadable:") || identity.starts_with("unstable-or-unreadable-tool:")) return false;
          const auto [previous, inserted] = programs.emplace(path, identity);
          return inserted || previous->second == identity;
        }
      }
      if (!interprocedural && !executable && !inputs.contains(path))
      {
        std::error_code error;
        const auto size = fs::file_size(path, error);
        if (error || size > 4 * 1024 * 1024 || size > 32 * 1024 * 1024 - configurationBytes) return false;
        configurationBytes += size;
      }
      const auto before = interprocedural ? std::optional<std::string>{} : fingerprints->file_observation_identity(path);
      const auto input = observe_native_tool_file(path, *fingerprints,
          !interprocedural && !executable ? std::optional<std::uintmax_t>{4 * 1024 * 1024} : std::nullopt);
      if (!input) return false;
      if (!interprocedural && (!before || fingerprints->file_observation_identity(path) != before)) return false;
      if (!interprocedural)
        for (const auto &observedPath : {input->path, input->resolvedPathAtLoad.value_or(input->path)})
        {
          const auto binding = fingerprints->file_observation_identity(observedPath);
          if (!binding) return false;
          const auto [previous, inserted] = result.observations.emplace(observedPath, *binding);
          if (!inserted && previous->second != *binding) return false;
        }
      if (inputs.contains(input->path)) return true;
      if (inputs.size() >= 64) return false;
      inputs.emplace(input->path, *input);
      return true;
    };
    if (!admit(native_environment_path(compiler), true))
    { result.issue = "cannot verify the selected compiler executable"; return result; }
    CompilerToolQueryDirectory temporary;
    if (temporary.path.empty())
    { result.issue = "cannot create an isolated compiler observation directory"; return result; }
    process::Command query;
    query.workingDirectory = root;
    query.environment = {{"LC_ALL", "C"}};
    if (environment) environment->apply(query);
    query.argv = {std::string{compiler}, "-###"};
    if (interprocedural) query.argv.push_back("-flto");
    if (!sysroot.empty()) query.argv.push_back("--sysroot=" + vix::engine::detail::tool_identity_path_text(sysroot));
    if (linking) query.argv.insert(query.argv.end(), linkOptions.begin(), linkOptions.end());
    else if (emission == NativeArtifactKind::preprocessed) query.argv.push_back("-E");
    else if (emission == NativeArtifactKind::assembly) query.argv.push_back("-S");
    else if (emission == NativeArtifactKind::object) query.argv.push_back("-c");
    else { result.issue = "unsupported compiler observation stage"; return result; }
    query.argv.insert(query.argv.end(), {"-x", language == NativeLanguage::c ? "c" : "c++", "-",
        "-o", vix::engine::detail::tool_identity_path_text(temporary.path / (linking ? "probe" : "probe.o"))});
    const auto observed = process::observe(query, options);
    if (!complete_tool_observation(observed))
    {
      result.issue = "cannot completely observe the selected compiler toolchain (exit=" +
          std::to_string(observed.exitCode) + ", signal=" + std::to_string(observed.terminatingSignal) +
          ", started=" + std::to_string(observed.started) + ", timeout=" + std::to_string(observed.timedOut) +
          ", interrupted=" + std::to_string(observed.interrupted) +
          ", evidence-complete=" + std::to_string(observed.evidenceComplete) +
          ", capture-complete=" + std::to_string(observed.captureComplete) +
          ", input-complete=" + std::to_string(observed.inputComplete) + ")";
      if (!observed.errorMessage.empty()) result.issue += ": " + observed.errorMessage.substr(0, 1024);
      // Preserve bounded backend evidence rather than guessing whether a
      // rejected SDK, failed process, timeout or incomplete capture caused it.
      const auto &evidence = observed.stderrEvidence.empty() ? observed.stdoutEvidence : observed.stderrEvidence;
      if (!evidence.empty()) result.issue += "\n" + evidence.substr(0, 4096);
      return result;
    }
    std::size_t queries = 0;
    const auto selectedTool = [&](std::string_view tool) -> std::optional<fs::path> {
      if (++queries > 64 || tool.empty() || tool.find_first_of("\r\n\0", 0, 3) != std::string_view::npos)
        return std::nullopt;
      process::Command selection;
      selection.workingDirectory = root;
      selection.environment = {{"LC_ALL", "C"}};
      if (environment) environment->apply(selection);
      selection.argv = {std::string{compiler}};
      if (!sysroot.empty()) selection.argv.push_back("--sysroot=" + vix::engine::detail::tool_identity_path_text(sysroot));
      if (linking) vix::engine::detail::append_compiler_tool_search_options(selection.argv, linkOptions);
      selection.argv.push_back("-print-prog-name=" + std::string{tool});
      const auto backend = process::observe(selection, options);
      auto name = backend.stdoutEvidence;
      while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) name.pop_back();
      if (!complete_tool_observation(backend) || name.empty() ||
          name.find_first_of("\r\n\0", 0, 3) != std::string::npos)
        return std::nullopt;
      return fs::path{name};
    };
    std::istringstream lines(observed.stdoutEvidence + observed.stderrEvidence);
    std::string line;
    bool commandFound = false;
    while (std::getline(lines, line))
    {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      bool configuration = false;
      for (const auto prefix : {std::string_view{"Reading specs from "}, std::string_view{"Configuration file: "}})
        if (line.starts_with(prefix))
        {
          const std::string_view path{line.data() + prefix.size(), line.size() - prefix.size()};
          if (path.empty() || path.size() > 4096 || path.find('\0') != path.npos || !admit(fs::path{path}, false))
          { result.issue = "cannot verify a compiler-reported configuration input"; return result; }
          configuration = true; break;
        }
      if (configuration) continue;
      if (line.empty() || (line.front() != ' ' && line.front() != '\t')) continue;
      if (line.size() > 65536)
      { result.issue = "compiler command evidence exceeds its line limit"; return result; }
      // Clang marks an integrated frontend immediately before its explicit
      // -cc1 command. The marker is not itself an executable or sufficient
      // evidence: the actual command must still be observed and verified.
      const auto first = line.find_first_not_of(" \t");
      const auto last = line.find_last_not_of(" \t\r");
      if (first != std::string::npos &&
          line.substr(first, last - first + 1) == "(in-process)") continue;
      const auto parsed = parse_compile_command_arguments(line);
      if (!parsed)
      { result.issue = "compiler command evidence has incomplete quoting or invalid bytes"; return result; }
      const auto &arguments = *parsed;
      if (arguments.empty()) continue;
      fs::path program{arguments.front()};
      if (!program.is_absolute() && !program.has_parent_path())
      {
        const auto selected = selectedTool(arguments.front());
        if (!selected)
        { result.issue = "cannot resolve an execution tool reported by the compiler"; return result; }
        program = *selected;
      }
      if (arguments.size() > 4096 || !admit(program, true))
      { result.issue = "cannot verify an execution tool selected by the compiler"; return result; }
      commandFound = true;
      for (std::size_t index = 1; index < arguments.size(); ++index)
      {
        const std::string_view argument{arguments[index]};
        if (argument == "-plugin" || argument == "--plugin")
        {
          if (++index == arguments.size() || !admit(fs::path{arguments[index]}, false))
          { result.issue = "cannot verify the linker-selected interprocedural optimization plugin"; return result; }
        }
        else if (argument.starts_with("-plugin=") || argument.starts_with("--plugin="))
        {
          if (!admit(fs::path{argument.substr(argument.find('=') + 1)}, false))
          { result.issue = "cannot verify the linker-selected interprocedural optimization plugin"; return result; }
        }
        else if (argument.starts_with("-plugin-opt="))
        {
          const fs::path file{argument.substr(12)};
          if (file.is_absolute())
          {
            if (!admit(file, true))
            { result.issue = "cannot verify the compiler-selected interprocedural optimization wrapper"; return result; }
          }
        }
      }
    }
    if (!commandFound)
    { result.issue = "compiler evidence does not identify the required execution tools"; return result; }
    if (linking && interprocedural && compilerFamily == "gcc")
    {
      std::string linker;
      for (const auto &option : linkOptions)
        if (option.starts_with("-fuse-ld=")) linker = option.substr(9);
      for (const auto &tool : {std::string{"lto1"}, std::string{"lto-wrapper"}, linker_executable_name(linker, compilerTarget)})
      {
        const auto selected = selectedTool(tool);
        if (!selected || !admit(*selected, true))
        { result.issue = "cannot verify the compiler-selected LTO backend or linker"; return result; }
      }
    }
    std::string material;
    for (const auto &[path, identity] : programs)
    { (void)path; material += std::to_string(identity.size()) + ":" + identity + '\n'; }
    for (const auto &[path, input] : inputs)
    {
      (void)path;
      material += native_tool_input_identity(input);
      result.inputs.push_back(input);
    }
    result.identity = sha256_hex(material);
    return result;
  }

  NativeLtoTools observe_native_lto_tools(std::string_view compiler,
      NativeLanguage language, const std::filesystem::path &root,
      const std::vector<std::string> &linkOptions, bool linking,
      const process::ObservationOptions *observation, InputFingerprintSession *fingerprints,
      const NativeToolchainEnvironment *environment, const std::filesystem::path &stateDirectory,
      const std::filesystem::path &sysroot, NativeArtifactKind emission)
  {
    auto metadata = observation ? *observation : process::ObservationOptions{};
    metadata.timeout = metadata.timeout.count() > 0 ? std::min(metadata.timeout, std::chrono::milliseconds{2000}) : std::chrono::milliseconds{2000};
    const auto identity = native_toolchain_identity(root, compiler, &metadata, language, environment, stateDirectory, fingerprints,
        NativeToolchainProbeMode::standard_library, sysroot);
    if (identity.compilerFamily != "gcc" && identity.compilerFamily != "clang")
    { NativeLtoTools rejected; rejected.issue = identity.compilerProgramsIssue.empty() ?
        "interprocedural optimization requires an identified GNU-compatible native compiler" : identity.compilerProgramsIssue; return rejected; }
    return observe_native_driver_tools(compiler, language, root, linkOptions, linking, true, identity.compilerFamily, identity.compilerTarget,
        observation, fingerprints, environment, sysroot, emission);
  }
}
