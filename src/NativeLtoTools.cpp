#include "NativeLtoTools.hpp"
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
    // A selected compiler wrapper may ignore -###. Even then its explicit
    // output belongs to this operation, never to the project source tree.
    struct ToolQueryDirectory
    {
      std::filesystem::path path;
      ToolQueryDirectory()
      {
        namespace fs = std::filesystem;
        std::error_code error;
        const auto parent = fs::temp_directory_path(error);
        if (error) return;
        for (unsigned attempt = 0; attempt < 100; ++attempt)
        {
          const auto candidate = parent / ("vix-lto-query-" +
              std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
          if (fs::create_directory(candidate, error)) { path = candidate; return; }
          if (error && error != std::errc::file_exists) return;
          error.clear();
        }
      }
      ~ToolQueryDirectory()
      { if (!path.empty()) { std::error_code error; std::filesystem::remove_all(path, error); } }
      ToolQueryDirectory(const ToolQueryDirectory &) = delete;
      ToolQueryDirectory &operator=(const ToolQueryDirectory &) = delete;
    };

    bool complete_tool_observation(const process::Observation &observed)
    {
      return observed.started && observed.exitCode == 0 && !observed.terminatingSignal && !observed.timedOut &&
          !observed.interrupted && observed.evidenceComplete && observed.captureComplete && observed.errorMessage.empty();
    }
  }

  std::optional<NativeConfigurationInput> observe_native_tool_file(
      const std::filesystem::path &path, InputFingerprintSession &fingerprints)
  {
    namespace fs = std::filesystem;
    if (path.empty() || path.native().find(fs::path::value_type{}) != fs::path::string_type::npos) return std::nullopt;
    std::error_code error;
    const auto absolute = fs::absolute(path, error);
    if (error) return std::nullopt;
    const auto resolved = fs::canonical(absolute, error);
    if (error || !fs::is_regular_file(resolved, error) || error) return std::nullopt;
    const auto digest = fingerprints.sha256_file_identity(resolved);
    if (!digest || fs::canonical(absolute, error) != resolved || error) return std::nullopt;
    NativeConfigurationInput input{absolute, *digest};
    input.resolvedPathAtLoad = resolved;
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

  NativeLtoTools observe_native_lto_tools(std::string_view compiler,
      NativeLanguage language, const std::filesystem::path &root,
      const std::vector<std::string> &linkOptions, bool linking,
      const process::ObservationOptions *observation, InputFingerprintSession *fingerprints,
      const NativeToolchainEnvironment *environment, const std::filesystem::path &stateDirectory)
  {
    namespace fs = std::filesystem;
    NativeLtoTools result;
    std::optional<InputFingerprintSession> localFingerprints;
    if (!fingerprints) { localFingerprints.emplace(); fingerprints = &*localFingerprints; }
    auto options = observation ? *observation : process::ObservationOptions{};
    options.retainedBytes = std::min(options.retainedBytes, std::size_t{1024 * 1024});
    options.timeout = options.timeout.count() > 0 ? std::min(options.timeout, std::chrono::milliseconds{2000}) : std::chrono::milliseconds{2000};
    options.standardInput = std::string_view{};
    options.ownProcessGroup = true;
    options.sink = {};
    options.inheritOutput = false;
    const auto identity = native_toolchain_identity(root, compiler, &options, language, environment, stateDirectory);
    if (identity.compilerFamily != "gcc" && identity.compilerFamily != "clang")
    { result.issue = "interprocedural optimization requires an identified GNU-compatible native compiler"; return result; }
    std::map<fs::path, NativeConfigurationInput> inputs;
    const auto admit = [&](const fs::path &name, bool executable) {
      if (name.empty() || name.native().find(fs::path::value_type{}) != fs::path::string_type::npos) return false;
      auto path = name.is_absolute() ? name : root / name;
      if (executable)
      {
        const auto selected = resolve_native_executable(name, root, environment);
        if (!selected) return false;
        path = *selected;
      }
      const auto input = observe_native_tool_file(path, *fingerprints);
      if (!input) return false;
      if (inputs.contains(input->path)) return true;
      if (inputs.size() >= 64) return false;
      inputs.emplace(input->path, *input);
      return true;
    };
    if (!admit(fs::path{compiler}, true))
    { result.issue = "cannot verify the interprocedural optimization compiler"; return result; }
    ToolQueryDirectory temporary;
    if (temporary.path.empty())
    { result.issue = "cannot create an isolated interprocedural optimization observation directory"; return result; }
    process::Command query;
    query.workingDirectory = root;
    query.environment = {{"LC_ALL", "C"}};
    if (environment) environment->apply(query);
    query.argv = {std::string{compiler}, "-flto", "-###"};
    if (linking) query.argv.insert(query.argv.end(), linkOptions.begin(), linkOptions.end());
    else query.argv.push_back("-c");
    query.argv.insert(query.argv.end(), {"-x", language == NativeLanguage::c ? "c" : "c++", "-",
        "-o", (temporary.path / (linking ? "probe" : "probe.o")).string()});
    const auto observed = process::observe(query, options);
    if (!complete_tool_observation(observed))
    { result.issue = "cannot completely observe the selected interprocedural optimization toolchain"; return result; }
    std::size_t queries = 0;
    const auto selectedTool = [&](std::string_view tool) -> std::optional<fs::path> {
      if (++queries > 64 || tool.empty() || tool.find_first_of("\r\n\0", 0, 3) != std::string_view::npos)
        return std::nullopt;
      process::Command selection;
      selection.workingDirectory = root;
      selection.environment = {{"LC_ALL", "C"}};
      if (environment) environment->apply(selection);
      selection.argv = {std::string{compiler}};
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
      if (line.empty() || (line.front() != ' ' && line.front() != '\t')) continue;
      if (line.size() > 65536)
      { result.issue = "interprocedural optimization command evidence exceeds its line limit"; return result; }
      // Clang marks an integrated frontend immediately before its explicit
      // -cc1 command. The marker is not itself an executable or sufficient
      // evidence: the actual command must still be observed and verified.
      const auto first = line.find_first_not_of(" \t");
      const auto last = line.find_last_not_of(" \t\r");
      if (identity.compilerFamily == "clang" && first != std::string::npos &&
          line.substr(first, last - first + 1) == "(in-process)") continue;
      const auto parsed = parse_compile_command_arguments(line);
      if (!parsed)
      { result.issue = "interprocedural optimization command evidence has incomplete quoting or invalid bytes"; return result; }
      const auto &arguments = *parsed;
      if (arguments.empty()) continue;
      fs::path program{arguments.front()};
      if (!program.is_absolute() && !program.has_parent_path())
      {
        const auto selected = selectedTool(arguments.front());
        if (!selected)
        { result.issue = "cannot resolve an interprocedural optimization command reported by the compiler"; return result; }
        program = *selected;
      }
      if (arguments.size() > 4096 || !admit(program, true))
      { result.issue = "cannot verify an interprocedural optimization tool selected by the compiler"; return result; }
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
    { result.issue = "compiler evidence does not identify the required interprocedural optimization tools"; return result; }
    if (linking && identity.compilerFamily == "gcc")
    {
      std::string linker;
      for (const auto &option : linkOptions)
        if (option.starts_with("-fuse-ld=")) linker = option.substr(9);
      for (const auto &tool : {std::string{"lto1"}, std::string{"lto-wrapper"}, linker_executable_name(linker)})
      {
        const auto selected = selectedTool(tool);
        if (!selected || !admit(*selected, true))
        { result.issue = "cannot verify the compiler-selected LTO backend or linker"; return result; }
      }
    }
    std::string material;
    for (const auto &[path, input] : inputs)
    {
      (void)path;
      material += native_tool_input_identity(input);
      result.inputs.push_back(input);
    }
    result.identity = sha256_hex(material);
    return result;
  }
}
