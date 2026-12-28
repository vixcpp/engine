#ifndef VIX_ENGINE_TOOL_IDENTITY_HPP
#define VIX_ENGINE_TOOL_IDENTITY_HPP

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include <vix/engine/ExecutableLookup.hpp>
#include <vix/engine/NativeToolchainEnvironment.hpp>
#include <vix/engine/Process.hpp>

namespace vix::engine
{
  namespace detail
  {
    inline void append_compiler_tool_search_options(std::vector<std::string> &arguments,
        const std::vector<std::string> &options)
    {
      for (std::size_t index = 0; index < options.size(); ++index)
        if (options[index] == "-B" && index + 1 < options.size())
        { arguments.push_back(options[index]); arguments.push_back(options[++index]); }
        else if (options[index].starts_with("-B") && options[index].size() > 2)
          arguments.push_back(options[index]);
    }
  }

  inline std::string linker_executable_name(std::string_view selection)
  {
    if (selection == "mold") return "ld.mold";
    if (selection == "lld") return "ld.lld";
    if (selection == "bfd") return "ld.bfd";
    if (selection == "gold") return "ld.gold";
    return selection.empty() ? "ld" : std::string{selection};
  }

  inline std::string executable_file_identity(std::string_view name,
                                               const std::filesystem::path &workingDirectory = {},
                                               const native::NativeToolchainEnvironment *environment = nullptr)
  {
    namespace fs = std::filesystem;
    if (name.empty()) return "missing tool name";
    const auto selected = vix::engine::native::resolve_native_executable(fs::path{name}, workingDirectory, environment);
    if (!selected) return "unresolved:" + std::string{name};
    std::error_code ec;
    const auto canonical = fs::canonical(*selected, ec);
    if (ec) return "unresolved:" + selected->string();
    const auto size = fs::file_size(canonical, ec);
    if (ec) return "unreadable:" + canonical.string();
    const auto modified = fs::last_write_time(canonical, ec);
    if (ec) return "unreadable:" + canonical.string();
    return selected->string() + "->" + canonical.string() + ':' +
        std::to_string(size) + ':' + vix::engine::file_time_ticks_decimal(modified);
  }

  // Ask a binary compiler driver where it will look for its linker. Do not
  // execute script wrappers during planning: their arguments may trigger
  // compilation side effects or a long-running build before cancellation is armed.
  inline std::string linker_file_identity(std::string_view compiler,
                                          std::string_view selection,
                                          const std::vector<std::string> &linkOptions = {},
                                          const process::ObservationOptions *observation = nullptr,
                                          const std::filesystem::path &workingDirectory = {},
                                          const native::NativeToolchainEnvironment *environment = nullptr)
  {
    if (compiler.empty()) return "unresolved-compiler-linker";
#ifdef _WIN32
    (void)linkOptions;
    (void)observation;
    (void)workingDirectory;
    (void)environment;
    return "compiler-selected:" + std::string{compiler} + ':' + std::string{selection};
#else
    const std::string linker = linker_executable_name(selection);
    const auto selectedCompiler = native::resolve_native_executable(
        std::filesystem::path{compiler}, workingDirectory, environment);
    if (!selectedCompiler)
      return "unresolved-compiler-linker:" + std::string{compiler} + ':' + linker;
    std::ifstream input(*selectedCompiler, std::ios::binary);
    char magic[2]{};
    if (input.read(magic, sizeof(magic)) && magic[0] == '#' && magic[1] == '!')
      return "compiler-script-linker:" + executable_file_identity(compiler, workingDirectory, environment) + ':' + linker;
    vix::engine::process::Command query;
    query.argv = {selectedCompiler->string()};
    query.workingDirectory = workingDirectory;
    detail::append_compiler_tool_search_options(query.argv, linkOptions);
    query.argv.push_back("-print-prog-name=" + linker);
    query.environment.emplace_back("LC_ALL", "C");
    if (environment) environment->apply(query);
    query.mergeStdErr = false;
    process::Result result;
    if (observation)
    {
      const auto observed = process::observe(query, *observation);
      result.started = observed.started && observed.evidenceComplete && observed.captureComplete && !observed.interrupted;
      result.exitCode = observed.exitCode;
      result.output = observed.stdoutEvidence;
    }
    else result = process::execute(query);
    if (!result.success())
      return "unresolved-compiler-linker:" + std::string{compiler} + ':' + linker;
    std::string selected = result.output;
    const auto end = selected.find_first_of("\r\n");
    if (end != std::string::npos) selected.resize(end);
    if (selected.empty())
      return "unresolved-compiler-linker:" + std::string{compiler} + ':' + linker;
    return executable_file_identity(selected, workingDirectory, environment);
#endif
  }
}

#endif
