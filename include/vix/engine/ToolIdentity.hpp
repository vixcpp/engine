#ifndef VIX_ENGINE_TOOL_IDENTITY_HPP
#define VIX_ENGINE_TOOL_IDENTITY_HPP

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <map>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include <vix/engine/ExecutableLookup.hpp>
#include <vix/engine/NativeToolchainEnvironment.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/ObjectCache.hpp>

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
                                               const native::NativeToolchainEnvironment *environment = nullptr,
                                               InputFingerprintSession *fingerprints = nullptr,
                                               std::map<std::filesystem::path, std::string> *observations = nullptr)
  {
    namespace fs = std::filesystem;
    if (name.empty()) return "missing tool name";
    const auto selected = vix::engine::native::resolve_native_executable(fs::path{name}, workingDirectory, environment);
    if (!selected) return "unresolved:" + std::string{name};
    std::error_code ec;
    const auto canonical = fs::canonical(*selected, ec);
    if (ec) return "unresolved:" + selected->string();
    InputFingerprintSession local;
    auto &inputs = fingerprints ? *fingerprints : local;
    const auto binding = inputs.file_observation_identity(*selected);
    const auto before = inputs.file_observation_identity(canonical);
    const auto content = inputs.file_content_identity(canonical);
    const auto after = inputs.file_observation_identity(canonical);
    const auto finalBinding = inputs.file_observation_identity(*selected);
    const auto retain = [&](const fs::path &path, const std::optional<std::string> &expected) {
      if (!observations || !expected) return true;
      const auto [previous, inserted] = observations->emplace(path, *expected);
      return inserted || previous->second == *expected;
    };
    const bool retainedBinding = retain(*selected, binding);
    const bool retainedContent = canonical == *selected || retain(canonical, before);
    // Strong native witnesses are available on the currently enabled native
    // backends. Other consumers still receive a byte identity; they must not
    // mistake unavailable witnesses for a publication guarantee.
    if (!content || !inputs.valid() || binding != finalBinding || before != after ||
        (observations && (!binding || !before)) ||
        !retainedBinding || !retainedContent)
      return "unstable-or-unreadable-tool:" + selected->string();
    const auto size = fs::file_size(canonical, ec);
    if (ec) return "unreadable:" + canonical.string();
    const auto modified = fs::last_write_time(canonical, ec);
    if (ec) return "unreadable:" + canonical.string();
    return selected->string() + "->" + canonical.string() + ':' +
        std::to_string(size) + ':' + vix::engine::file_time_ticks_decimal(modified) + ":content-v1:" + *content;
  }

  // Generic identity lookups do not execute arbitrary script wrappers. Native
  // planning can opt in after qualifying a GNU-compatible compiler: those
  // explicit metadata queries own empty stdin, bounded capture and cancellation.
  inline std::string linker_file_identity(std::string_view compiler,
                                          std::string_view selection,
                                          const std::vector<std::string> &linkOptions = {},
                                          const process::ObservationOptions *observation = nullptr,
                                          const std::filesystem::path &workingDirectory = {},
                                          const native::NativeToolchainEnvironment *environment = nullptr,
                                          InputFingerprintSession *fingerprints = nullptr,
                                          std::map<std::filesystem::path, std::string> *observations = nullptr,
                                          bool allowScriptQuery = false)
  {
    if (compiler.empty()) return "unresolved-compiler-linker";
#ifdef _WIN32
    (void)linkOptions;
    (void)observation;
    (void)workingDirectory;
    (void)environment;
    (void)fingerprints;
    (void)observations;
    (void)allowScriptQuery;
    return "compiler-selected:" + std::string{compiler} + ':' + std::string{selection};
#else
    const std::string linker = linker_executable_name(selection);
    const auto selectedCompiler = native::resolve_native_executable(
        std::filesystem::path{compiler}, workingDirectory, environment);
    if (!selectedCompiler)
      return "unresolved-compiler-linker:" + std::string{compiler} + ':' + linker;
    std::ifstream input(*selectedCompiler, std::ios::binary);
    char magic[2]{};
    if (input.read(magic, sizeof(magic)) && magic[0] == '#' && magic[1] == '!' && !allowScriptQuery)
      return "compiler-script-linker:" + executable_file_identity(compiler, workingDirectory, environment, fingerprints, observations) + ':' + linker;
    vix::engine::process::Command query;
    query.argv = {selectedCompiler->string()};
    query.workingDirectory = workingDirectory;
    detail::append_compiler_tool_search_options(query.argv, linkOptions);
    query.argv.push_back("-print-prog-name=" + linker);
    query.environment.emplace_back("LC_ALL", "C");
    if (environment) environment->apply(query);
    query.mergeStdErr = false;
    // A metadata query owns its input and descendants just like the compiler
    // probe. Never inherit user input or accept truncated/incomplete facts.
    auto options = observation ? *observation : process::ObservationOptions{};
    options.standardInput = std::string_view{};
    options.inheritOutput = false;
    options.ownProcessGroup = true;
    options.retireDescendantsOnExit = true;
    options.retainedBytes = std::min(options.retainedBytes, std::size_t{1024 * 1024});
    if (options.timeout == std::chrono::milliseconds::zero() || options.timeout > std::chrono::seconds{15})
      options.timeout = std::chrono::seconds{15};
    const auto result = process::observe(query, options);
    if (!result.started || result.exitCode != 0 || !result.evidenceComplete || !result.captureComplete ||
        !result.inputComplete || result.interrupted || result.timedOut)
      return "unresolved-compiler-linker:" + std::string{compiler} + ':' + linker;
    std::string selected = result.stdoutEvidence;
    const auto end = selected.find_first_of("\r\n");
    if (end != std::string::npos) selected.resize(end);
    if (selected.empty())
      return "unresolved-compiler-linker:" + std::string{compiler} + ':' + linker;
    return executable_file_identity(selected, workingDirectory, environment, fingerprints, observations);
#endif
  }
}

#endif
