#include <vix/engine/NativeHostEnvironment.hpp>
#include <vix/engine/NativePlatform.hpp>
#include "WindowsDeveloperEnvironment.hpp"
#include "NativeEnvironmentValue.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <set>
#include <stdexcept>

namespace vix::engine::native
{
  namespace fs = std::filesystem;
  namespace
  {
    constexpr std::size_t protocolBudget = 1024 * 1024;
    std::string path_text(const fs::path &path)
    { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }
    std::string ascii_key(std::string value)
    { for (auto &byte : value) if (byte >= 'a' && byte <= 'z') byte = static_cast<char>(byte - 'a' + 'A'); return value; }
    nlohmann::json bounded_json(std::string_view bytes)
    {
      if (bytes.size() > protocolBudget) throw std::runtime_error("developer environment exceeds its byte budget");
      std::vector<std::set<std::string>> objects;
      return nlohmann::json::parse(bytes, [&](int depth, nlohmann::json::parse_event_t event, nlohmann::json &value) {
        if (depth > 8) throw std::runtime_error("developer environment exceeds its nesting budget");
        if (event == nlohmann::json::parse_event_t::object_start) objects.emplace_back();
        else if (event == nlohmann::json::parse_event_t::key)
        {
          if (objects.empty() || !objects.back().insert(value.get<std::string>()).second)
            throw std::runtime_error("developer environment has a duplicate field");
        }
        else if (event == nlohmann::json::parse_event_t::object_end) objects.pop_back();
        return true;
      });
    }
  }

  detail::WindowsDeveloperCommand detail::windows_developer_command(const fs::path &powershell,
      const fs::path &module, std::string_view instance, std::string_view architecture, const fs::path &workingDirectory)
  {
    WindowsDeveloperCommand result;
    if (!powershell.is_absolute() || !module.is_absolute() || !workingDirectory.is_absolute() ||
        instance.empty() || instance.size() > 128 || !std::all_of(instance.begin(), instance.end(), [](unsigned char byte) {
          return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') || byte == '-' || byte == '_'; }) ||
        (architecture != "x86_64" && architecture != "aarch64"))
    { result.issue = "unsupported Microsoft developer environment selection"; return result; }
    const auto arch = architecture == "x86_64" ? "amd64" : "arm64";
    result.command.argv = {path_text(powershell), "-NoLogo", "-NoProfile", "-NonInteractive", "-Command", "-"};
    result.command.workingDirectory = workingDirectory; result.command.mergeStdErr = false;
    result.command.environment = {{"VIX_DEVSHELL_MODULE", path_text(module)}, {"VIX_DEVSHELL_INSTANCE", std::string{instance}},
        {"VIX_DEVSHELL_ARGUMENTS", std::string{"-no_logo -arch="} + arch + " -host_arch=" + arch}};
    // A fixed stdin program avoids cmd.exe quoting, argument interpolation and
    // execution-policy overrides. Only the installed vendor binary module is
    // imported; paths/identifiers remain environment data, never script text.
    result.input = "$ErrorActionPreference='Stop'\n[Console]::OutputEncoding=[System.Text.UTF8Encoding]::new($false)\n"
        "Import-Module -Assembly ([Reflection.Assembly]::LoadFrom($env:VIX_DEVSHELL_MODULE)) 1>$null 3>$null 4>$null 5>$null 6>$null\n"
        "Enter-VsDevShell -InstanceId $env:VIX_DEVSHELL_INSTANCE -SkipAutomaticLocation -DevCmdArguments $env:VIX_DEVSHELL_ARGUMENTS 1>$null 3>$null 4>$null 5>$null 6>$null\n"
        "$vars=@()\nforeach($key in @(";
    for (std::size_t index = 0; index < windows_developer_environment_keys.size(); ++index)
    { if (index) result.input += ','; result.input += "'" + std::string{windows_developer_environment_keys[index]} + "'"; }
    result.input += ")) { $value=[Environment]::GetEnvironmentVariable($key); if($null -ne $value){$vars+=,@($key,$value)} }\n\n"
        "@{format=1;variables=$vars}|ConvertTo-Json -Depth 4 -Compress\n\n";
    return result;
  }

  NativeHostEnvironmentResolution detail::parse_windows_developer_environment(std::string_view bytes)
  try
  {
    const auto data = bounded_json(bytes);
    if (!data.is_object() || data.size() != 2 || !data.contains("format") || !data["format"].is_number_integer() ||
        data["format"] != 1 || !data.contains("variables") || !data["variables"].is_array() || data["variables"].size() > 256)
      return {{}, "unsupported Microsoft developer environment protocol", false};
    NativeToolchainEnvironment environment;
    std::set<std::string> names;
    for (const auto &pair : data["variables"])
    {
      if (!pair.is_array() || pair.size() != 2 || !pair[0].is_string() || !pair[1].is_string())
        return {{}, "malformed Microsoft developer environment entry", false};
      const auto name = pair[0].get<std::string>();
      const auto known = std::find_if(windows_developer_environment_keys.begin(), windows_developer_environment_keys.end(),
          [&](const char *key) { return ascii_key(key) == ascii_key(name); });
      if (known == windows_developer_environment_keys.end() || !names.insert(ascii_key(name)).second)
        return {{}, "unexpected or duplicate Microsoft developer environment variable", false};
      environment.variables.emplace_back(*known, pair[1].get<std::string>());
    }
    if (const auto issue = environment.issue(); !issue.empty()) return {{}, issue, false};
    for (const auto *required : {"PATH", "INCLUDE", "LIB"})
      if (environment.value(required).value_or("").empty()) return {{}, "Microsoft developer environment lacks required tool/SDK paths", false};
    return {std::move(environment), {}, false};
  }
  catch (const std::exception &)
  { return {{}, "Microsoft developer environment evidence is malformed, excessive or incomplete", false}; }

  NativeHostEnvironmentResolution detail::resolve_windows_developer_environment(const fs::path &workingDirectory,
      std::string_view compiler, std::string_view cCompiler, const NativeSourcePlatform &host,
      const process::ObservationOptions *observation)
  {
    try
    {
      const auto requested = [](std::string_view selected, const char *variable) {
        return selected.empty() ? native_environment_value(nullptr, variable).value_or("") : std::string{selected};
      };
      for (const auto &selected : {requested(compiler, "CXX"), requested(cCompiler, "CC")})
        if (!selected.empty() && ascii_key(selected) != "CL" && ascii_key(selected) != "CL.EXE") return {};
      for (const auto *configured : {"INCLUDE", "LIB", "LIBPATH", "VSCMD_VER", "VSINSTALLDIR", "VCToolsInstallDir"})
        if (!native_environment_value(nullptr, configured).value_or("").empty()) return {};
      const auto root = fs::absolute(workingDirectory).lexically_normal();
      std::error_code rootError;
      if (!fs::is_directory(root, rootError) || rootError) return {};
      if (resolve_native_environment_tool("CXX", "cl", root, nullptr)) return {};
      process::ObservationOptions options = observation ? *observation : process::ObservationOptions{};
      options.retainedBytes = protocolBudget + 1; options.sink = {}; options.inheritOutput = false;
      options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
      if (options.timeout.count() == 0) options.timeout = std::chrono::seconds{30};
      options.standardInput = std::string_view{};
      if (options.stopRequested && options.stopRequested->load()) return {{}, {}, true};
      std::optional<fs::path> locator;
      for (const auto *variable : {"ProgramFiles(x86)", "ProgramFiles"})
        if (const auto directory = native_environment_value(nullptr, variable); directory && !directory->empty())
          if (auto candidate = resolve_native_executable(detail::native_environment_path(*directory) /
              "Microsoft Visual Studio/Installer/vswhere.exe", root, nullptr)) { locator = std::move(candidate); break; }
      if (!locator) return {};
      if (!host.architecture || (*host.architecture != NativeArchitecture::x86_64 && *host.architecture != NativeArchitecture::aarch64))
        return {{}, "unsupported Microsoft developer host architecture", false};
      const auto component = *host.architecture == NativeArchitecture::aarch64 ?
          "Microsoft.VisualStudio.Component.VC.Tools.ARM64" : "Microsoft.VisualStudio.Component.VC.Tools.x86.x64";
      process::Command query;
      query.argv = {path_text(*locator), "-latest", "-products", "*", "-requires", component, "-format", "json", "-utf8"};
      query.workingDirectory = root; query.mergeStdErr = false;
      const auto found = process::observe(query, options);
      if (found.interrupted) return {{}, {}, true};
      if (!found.started || found.exitCode != 0 || !found.captureComplete || !found.evidenceComplete || found.timedOut)
        return {{}, "installed Microsoft toolchain instances could not be observed", false};
      const auto instances = bounded_json(found.stdoutEvidence);
      if (!instances.is_array() || instances.size() > 1) return {{}, "invalid Microsoft installation locator evidence", false};
      if (instances.empty()) return {};
      const auto &instance = instances.front();
      if (!instance.is_object() || !instance.contains("installationPath") || !instance["installationPath"].is_string() ||
          !instance.contains("instanceId") || !instance["instanceId"].is_string() || !instance.value("isComplete", false) ||
          !instance.value("isLaunchable", false)) return {{}, "Microsoft installation is incomplete or unavailable", false};
      const auto install = fs::canonical(detail::native_environment_path(instance["installationPath"].get<std::string>()));
      std::optional<fs::path> module;
      for (const auto *relative : {"Common7/Tools/Microsoft.VisualStudio.DevShell.dll", "Common7/Tools/vsdevshell/Microsoft.VisualStudio.DevShell.dll"})
      {
        std::error_code error;
        const auto candidate = fs::canonical(install / relative, error);
        if (!error && fs::is_regular_file(candidate) && !candidate.lexically_relative(install).empty() &&
            *candidate.lexically_relative(install).begin() != "..") { module = candidate; break; }
      }
      const auto system = native_environment_value(nullptr, "SystemRoot");
      const auto shell = system ? resolve_native_executable(detail::native_environment_path(*system) /
          "System32/WindowsPowerShell/v1.0/powershell.exe", root, nullptr) : std::nullopt;
      if (!module || !shell) return {{}, "installed Microsoft developer environment components are unavailable", false};
      auto setup = detail::windows_developer_command(*shell, *module, instance["instanceId"].get<std::string>(),
          *host.architecture == NativeArchitecture::aarch64 ? "aarch64" : "x86_64", root);
      if (!setup.issue.empty()) return {{}, setup.issue, false};
      options.standardInput = setup.input;
      const auto captured = process::observe(setup.command, options);
      if (captured.interrupted) return {{}, {}, true};
      if (!captured.started || captured.exitCode != 0 || !captured.inputComplete || !captured.captureComplete ||
          !captured.evidenceComplete || captured.timedOut)
        return {{}, "Microsoft developer environment initialization failed; existing provider policy and permissions remain unchanged", false};
      return detail::parse_windows_developer_environment(captured.stdoutEvidence);
    }
    catch (const std::exception &)
    { return {{}, "installed Microsoft developer environment could not be resolved", false}; }
  }

  NativeHostEnvironmentResolution resolve_native_host_environment(const fs::path &workingDirectory,
      std::string_view compiler, std::string_view cCompiler, const process::ObservationOptions *observation)
  {
#ifdef _WIN32
    return detail::resolve_windows_developer_environment(workingDirectory, compiler, cCompiler,
        native_host_source_platform(), observation);
#else
    (void)workingDirectory; (void)compiler; (void)cCompiler; (void)observation;
    return {};
#endif
  }
}
