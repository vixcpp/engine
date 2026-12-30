#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
namespace fs = std::filesystem;
namespace n = vix::engine::native;
using namespace vix::engine;
namespace
{
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
  const std::string manifest = R"(format=2
[project]
name="platform-sources"
c-standard="c11"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
[[targets.source-groups]]
sources=["value.c"]
when={os=["linux","android","macos","wasi"]}
[[targets.source-groups]]
sources=["unavailable-windows.cpp"]
when={os=["windows"]}
[[targets]]
name="c-only"
kind="executable"
default-build=false
[[targets.source-groups]]
sources=["c-main.c"]
when={os=["linux"]}
[[targets.source-groups]]
sources=["missing-other.c"]
when={os=["windows","macos","android","wasi"]}
[[targets]]
name="negative"
kind="executable"
default-build=false
[[targets.source-groups]]
sources=["negative.cpp"]
when={os=["linux"]}
[[targets.source-groups]]
sources=["missing-negative.cpp"]
when={os=["windows"]}
[[tests]]
name="negative"
kind="compile-fail"
target="negative"
expected-diagnostic="source_group_negative"
)";
  void model()
  {
    const auto parsed = n::parse_native_manifest_text(manifest);
    require(parsed.valid() && n::validate_native_project(*parsed.value).valid(), "platform source declarations rejected");
    const auto &target = parsed.value->targets.front();
    const auto linuxSources = n::select_native_sources(target, {n::NativeOperatingSystem::linux_, n::NativeArchitecture::x86_64});
    require(linuxSources.valid() && linuxSources.sources == std::vector<std::string>{"main.cpp", "value.c"}, "Linux source order changed");
    const auto windows = n::select_native_sources(target, {n::NativeOperatingSystem::windows, n::NativeArchitecture::aarch64});
    require(windows.valid() && windows.sources == std::vector<std::string>{"main.cpp", "unavailable-windows.cpp"}, "explicit Windows source selection failed");
    for (const auto identity : {"x86_64-linux-gnu", "aarch64-macos", "aarch64-android", "wasm32-wasi", "x86_64-windows-msvc", "riscv64-linux-gnu"})
    {
      const auto platform = n::native_source_platform_from_identity(identity);
      require(platform.operatingSystem && platform.architecture, "canonical platform identity was lost");
      require(n::select_native_sources(target, platform).valid(), "known target facts were rejected");
    }
    require(!n::native_source_platform_from_identity("unknown-unrecognized").operatingSystem, "unknown platform silently became Linux");
    const auto host = n::native_host_source_platform();
#if defined(__ANDROID__)
    require(host.operatingSystem == n::NativeOperatingSystem::android, "Android classified as Linux");
#elif defined(__wasi__)
    require(host.operatingSystem == n::NativeOperatingSystem::wasi, "WASI host not identified");
#endif
    (void)host;
    auto oversized = target; oversized.sourceGroups.resize(257, target.sourceGroups.front());
    const auto limited = n::select_native_sources(oversized, {n::NativeOperatingSystem::linux_, n::NativeArchitecture::x86_64});
    require(!limited.valid() && limited.issues.front().find("256") != std::string::npos, "source group count limit was ignored");
    auto conditional = target;
    conditional.sourceGroups = {{{"arm.cpp"}, {n::NativeOperatingSystem::linux_}, {n::NativeArchitecture::aarch64}}};
    require(!n::select_native_sources(conditional, {n::NativeOperatingSystem::linux_, {}}).valid(), "unknown required architecture guessed");
    require(n::select_native_sources(conditional, {n::NativeOperatingSystem::windows, {}}).sources.size() == 1,
        "known OS exclusion demanded an irrelevant architecture");
    auto project = *parsed.value;
    project.targets.front().sourceGroups.front().sources = {"main.cpp"};
    const auto duplicate = n::validate_native_project(project);
    require(!duplicate.valid() && std::any_of(duplicate.issues.begin(), duplicate.issues.end(), [](const auto &issue) {
      return issue.code == n::ProjectValidationCode::duplicate_source;
    }), "conditional duplicate of unconditional input accepted");
    project = *parsed.value;
    project.targets.front().sourceGroups.push_back({{"value.c"}, {n::NativeOperatingSystem::linux_}, {n::NativeArchitecture::x86_64}});
    const auto overlap = n::validate_native_project(project);
    require(!overlap.valid() && std::any_of(overlap.issues.begin(), overlap.issues.end(), [](const auto &issue) {
      return issue.code == n::ProjectValidationCode::duplicate_source;
    }), "overlapping source declarations accepted");
    project = *parsed.value;
    project.targets.front().sourceGroups[1].sources = {"value.c"};
    require(n::validate_native_project(project).valid(), "mutually exclusive reuse of a logical source rejected");
    auto invalid = manifest;
    invalid.insert(invalid.find("when={"), "unsupported=true\n");
    const auto unknown = n::parse_native_manifest_text(invalid);
    require(!unknown.valid() && unknown.issues.front().code == n::ParseErrorCode::unknown_field && unknown.issues.front().location,
        "unknown source-group field lost its location");
    invalid = manifest; invalid.replace(invalid.find("\"linux\""), 7, "\"linus\"");
    const auto unknownOS = n::parse_native_manifest_text(invalid);
    require(!unknownOS.valid() && unknownOS.issues.front().code == n::ParseErrorCode::invalid_value &&
        unknownOS.issues.front().fieldPath.find("when.os") != std::string::npos, "unknown OS did not retain its expected diagnostic");
    invalid = manifest; invalid.replace(invalid.find("format=2"), 8, "format=1");
    invalid.erase(invalid.find("c-standard=\"c11\"\n"), std::string{"c-standard=\"c11\"\n"}.size());
    const auto legacy = n::parse_native_manifest_text(invalid);
    require(!legacy.valid() && legacy.issues.front().fieldPath == "targets[0].source-groups" &&
        legacy.issues.front().code == n::ParseErrorCode::unknown_field, "format-1 manifest accepted source groups");
    project = *parsed.value; project.targets.back().sourceGroups.front().sources.push_back("second.cpp");
    const auto multiple = n::validate_native_project(project);
    require(!multiple.valid() && std::any_of(multiple.issues.begin(), multiple.issues.end(), [](const auto &issue) {
      return issue.code == n::ProjectValidationCode::invalid_test;
    }), "compile-fail accepted multiple active translation units");
  }
#ifdef VIX_ENGINE_TEST_COMPILER
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix-source-selection-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = candidate; return; }
      }
      throw std::runtime_error("cannot create isolated source-selection fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
    Root(const Root &) = delete; Root &operator=(const Root &) = delete;
  };
  void write(const fs::path &path, std::string_view value)
  { fs::create_directories(path.parent_path()); std::ofstream out(path, std::ios::binary); out.write(value.data(), static_cast<std::streamsize>(value.size())); require(out.good(), "fixture write failed"); }
  void check(const NativeBuildResult &result)
  { if (!result.success()) { std::cerr << result.diagnostic << '\n'; for (const auto &task : result.execution.taskResults) std::cerr << task.output; } require(result.success(), "conditional native build failed"); }
  void run(const NativeBuildResult &result, std::string_view target, int value)
  {
    const auto found = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(), [&](const auto &artifact) { return artifact.target == target; });
    require(found != result.plan.artifacts.end(), "expected executable was not published");
    process::Command command; command.argv = {found->path.string()};
    const auto executed = process::execute(command);
    require(executed.started && executed.exitCode == value, "artifact does not correspond to selected source content");
  }
  void live(const fs::path &root)
  {
    write(root / "vix.toml", manifest);
    write(root / "main.cpp", "extern \"C\" int value(void); int main(){return value();}\n");
    write(root / "value.c", "int value(void){return 41;}\n");
    write(root / "c-main.c", "int main(void){return 53;}\n");
    write(root / "negative.cpp", "static_assert(false,\"source_group_negative\");\n");
    NativeBuildRequest request; request.projectRoot = root; request.profile = "release";
    request.jobs = 1;
    request.compiler = VIX_ENGINE_TEST_COMPILER; request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
    Engine engine;
    const auto initial = engine.build(request); check(initial); run(initial, "app", 41);
    require(initial.execution.tasksRun == 3, "mixed source groups did not produce two objects and one executable");
    const auto warm = engine.build(request); check(warm); require(warm.plan.tasks.empty(), "unchanged source groups started work");
    const auto date = fs::last_write_time(root / "value.c");
    for (const auto value : {42, 41})
    {
      write(root / "value.c", "int value(void){return " + std::to_string(value) + ";}\n");
      fs::last_write_time(root / "value.c", date);
      const auto updated = engine.build(request); check(updated); run(updated, "app", value);
      if (value == 41) require(updated.execution.tasksRun == 1, "cached conditional input recompiled or failed to relink");
    }
    request.target = "c-only"; request.compiler = "/vix-cxx-must-not-be-used";
    const auto c = engine.build(request); check(c); run(c, "c-only", 53);
    request.target.reset(); request.compiler = VIX_ENGINE_TEST_COMPILER;
    const auto negative = engine.check_native_compile_test(request, "negative"); check(negative);
    require(negative.execution.tasksRun == 1 && negative.plan.artifacts.empty(), "conditional compile-fail did not select one source");
    const auto windowsPlatform = n::native_source_platform_from_identity("x86_64-windows-msvc");
    const auto missing = n::validate_native_project_paths(initial.project, root, true, &windowsPlatform);
    require(!missing.valid() && std::any_of(missing.issues.begin(), missing.issues.end(), [](const auto &issue) {
      return issue.code == n::ProjectValidationCode::invalid_path && issue.message.find("source file does not exist") != std::string::npos;
    }), "unavailable Windows input was not reported as a missing source");
    const auto member = root / "member";
    fs::create_directory(member);
    for (const auto *name : {"vix.toml", "main.cpp", "value.c", "c-main.c", "negative.cpp"}) fs::rename(root / name, member / name);
    write(root / "vix.toml", "format=2\n[project]\nname=\"source-workspace\"\n[[workspace.members]]\nname=\"member\"\npath=\"member\"\n");
    const auto workspace = engine.build(request); check(workspace); run(workspace, "member::app", 41);
    const auto workspaceWarm = engine.build(request); check(workspaceWarm); require(workspaceWarm.plan.tasks.empty(), "workspace source groups did not become current");
  }
  void library(const fs::path &root, std::string_view kind)
  {
    write(root / "vix.toml", "format=2\n[project]\nname=\"conditional-library\"\nc-standard=\"c11\"\n"
        "[[targets]]\nname=\"core\"\nkind=\"" + std::string{kind} + "\"\n"
        "[[targets.source-groups]]\nsources=[\"core.c\"]\nwhen={os=[\"linux\"]}\n"
        "[[targets.source-groups]]\nsources=[\"missing-windows.c\"]\nwhen={os=[\"windows\"]}\n"
        "[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\nuses={private=[\"core\"]}\n");
    write(root / "core.c", "int libvalue(void){return 13;}\n");
    write(root / "main.cpp", "extern \"C\" int libvalue(void); int main(){return libvalue();}\n");
    NativeBuildRequest request; request.projectRoot = root; request.profile = "release";
    request.jobs = 1;
    request.compiler = VIX_ENGINE_TEST_COMPILER; request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
    const auto initial = Engine{}.build(request); check(initial); run(initial, "app", 13);
    const auto date = fs::last_write_time(root / "core.c");
    for (const auto value : {14, 13})
    {
      write(root / "core.c", "int libvalue(void){return " + std::to_string(value) + ";}\n");
      fs::last_write_time(root / "core.c", date);
      const auto updated = Engine{}.build(request); check(updated); run(updated, "app", value);
      if (value == 13)
        require(std::none_of(updated.plan.tasks.begin(), updated.plan.tasks.end(), [](const auto &task) {
          return task.kind == BuildTaskKind::Compile;
        }), "returning to a cached conditional library recompiled its objects");
    }
    const auto warm = Engine{}.build(request); check(warm);
    require(warm.plan.tasks.empty(), "unchanged conditional library compiled, archived or linked again");
  }
#endif
}
int main()
{
  model();
#ifdef VIX_ENGINE_TEST_COMPILER
  Root root; live(root.path);
  library(root.path / "static", "static");
  library(root.path / "shared", "shared");
#endif
}
