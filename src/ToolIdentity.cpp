#include <vix/engine/ToolIdentity.hpp>
#include <vix/engine/CompileCommands.hpp>
#include "CompilerToolQueryDirectory.hpp"
#include "CompilerDriverCommand.hpp"
#include "NativeEnvironmentValue.hpp"
#include <sstream>

namespace vix::engine
{
  namespace
  {
    process::ObservationOptions metadata_options(const process::ObservationOptions *observation)
    {
      auto options = observation ? *observation : process::ObservationOptions{};
      options.standardInput = std::string_view{}; options.inheritOutput = false; options.sink = {};
      options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
      options.retainedBytes = std::min(options.retainedBytes, std::size_t{1024 * 1024});
      if (options.timeout == std::chrono::milliseconds::zero() || options.timeout > std::chrono::seconds{15})
        options.timeout = std::chrono::seconds{15};
      return options;
    }
    bool complete(const process::Observation &value)
    { return value.started && value.exitCode == 0 && !value.terminatingSignal && !value.timedOut && !value.interrupted &&
        value.evidenceComplete && value.captureComplete && value.inputComplete && value.errorMessage.empty(); }
    bool unavailable(const std::string &identity)
    { return identity.starts_with("unresolved:") || identity.starts_with("unreadable:") || identity.starts_with("unstable-or-unreadable-tool:"); }

    std::optional<std::filesystem::path> reported_foreign_link_program(const std::filesystem::path &compiler,
        std::string_view selection, const std::vector<std::string> &linkOptions, const process::ObservationOptions *observation,
        const std::filesystem::path &workingDirectory, const native::NativeToolchainEnvironment *environment)
    {
      native::detail::CompilerToolQueryDirectory temporary;
      if (temporary.path.empty()) return std::nullopt;
      const auto output = temporary.path / "probe.exe";
      process::Command command;
      command.argv = {detail::tool_identity_path_text(compiler), "-###", "-nostdlib"};
      detail::append_compiler_tool_search_options(command.argv, linkOptions);
      if (!selection.empty()) command.argv.push_back("-fuse-ld=" + std::string{selection});
      command.argv.insert(command.argv.end(), {"-x", "c++", "-", "-o", detail::tool_identity_path_text(output)});
      command.workingDirectory = workingDirectory;
      command.environment.emplace_back("LC_ALL", "C");
      if (environment) environment->apply(command);
      const auto observed = process::observe(command, metadata_options(observation));
      if (!complete(observed)) return std::nullopt;
      const auto selected = detail::compiler_driver_output_command(observed.stdoutEvidence + observed.stderrEvidence, output);
      return selected ? std::optional<std::filesystem::path>{native::detail::native_environment_path(selected->front())} : std::nullopt;
    }
  }

  std::string linker_file_identity(std::string_view compiler, std::string_view selection,
      const std::vector<std::string> &linkOptions, const process::ObservationOptions *observation,
      const std::filesystem::path &workingDirectory, const native::NativeToolchainEnvironment *environment,
      InputFingerprintSession *fingerprints, std::map<std::filesystem::path, std::string> *observations,
      bool allowScriptQuery, std::string_view compilerTarget, LinkerIdentityEvidence evidence) try
  {
    if (compiler.empty() || (evidence != LinkerIdentityEvidence::platform_default && evidence != LinkerIdentityEvidence::driver_command &&
        evidence != LinkerIdentityEvidence::selected_program)) return "unresolved-compiler-linker";
    if (evidence == LinkerIdentityEvidence::selected_program)
    {
      try
      {
        const auto tool = native::detail::native_environment_path(compiler);
        if (!selection.empty() || !linkOptions.empty() || !tool.is_absolute() || !tool.has_filename() ||
            tool.filename() == "." || tool.filename() == ".." || tool.native().size() > 32766 ||
            tool.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos)
          return "unresolved-selected-linker";
        return executable_file_identity(compiler, workingDirectory, environment, fingerprints, observations, 256ull * 1024 * 1024);
      }
      catch (const std::filesystem::filesystem_error &) { return "unresolved-selected-linker"; }
    }
    std::string linker = linker_executable_name(selection, compilerTarget);
    if (linker.empty()) return std::string{"unresolved-compiler-target"};
    const auto selectedCompiler = native::resolve_native_executable(
        native::detail::native_environment_path(compiler), workingDirectory, environment);
    if (!selectedCompiler)
      return "unresolved-compiler-linker:" + std::string{compiler} + ':' + linker;
    std::ifstream input(*selectedCompiler, std::ios::binary);
    char magic[2]{};
    if (input.read(magic, sizeof(magic)) && magic[0] == '#' && magic[1] == '!' && !allowScriptQuery)
      return "compiler-script-linker:" + executable_file_identity(compiler, workingDirectory, environment, fingerprints, observations) + ':' + linker;
    std::string wrapperIdentity;
    const auto platform = native::native_source_platform_from_compiler_target(compilerTarget);
    if (evidence == LinkerIdentityEvidence::driver_command ||
        (platform.operatingSystem && platform.operatingSystem != native::NativeOperatingSystem::linux_))
    {
      const auto reported = reported_foreign_link_program(*selectedCompiler, selection, linkOptions, observation, workingDirectory, environment);
      if (!reported) return "unresolved-compiler-linker:" + std::string{compiler} + ':' + linker;
      const auto identity = executable_file_identity(detail::tool_identity_path_text(*reported), workingDirectory, environment, fingerprints, observations);
      if (reported->filename() != "collect2") return identity;
      // GCC reports its link wrapper, which delegates to its GNU-selected ld.
      // Retain both tool identities instead of mistaking collect2 for ld.
      if (unavailable(identity)) return identity;
      wrapperIdentity = identity;
      linker = linker_executable_name(selection);
    }
    vix::engine::process::Command query;
    query.argv = {detail::tool_identity_path_text(*selectedCompiler)};
    query.workingDirectory = workingDirectory;
    detail::append_compiler_tool_search_options(query.argv, linkOptions);
    query.argv.push_back("-print-prog-name=" + linker);
    query.environment.emplace_back("LC_ALL", "C");
    if (environment) environment->apply(query);
    query.mergeStdErr = false;
    // A metadata query owns its input and descendants just like the compiler
    // probe. Never inherit user input or accept truncated/incomplete facts.
    auto options = metadata_options(observation);
    const auto result = process::observe(query, options);
    if (!complete(result))
      return "unresolved-compiler-linker:" + std::string{compiler} + ':' + linker;
    std::string selected = result.stdoutEvidence;
    while (!selected.empty() && (selected.back() == '\r' || selected.back() == '\n')) selected.pop_back();
    if (selected.empty() || selected.find_first_of("\r\n\0", 0, 3) != std::string::npos)
      return "unresolved-compiler-linker:" + std::string{compiler} + ':' + linker;
    const auto identity = executable_file_identity(selected, workingDirectory, environment, fingerprints, observations);
    if (wrapperIdentity.empty() || unavailable(identity)) return identity;
    return "compiler-link-tools-v1:" + std::to_string(wrapperIdentity.size()) + ':' + wrapperIdentity + identity;
  }
  catch (const std::filesystem::filesystem_error &) { return "unresolved-compiler-linker:invalid-tool-path-encoding"; }
}
