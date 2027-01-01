#include <vix/engine/NativeHostEnvironment.hpp>
#include "../src/WindowsDeveloperEnvironment.hpp"
#include "../src/CompilerToolQueryDirectory.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <vix/env/GetOr.hpp>
#include <fstream>
#include <iterator>
#include <iostream>
#include <stdexcept>

namespace n = vix::engine::native;
namespace d = n::detail;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
}

int main(int argc, char **argv)
try
{
#ifndef _WIN32
  namespace fs = std::filesystem;
  const fs::path self = fs::absolute(argv[0]);
  const auto fixtureCase = vix::env::get_or("VIX_HOSTENV_FIXTURE_CASE");
  if (self.filename() == "vswhere.exe")
  {
    require(argc == 9 && std::string{argv[1]} == "-latest" && std::string{argv[8]} == "-utf8",
        "locator command changed its fixed argument contract");
    if (fixtureCase == "locator-failure") return 23;
    if (fixtureCase == "empty") { std::cout << "[]"; return 0; }
    const fs::path instance = fs::path{vix::env::get_or("ProgramFiles")} / "installed tools";
    std::cout << nlohmann::json::array({{{"installationPath", instance.string()}, {"instanceId", "fixture_01"},
        {"isComplete", true}, {"isLaunchable", true}}}).dump();
    return 0;
  }
  if (self.filename() == "powershell.exe")
  {
    const std::string input{std::istreambuf_iterator<char>{std::cin}, std::istreambuf_iterator<char>{}};
    require(input.find("Enter-VsDevShell") != std::string::npos &&
        !vix::env::get_or("VIX_DEVSHELL_MODULE").empty(), "developer command did not receive its fixed stdin/data");
    if (fixtureCase == "setup-failure") return 24;
    if (fixtureCase == "malformed") { std::cout << "untrusted arbitrary output"; return 0; }
    std::cout << R"({"format":1,"variables":[["PATH","fixture-tools"],["INCLUDE","fixture-headers"],["LIB","fixture-libraries"]]})";
    return 0;
  }
  if (argc == 2 && std::string{argv[1]} == "--resolve-fixture")
  {
    const auto selected = d::resolve_windows_developer_environment(fs::path{vix::env::get_or("ProgramFiles")},
        {}, {}, n::NativeSourcePlatform{n::NativeOperatingSystem::windows, n::NativeArchitecture::x86_64});
    if (fixtureCase == "empty") require(selected.valid() && !selected.environment, "empty provider inventory changed selection");
    else if (fixtureCase == "ok") require(selected.valid() && selected.environment &&
        selected.environment->value("INCLUDE") == "fixture-headers", "installed environment was not returned as owned data");
    else require(!selected.valid() && !selected.environment &&
        selected.issue.find("untrusted arbitrary output") == std::string::npos, "invalid provider evidence was accepted or leaked");
    return 0;
  }
#else
  (void)argc; (void)argv;
#endif
  d::CompilerToolQueryDirectory temporary;
  require(!temporary.path.empty(), "cannot claim isolated host environment fixture");
  const auto module = temporary.path / std::filesystem::path{u8"Microsoft tools % & ! \u03bb.dll"};
  const auto shell = temporary.path / "powershell.exe";
  const auto text = [](const std::filesystem::path &path) {
    const auto bytes = path.u8string(); return std::string{bytes.begin(), bytes.end()};
  };
  const auto command = d::windows_developer_command(shell, module, "instance_01", "x86_64", temporary.path);
  require(command.issue.empty() && command.command.argv == std::vector<std::string>{
      text(shell), "-NoLogo", "-NoProfile", "-NonInteractive", "-Command", "-"}, "developer command altered literal process arguments");
  require(command.input.find("Microsoft tools") == std::string::npos && command.input.find("instance_01") == std::string::npos &&
      command.command.environment[0].second == text(module),
      "SDK locations or identifiers were interpolated into executable script text");
  require(command.command.environment[2].second == "-no_logo -arch=amd64 -host_arch=amd64", "native host/target roles were mixed");
  const auto arm = d::windows_developer_command(shell, module, "instance_01", "aarch64", temporary.path);
  require(arm.issue.empty() && arm.command.environment[2].second == "-no_logo -arch=arm64 -host_arch=arm64",
      "ARM64 developer request silently selected another host architecture");
  require(!d::windows_developer_command(shell, module, "instance;untrusted", "x86_64", temporary.path).issue.empty() &&
      !d::windows_developer_command(shell, module, "instance", "wasm32", temporary.path).issue.empty(),
      "invalid developer selection entered the process protocol");
  require(command.input.find("ExecutionPolicy") == std::string::npos && command.input.find("Bypass") == std::string::npos &&
      command.input.find("GetEnvironmentVariables") == std::string::npos && command.input.find("VIX_DEVSHELL_MODULE") != std::string::npos,
      "developer preparation changed policy or dumped the full inherited environment");
  const nlohmann::json fixture{{"format", 1}, {"variables", nlohmann::json::array({
      {"path", "C:/Microsoft tools"}, {"INCLUDE", "C:/headers"}, {"LIB", "C:/libraries"}, {"CL", ""}})}};
  const auto parsed = d::parse_windows_developer_environment(fixture.dump());
  require(parsed.valid() && parsed.environment && parsed.environment->value("PATH") == "C:/Microsoft tools" &&
      parsed.environment->value("CL") == "", "owned developer environment lost empty values or canonical keys");
  for (const auto &bytes : {std::string{}, std::string{"[]"}, std::string{"{\"format\":1,\"format\":1,\"variables\":[]}"},
      std::string{"{\"format\":2,\"variables\":[]}"}, std::string{"{\"format\":1,\"variables\":[],\"unknown\":true}"},
      std::string(1024 * 1024 + 1, 'x')})
    require(!d::parse_windows_developer_environment(bytes).valid(), "malformed/excessive developer protocol was accepted");
  auto changed = fixture;
  changed["variables"].push_back({"PATH", "duplicate"});
  require(!d::parse_windows_developer_environment(changed.dump()).valid(), "case-equivalent environment duplicate was accepted");
  changed = fixture; changed["variables"].push_back({"API_TOKEN", "must-not-be-captured"});
  const auto secret = d::parse_windows_developer_environment(changed.dump());
  require(!secret.valid() && secret.issue.find("must-not-be-captured") == std::string::npos,
      "unknown environment values escaped the finite protocol");
  changed = fixture; changed["variables"][0][1] = std::string{"bad\0path", 8};
  require(!d::parse_windows_developer_environment(changed.dump()).valid(), "NUL environment value was accepted");
  changed = fixture; changed["variables"].erase(changed["variables"].begin() + 1);
  require(!d::parse_windows_developer_environment(changed.dump()).valid(), "missing SDK include paths were certified");
#ifndef _WIN32
  const auto inherited = n::resolve_native_host_environment(temporary.path);
  require(inherited.valid() && !inherited.environment, "non-Windows host environment was changed");
#endif
#ifndef _WIN32
  const auto provider = temporary.path / "Program Files fixture";
  const auto locator = provider / "Microsoft Visual Studio/Installer/vswhere.exe";
  const auto instanceModule = provider / "installed tools/Common7/Tools/Microsoft.VisualStudio.DevShell.dll";
  const auto fixtureShell = temporary.path / "Windows fixture/System32/WindowsPowerShell/v1.0/powershell.exe";
  fs::create_directories(locator.parent_path()); fs::create_directories(instanceModule.parent_path());
  fs::create_directories(fixtureShell.parent_path());
  fs::copy_file(self, locator); fs::copy_file(self, fixtureShell);
  { std::ofstream file(instanceModule); file << "fixture binary module placeholder"; }
  for (const auto *scenario : {"ok", "empty", "locator-failure", "setup-failure", "malformed"})
  {
    vix::engine::process::Command child;
    child.argv = {self.string(), "--resolve-fixture"}; child.workingDirectory = provider;
    child.inheritEnvironment = false;
    child.environment = {{"PATH", ""}, {"ProgramFiles", provider.string()},
        {"SystemRoot", (temporary.path / "Windows fixture").string()}, {"VIX_HOSTENV_FIXTURE_CASE", scenario}};
    const auto result = vix::engine::process::observe(child);
    if (result.exitCode != 0) std::cerr << result.stderrEvidence << '\n';
    require(result.started && result.exitCode == 0 && result.evidenceComplete,
        "installed provider orchestration fixture failed");
  }
#endif
  std::cout << "Finite Windows developer protocol and literal command construction PASS; Windows SDK execution NOT RUN\n";
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
