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
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/ObjectCache.hpp>

namespace vix::engine
{
  enum class LinkerIdentityEvidence { platform_default, driver_command };
  namespace detail
  {
    inline void append_compiler_tool_search_options(std::vector<std::string> &arguments,
        const std::vector<std::string> &options)
    {
      for (std::size_t index = 0; index < options.size(); ++index)
        if (options[index] == "-B" && index + 1 < options.size())
        { arguments.push_back(options[index]); arguments.push_back(options[++index]); }
        else if ((options[index] == "--sysroot" || options[index] == "-isysroot") && index + 1 < options.size())
        { arguments.push_back(options[index]); arguments.push_back(options[++index]); }
        else if ((options[index].starts_with("-B") && options[index].size() > 2) || options[index].starts_with("--sysroot="))
          arguments.push_back(options[index]);
    }
  }

  // Nominal target-specific names, not proof of a selected tool. Foreign
  // drivers can choose versioned tools; linker_file_identity observes their
  // actual link command. An absent target preserves legacy GNU/ELF lookup.
  inline std::string linker_executable_name(std::string_view selection, std::string_view compilerTarget = {})
  {
    const auto platform = native::native_source_platform_from_compiler_target(compilerTarget);
    if (!compilerTarget.empty() && (!platform.operatingSystem || !platform.architecture)) return {};
    const auto abi = compilerTarget.substr(compilerTarget.rfind('-') == std::string_view::npos ? 0 : compilerTarget.rfind('-') + 1);
    const bool msvc = platform.operatingSystem == native::NativeOperatingSystem::windows &&
        (abi == "msvc" || (abi.starts_with("msvc") && abi.size() > 4 && abi[4] >= '0' && abi[4] <= '9'));
    if (selection == "mold") return "ld.mold";
    if (selection == "lld")
    {
      if (platform.operatingSystem == native::NativeOperatingSystem::macos) return "ld64.lld";
      if (platform.operatingSystem == native::NativeOperatingSystem::wasi) return "wasm-ld";
      return msvc ? "lld-link" : "ld.lld";
    }
    if (selection == "bfd") return "ld.bfd";
    if (selection == "gold") return "ld.gold";
    if (!selection.empty()) return std::string{selection};
    if (platform.operatingSystem == native::NativeOperatingSystem::wasi) return "wasm-ld";
    return msvc ? "link.exe" : "ld";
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
  std::string linker_file_identity(std::string_view compiler,
                                          std::string_view selection,
                                          const std::vector<std::string> &linkOptions = {},
                                          const process::ObservationOptions *observation = nullptr,
                                          const std::filesystem::path &workingDirectory = {},
                                          const native::NativeToolchainEnvironment *environment = nullptr,
                                          InputFingerprintSession *fingerprints = nullptr,
                                          std::map<std::filesystem::path, std::string> *observations = nullptr,
                                          bool allowScriptQuery = false,
                                          std::string_view compilerTarget = {},
                                          LinkerIdentityEvidence evidence = LinkerIdentityEvidence::platform_default);

}

#endif
