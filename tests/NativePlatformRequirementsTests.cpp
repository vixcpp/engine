#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/Process.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace n = vix::engine::native;
namespace
{
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix platform requirements " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim isolated platform requirements fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &file, std::string_view value)
  { fs::create_directories(file.parent_path()); std::ofstream stream(file, std::ios::binary); stream << value; require(stream.good(), "fixture write failed"); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    { std::cerr << result.diagnostic << '\n'; for (const auto &task : result.execution.taskResults) std::cerr << task.output; }
    require(result.success(), "platform usage build failed");
  }
  void run(const NativeBuildResult &built, int expected)
  {
    const auto artifact = std::find_if(built.plan.artifacts.begin(), built.plan.artifacts.end(), [](const auto &value) { return value.target == "app"; });
    require(artifact != built.plan.artifacts.end(), "consumer artifact is missing");
    process::Command command; command.argv = {artifact->path.string()};
    const auto result = process::execute(command);
    require(result.started && result.exitCode == expected, "conditional consumer has stale or incorrect behavior");
  }
  constexpr std::string_view declaration = R"(format=2
[project]
name="platform-contract"
[[targets]]
name="api"
kind="interface"
[[targets.platform-requirements]]
when={os=["linux"]}
includes={interface=["linux include"]}
definitions={interface=["PLATFORM_VALUE=41"]}
system={interface=["threads","math"]}
compile={interface={rtti=true}}
[[targets.platform-requirements]]
when={os=["windows"],architecture=["aarch64","x86_64"]}
includes={interface=["windows include"]}
definitions={interface=["WINDOWS_ONLY=1","_WIN32_WINNT=0x0600"]}
system={interface=["ws2_32","crypt32","advapi32"]}
compile={interface={rtti=false}}
[[targets]]
name="core"
kind="static"
sources=["core.cpp"]
uses={public=["api"]}
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["core"]}
)";
}
int main()
{
  const auto parsed = n::parse_native_manifest_text(declaration, "virtual-platform.toml");
  require(parsed.valid() && n::validate_native_project(*parsed.value).valid(), "valid platform requirements were rejected");
  const auto &api = parsed.value->targets.front();
  const auto linuxTarget = n::select_native_requirements(api, {n::NativeOperatingSystem::linux_, n::NativeArchitecture::x86_64});
  require(linuxTarget.valid() && linuxTarget.target->platformRequirements.empty() && linuxTarget.target->definitions.size() == 1 &&
      linuxTarget.target->systemRequirements.size() == 2 && linuxTarget.target->compileRequirements.front().options.rtti == true,
      "Linux projection selected another platform or retained unresolved requirements");
  const auto windowsTarget = n::select_native_requirements(api, {n::NativeOperatingSystem::windows, n::NativeArchitecture::aarch64});
  require(windowsTarget.valid() && windowsTarget.target->systemRequirements.size() == 3 &&
      windowsTarget.target->systemRequirements.front().kind == n::SystemRequirementKind::windows_sockets &&
      windowsTarget.target->compileRequirements.front().options.rtti == false,
      "explicit Windows facts did not select its typed declarations");
  const auto unknown = n::select_native_requirements(api, {});
  require(!unknown.valid() && unknown.issues.front().find("platform facts") != std::string::npos,
      "unknown platform facts were silently replaced by host facts");
  const auto mismatch = n::select_native_requirements(api, {n::NativeOperatingSystem::macos, std::nullopt});
  require(mismatch.valid() && mismatch.target->includes.empty(), "known mismatch did not exclude a group with an unknown second axis");
  require(api.platformRequirements.size() == 2 && api.definitions.empty(), "owned projection modified the declaration");
  auto invalid = api;
  invalid.platformRequirements.back().definitions.front().values = {"-DUNSAFE=1"};
  require(!n::select_native_requirements(invalid, {n::NativeOperatingSystem::linux_, n::NativeArchitecture::x86_64}).valid(),
      "inactive invalid definitions bypassed semantic validation");
  invalid = api;
  n::NativeCompileOptions contradictory; contradictory.rtti = false;
  invalid.compileRequirements = {{n::UsageVisibility::interface_, contradictory}};
  const auto conflict = n::select_native_requirements(invalid, {n::NativeOperatingSystem::linux_, n::NativeArchitecture::x86_64});
  require(!conflict.valid() && conflict.issues.front().find("contradictory") != std::string::npos,
      "overlapping requirements silently overrode one another");
  for (const auto group : {"when={os=['unknown']}\ndefinitions={interface=['X']}",
      "when={os=['linux']}\ncommand='hidden execution'", "when={}\ndefinitions={interface=['X']}",
      "when={os=['linux']}\nsystem={interface=['opaque-library']}", "when={os=['linux']}\ncompile={interface={rtti=1}}",
      "when={os=['linux']}"})
  {
    const auto result = n::parse_native_manifest_text(std::string{"format=2\n[project]\nname='invalid'\n[[targets]]\nname='api'\nkind='interface'\n[[targets.platform-requirements]]\n"} + group);
    require(!result.valid() && !result.issues.empty() && result.issues.front().fieldPath.find("platform-requirements") != std::string::npos,
        "malformed platform requirement did not identify its field");
  }
  auto format1 = *parsed.value; format1.format = 1;
  require(!n::validate_native_project(format1).valid(), "format 1 accepted format-2 requirements");
  auto traversal = *parsed.value; traversal.targets.front().platformRequirements.back().includes.front().paths = {"../escape"};
  require(!n::validate_native_project(traversal).valid(), "inactive include traversal bypassed lexical validation");

  Root workspace;
  const auto member = workspace.path / "library member";
  write(workspace.path / "vix.toml", R"(format=2
[project]
name="workspace"
[workspace]
members=[{name="lib",path="library member"}]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
local-uses=[{member="lib",target="core",visibility="private"}]
)" );
  write(workspace.path / "main.cpp", "#include <platform.hpp>\n#ifdef WINDOWS_ONLY\n#error wrong_platform\n#endif\nint answer();int main(){return answer()==PLATFORM_VALUE?PLATFORM_VALUE:99;}\n");
  write(member / "linux include/platform.hpp", "#pragma once\n#ifndef PLATFORM_VALUE\n#error missing_public_definition\n#endif\n");
  write(member / "core.cpp", "#include <platform.hpp>\nint answer(){return PLATFORM_VALUE;}\n");
  auto memberModel = std::string{declaration};
  memberModel.erase(memberModel.find("[[targets]]\nname=\"app\""));
  write(member / "vix.toml", memberModel);
  NativeBuildRequest request; request.jobs = 2; request.projectRoot = workspace.path; request.target = "app"; request.compiler = VIX_ENGINE_TEST_COMPILER;
  const Engine engine;
  const auto first = engine.build(request); check(first); run(first, 41);
  const auto warm = engine.build(request); check(warm);
  require(warm.execution.tasksRun == 0, "unchanged conditional requirements repeated native work");
  memberModel.replace(memberModel.find("PLATFORM_VALUE=41"), std::string{"PLATFORM_VALUE=41"}.size(), "PLATFORM_VALUE=42");
  write(member / "vix.toml", memberModel);
  const auto changed = engine.build(request); check(changed); run(changed, 42);
  memberModel.replace(memberModel.find("PLATFORM_VALUE=42"), std::string{"PLATFORM_VALUE=42"}.size(), "PLATFORM_VALUE=41");
  write(member / "vix.toml", memberModel);
  const auto restored = engine.build(request); check(restored); run(restored, 41);
  require(std::none_of(restored.plan.tasks.begin(), restored.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }),
      "returning conditional requirements recompiled valid cached objects");
  auto unsupported = *linuxTarget.target;
  unsupported.systemRequirements = {{n::UsageVisibility::interface_, n::SystemRequirementKind::windows_sockets}};
  n::NativeProject model; model.format = 2; model.name = "unsupported"; model.targets = {unsupported};
  request.projectRoot = member; request.target = "api"; request.sourceProject = model;
  const auto rejected = engine.build(request);
  require(!rejected.success() && rejected.execution.tasksRun == 0 && rejected.diagnostic.find("unsupported") != std::string::npos,
      "unsupported platform system capability was silently ignored");
  model.targets.front().systemRequirements = {{n::UsageVisibility::interface_, n::SystemRequirementKind::apple_framework, "Foundation"}};
  request.sourceProject = model;
  const auto wrongFrameworkPlatform = engine.build(request);
  require(!wrongFrameworkPlatform.success() && wrongFrameworkPlatform.execution.tasksRun == 0 &&
      wrongFrameworkPlatform.diagnostic.find("framework:Foundation") != std::string::npos &&
      wrongFrameworkPlatform.diagnostic.find("macOS") != std::string::npos,
      "a framework requirement on a Linux target was silently ignored or failed for an unrelated reason");
}
