#include <vix/engine/NativeRuntime.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/ElfDynamicInfo.hpp>
#include <vix/engine/NativeToolchainEnvironment.hpp>
#include <vix/engine/NativeBuildPlanner.hpp>
#include "NativeEnvironmentValue.hpp"
#include <algorithm>
#include <array>
#include <set>
namespace vix::engine::native
{
  std::optional<SdkRuntimeBundle> project_native_runtime_bundle(const NativeBuildPlan &plan,
      const std::filesystem::path &artifact, std::string &issue)
  {
    issue.clear();
    SdkRuntimeBundle result;
    for (const auto &requirement : plan.runtimeRequirements)
    {
      if (requirement.artifact != artifact) continue;
      const auto bytes = requirement.directory.filename().u8string();
      const std::string fingerprint{bytes.begin(), bytes.end()};
      if (fingerprint.empty() || (!result.sdkFingerprint.empty() && result.sdkFingerprint != fingerprint))
      { issue = "native runtime projection has inconsistent publication directories"; return std::nullopt; }
      result.sdkFingerprint = fingerprint;
      result.directoryAliases.insert(requirement.directoryAliases.begin(), requirement.directoryAliases.end());
      for (const auto &name : requirement.names)
      {
        const auto expected = requirement.expectedDigests.find(name);
        if (expected == requirement.expectedDigests.end())
        { issue = "native runtime projection lacks an expected content identity"; return std::nullopt; }
        const auto file = requirement.directory / detail::native_environment_path(name);
        const auto [previous, inserted] = result.libraries.emplace(name, file);
        if (!inserted && (previous->second != file || result.expectedDigests.at(name) != expected->second))
        { issue = "native runtime projection contains conflicting library identities"; return std::nullopt; }
        result.expectedDigests.emplace(name, expected->second);
      }
    }
    return result;
  }
  namespace
  {
    std::string_view runtime_variable(NativeOperatingSystem platform)
    {
      switch (platform)
      {
      case NativeOperatingSystem::windows: return "PATH";
      case NativeOperatingSystem::macos: return "DYLD_LIBRARY_PATH";
      case NativeOperatingSystem::linux_:
      case NativeOperatingSystem::android: return "LD_LIBRARY_PATH";
      default: return {};
      }
    }
  }
  bool native_runtime_has_search_path(const NativeRuntimeInfo &image, const NativeSourcePlatform &platform, std::string_view path)
  {
    if (platform.operatingSystem == NativeOperatingSystem::linux_ || platform.operatingSystem == NativeOperatingSystem::android)
      return elf_dynamic_search_path_contains(image.searchPaths, path);
    if (platform.operatingSystem == NativeOperatingSystem::macos)
      return std::find(image.searchPaths.begin(), image.searchPaths.end(), path) != image.searchPaths.end();
    return false;
  }

  bool native_platform_runtime_name(std::string_view name, const NativeSourcePlatform &platform)
  {
    if (name.size() > 4096) return false;
    if (platform.operatingSystem == NativeOperatingSystem::windows)
    {
      std::string key{name}; for (auto &value : key) if (value >= 'A' && value <= 'Z') value = static_cast<char>(value - 'A' + 'a');
      constexpr std::array windowsNames{"kernel32.dll", "kernelbase.dll", "ntdll.dll", "user32.dll", "advapi32.dll", "ws2_32.dll", "crypt32.dll",
          "bcrypt.dll", "ole32.dll", "oleaut32.dll", "shell32.dll", "shlwapi.dll", "gdi32.dll", "secur32.dll", "rpcrt4.dll", "version.dll",
          "ucrtbase.dll", "ucrtbased.dll", "vcruntime140.dll", "vcruntime140d.dll", "vcruntime140_1.dll", "vcruntime140_1d.dll",
          "msvcp140.dll", "msvcp140d.dll", "msvcp140_1.dll", "msvcp140_1d.dll", "msvcp140_2.dll", "msvcp140_2d.dll",
          "msvcp140_atomic_wait.dll", "msvcp140_codecvt_ids.dll", "concrt140.dll", "concrt140d.dll"};
      const bool apiSet = (key.starts_with("api-ms-win-") || key.starts_with("ext-ms-win-")) && key.ends_with(".dll") &&
          key.size() <= 128 && std::all_of(key.begin(), key.end(), [](char value) {
            return (value >= 'a' && value <= 'z') || (value >= '0' && value <= '9') || value == '-' || value == '.';
          });
      return apiSet || std::find(windowsNames.begin(), windowsNames.end(), key) != windowsNames.end();
    }
    if (platform.operatingSystem == NativeOperatingSystem::macos)
      return name == "libSystem.B.dylib" || name == "libc++.1.dylib" || name == "libc++abi.dylib";
    if (platform.operatingSystem != NativeOperatingSystem::linux_) return false;
    constexpr std::array names{"libc.so.6", "libm.so.6", "libdl.so.2", "libpthread.so.0", "librt.so.1",
        "libgcc_s.so.1", "libstdc++.so.6", "ld-linux-x86-64.so.2", "ld-linux-aarch64.so.1",
        "libc.musl-x86_64.so.1", "libc.musl-aarch64.so.1", "ld-musl-x86_64.so.1", "ld-musl-aarch64.so.1"};
    return std::find(names.begin(), names.end(), name) != names.end();
  }

  std::optional<NativeRuntimeInfo> inspect_native_runtime(const std::filesystem::path &file,
      const NativeSourcePlatform &platform, std::string &issue)
  {
    issue.clear();
    if (platform.operatingSystem == NativeOperatingSystem::linux_ || platform.operatingSystem == NativeOperatingSystem::android)
    {
      auto elf = inspect_elf_dynamic(file, platform, issue);
      if (!elf) return std::nullopt;
      return NativeRuntimeInfo{elf->sharedLibrary, std::move(elf->soname), std::move(elf->needed), {}, std::move(elf->searchPaths)};
    }
    if (platform.operatingSystem != NativeOperatingSystem::windows && platform.operatingSystem != NativeOperatingSystem::macos)
    { issue = "selected target does not provide a supported native dynamic runtime contract"; return std::nullopt; }
    const auto image = inspect_native_artifact(file);
    issue = native_artifact_target_issue(image, platform);
    if (!issue.empty()) return std::nullopt;
    if (image.archive) { issue = "native runtime metadata requires an image, not an archive"; return std::nullopt; }
    if (platform.operatingSystem == NativeOperatingSystem::windows)
    {
      if (image.peImages.size() != 1)
      { issue = "Windows runtime metadata requires one PE image"; return std::nullopt; }
      const auto &pe = image.peImages.front();
      return NativeRuntimeInfo{pe.dynamicLibrary, pe.exportName, pe.imports, {}, {}};
    }
    std::optional<NativeRuntimeInfo> result;
    for (const auto &machine : image.machines)
    {
      if (machine.architecture != platform.architecture) continue;
      if (machine.format != NativeObjectFormat::macho)
      { issue = "macOS runtime metadata requires a Mach-O image"; return std::nullopt; }
      if (machine.appleFileType != 2u && machine.appleFileType != 6u)
      { issue = "macOS runtime metadata requires an executable or dylib image"; return std::nullopt; }
      NativeRuntimeInfo info; info.sharedLibrary = machine.appleFileType == 6u;
      for (const auto &reference : machine.appleLibraries)
      {
        if (reference.kind == NativeAppleLibraryKind::identity)
        {
          if (info.name && *info.name != reference.name)
          { issue = "Mach-O image has contradictory loader identities"; return std::nullopt; }
          if (!info.sharedLibrary) { issue = "Mach-O executable contains a dylib loader identity"; return std::nullopt; }
          info.name = reference.name;
        }
        else if (reference.kind == NativeAppleLibraryKind::rpath) info.searchPaths.push_back(reference.name);
        else if (reference.kind == NativeAppleLibraryKind::weak) info.weakDependencies.push_back(reference.name);
        else info.dependencies.push_back(reference.name);
      }
      if (result && (result->sharedLibrary != info.sharedLibrary || result->name != info.name ||
          result->dependencies != info.dependencies || result->weakDependencies != info.weakDependencies || result->searchPaths != info.searchPaths))
      { issue = "selected Mach-O architecture has ambiguous runtime metadata"; return std::nullopt; }
      result = std::move(info);
    }
    if (!result) issue = "selected Mach-O runtime architecture is unavailable";
    return result;
  }

  std::optional<std::pair<std::string, std::string>> native_runtime_search_path(NativeOperatingSystem platform,
      std::span<const std::filesystem::path> directories, std::optional<std::string_view> existing,
      std::string &issue, NativeRuntimeSearchOrder order)
  {
    issue.clear();
    const auto reject = [&](const char *reason) -> std::optional<std::pair<std::string, std::string>> { issue = reason; return std::nullopt; };
    if (platform != NativeOperatingSystem::windows && platform != NativeOperatingSystem::linux_ &&
        platform != NativeOperatingSystem::android && platform != NativeOperatingSystem::macos)
      return reject("selected platform does not provide a native dynamic-library search path");
    if (order != NativeRuntimeSearchOrder::prepend && order != NativeRuntimeSearchOrder::append)
      return reject("invalid runtime search order");
    if (directories.empty() || directories.size() > 192)
      return reject("runtime search path requires between one and 192 directories");
    const char separator = platform == NativeOperatingSystem::windows ? ';' : ':';
    const std::string variable{runtime_variable(platform)};
    const auto invalid = [](std::string_view value) {
      return std::any_of(value.begin(), value.end(), [](unsigned char byte) { return byte < 32 || byte == 127; });
    };
    constexpr std::size_t byteLimit = 32767;
    if (existing && (existing->size() > byteLimit || invalid(*existing))) return reject("existing runtime search path is invalid or excessive");
    std::set<std::filesystem::path> seen;
    std::string selected;
    for (const auto &directory : directories)
    {
      if (directory.native().size() > byteLimit) return reject("runtime directory exceeds its 32767-unit path budget");
      if (!directory.is_absolute()) return reject("runtime search directories must be absolute in the execution environment");
      if (!seen.insert(directory).second) continue;
      std::u8string bytes;
      try { bytes = directory.u8string(); }
      catch (const std::filesystem::filesystem_error &) { return reject("runtime directory encoding cannot be represented as UTF-8"); }
      const std::string value{bytes.begin(), bytes.end()};
      if (value.empty() || invalid(value) || value.find(separator) != value.npos)
        return reject("runtime directory cannot be represented in the selected platform search path");
      if (value.size() + (selected.empty() ? 0u : 1u) > byteLimit - selected.size()) return reject("runtime search path exceeds 32767 bytes");
      if (!selected.empty()) selected.push_back(separator);
      selected += value;
    }
    if (existing && !existing->empty())
    {
      if (existing->size() + 1 > byteLimit - selected.size()) return reject("combined runtime search path exceeds 32767 bytes");
      // Never turn an absent/empty list into an empty component which would
      // silently authorize the current directory. Existing nonempty lists
      // retain their explicit separators and ordering.
      selected = order == NativeRuntimeSearchOrder::prepend ? selected + separator + std::string{*existing} :
          std::string{*existing} + separator + selected;
    }
    return std::pair{variable, std::move(selected)};
  }
  bool prepare_native_tool_runtime_environment(process::Command &command,
      std::optional<NativeOperatingSystem> platform, const NativeToolchainEnvironment &tools, std::string &issue)
  {
    issue.clear();
    if (platform != NativeOperatingSystem::windows) return true;
    issue = tools.issue();
    if (!issue.empty()) return false;
    const auto isPath = [](std::string_view name) {
      return name.size() == 4 && (name[0] == 'P' || name[0] == 'p') && (name[1] == 'A' || name[1] == 'a') &&
          (name[2] == 'T' || name[2] == 't') && (name[3] == 'H' || name[3] == 'h');
    };
    if (std::any_of(command.environment.begin(), command.environment.end(),
        [&](const auto &entry) { return isPath(entry.first); })) return true;
    const auto path = std::find_if(tools.variables.begin(), tools.variables.end(),
        [&](const auto &entry) { return isPath(entry.first); });
    if (path == tools.variables.end()) return true;
    auto composed = command.environment; composed.emplace_back("PATH", path->second);
    issue = NativeToolchainEnvironment{composed}.issue();
    if (!issue.empty()) return false;
    command.environment = std::move(composed);
    return true;
  }

  bool prepare_native_runtime_environment(process::Command &command, std::optional<NativeOperatingSystem> platform,
      std::span<const std::filesystem::path> directories, std::string &issue, NativeRuntimeSearchOrder order)
  {
    issue.clear();
    if (directories.empty()) return true;
    const auto variable = platform ? runtime_variable(*platform) : std::string_view{};
    if (variable.empty()) { issue = "selected platform does not provide a native dynamic-library search path"; return false; }
    NativeToolchainEnvironment overrides{command.environment};
    issue = overrides.issue();
    if (!issue.empty()) return false;
    auto existing = overrides.value(variable);
    if (!existing && command.inheritEnvironment) existing = native_environment_value(nullptr, variable);
    const auto composed = native_runtime_search_path(*platform, directories,
        existing ? std::optional<std::string_view>{*existing} : std::nullopt, issue, order);
    if (!composed) return false;
    // Replace by the environment abstraction's platform-aware key comparison,
    // retaining the original spelling (and every unrelated child override).
    for (auto &entry : overrides.variables)
    {
      const NativeToolchainEnvironment single{{entry}};
      if (single.value(variable)) { entry.second = composed->second; command.environment = std::move(overrides.variables); return true; }
    }
    overrides.variables.push_back(*composed);
    issue = overrides.issue();
    if (!issue.empty()) return false;
    command.environment = std::move(overrides.variables);
    return true;
  }

}
