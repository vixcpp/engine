#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeDependencyBuild.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeRuntime.hpp>
#include <vix/engine/ContentHash.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include <algorithm>
#include <atomic>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
namespace e = vix::engine;
namespace n = e::native;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
  void write(const fs::path &file, std::string_view bytes)
  {
    fs::create_directories(file.parent_path()); std::ofstream output(file, std::ios::binary); output << bytes;
    require(output.good(), "cannot write dependency build fixture");
  }
  void check(const e::NativeBuildResult &result)
  {
    if (!result.success())
    { std::cerr << result.diagnostic << '\n'; for (const auto &task : result.execution.taskResults) std::cerr << task.output; }
    require(result.success(), "dependency fixture build failed");
  }
  void check(const e::NativeDependencyPreparation &result)
  {
    if (!result.success())
    { std::cerr << result.diagnostic << '\n'; for (const auto &library : result.libraries) for (const auto &task : library.result.execution.taskResults) std::cerr << task.output; }
    require(result.success(), "dependency library preparation failed");
  }
  std::uint64_t tasks(const e::NativeDependencyPreparation &prepared)
  {
    std::uint64_t total = 0;
    for (const auto &library : prepared.libraries) total += library.result.execution.tasksRun + library.result.preparation.execution.tasksRun;
    return total;
  }
  fs::path program(const e::NativeBuildResult &result)
  {
    const auto found = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(), [](const auto &item) { return item.target == "app"; });
    require(found != result.plan.artifacts.end(), "consumer artifact is missing"); return found->path;
  }
  void run(const e::NativeBuildResult &result, int expected)
  {
    const auto path = program(result).generic_u8string(); e::process::Command command; command.argv = {std::string{path.begin(), path.end()}};
    std::string diagnostic;
    const auto artifact = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(), [](const auto &item) { return item.target == "app"; });
    require(artifact != result.plan.artifacts.end(), "runtime artifact missing");
    require(n::prepare_native_runtime_environment(command, n::native_host_source_platform().operatingSystem,
        artifact->runtimeLibraryDirectories, diagnostic), "cannot prepare fixture runtime");
    const auto ran = e::process::execute(command);
    require(ran.success() && ran.output == std::to_string(expected) + "\n", "consumer ran stale dependency contents");
  }
  void reuse(const fs::path &root, bool shared)
  {
    const auto bottom = root / "bottom"; const auto top = root / "top";
    const std::string kind = shared ? "shared" : "static";
    const std::string exports = shared ? "#ifdef _WIN32\n#define API __declspec(dllexport)\n#else\n#define API\n#endif\n" : "#define API\n";
    write(bottom / "vix.toml", "format=2\n[project]\nname='bottom'\n[[targets]]\nname='core'\nkind='" + kind + "'\noutput-name='bottom'\nsources=['core.cpp']\n");
    write(bottom / "value.hpp", "#define VALUE 41\n");
    const auto bottomSource = exports + "#ifdef ROOT_ONLY\n#error consumer options leaked into package\n#endif\n#include \"value.hpp\"\nextern \"C\" API int bottom(){return VALUE;}\n";
    write(bottom / "core.cpp", bottomSource);
    write(top / "vix.toml", "format=2\n[project]\nname='top'\n[[packages]]\nalias='bottom'\nsource='registry'\nregistry='vix'\npublisher='fixture'\nname='bottom'\nrequirement={exact='1.0.0'}\n[[targets]]\nname='core'\nkind='" + kind + "'\noutput-name='top'\nsources=['core.cpp']\n[[targets.package-uses]]\npackage='bottom'\ntarget='core'\nvisibility='private'\n");
    write(top / "core.cpp", exports + "extern \"C\" int bottom();extern \"C\" API int top(){return bottom()+1;}\n");
    const std::map<std::string, fs::path> state{{"bottom-provider", root / "compiled bottom"}, {"top-provider", root / "compiled top"}};
    e::Engine engine;
    const auto make = [&](const fs::path &consumer) {
      write(consumer / "vix.toml", "format=2\n[project]\nname='consumer'\n[[packages]]\nalias='top'\nsource='registry'\nregistry='vix'\npublisher='fixture'\nname='top'\nrequirement={exact='1.0.0'}\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\n[[targets.package-uses]]\npackage='top'\ntarget='core'\nvisibility='private'\n");
      write(consumer / "main.cpp", "#include <cstdio>\nextern \"C\" int top();int main(){std::printf(\"%d\\n\",top());}\n");
      const auto document = n::read_native_project(consumer); require(document.valid(), "consumer manifest invalid");
      e::NativeBuildRequest request; request.projectRoot = consumer; request.target = "app"; request.jobs = 1;
      request.profile = "release"; request.compiler = VIX_ENGINE_TEST_COMPILER; request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
      request.resolvedManifestIdentity = document.value->manifestIdentity;
      n::ResolvedNativeTarget app; app.localName = app.buildName = "app"; app.sourceRoot = consumer; app.projectFormat = 2;
      app.target = document.value->project.targets.front(); app.resolvedUses = {{n::UsageVisibility::private_, "top-core"}};
      request.resolvedTargets.push_back(app);
      for (const auto &owner : {std::string{"bottom"}, std::string{"top"}})
      {
        const auto source = root / owner; const auto parsed = n::read_native_project(source); require(parsed.valid(), "dependency manifest invalid");
        n::ResolvedNativeTarget entry; entry.packageNodeId = owner + "-provider"; entry.localName = "core"; entry.buildName = owner + "-core";
        entry.projectFormat = 2; entry.sourceRoot = source; entry.target = parsed.value->project.targets.front();
        if (owner == "top") entry.resolvedUses = {{n::UsageVisibility::private_, "bottom-core"}};
        request.resolvedTargets.push_back(std::move(entry));
      }
      return request;
    };
    for (unsigned index = 0; index != 4; ++index)
    {
      auto request = make(root / ("consumer " + std::to_string(index)));
      const auto prepared = e::prepare_native_dependency_libraries(engine, request, state); check(prepared);
      require(prepared.libraries.size() == 2 && (index == 0 ? tasks(prepared) == 4 : tasks(prepared) == 0),
          "independent consumers repeated compatible package compilation or final publication");
      request.resolvedTargets = prepared.targets;
      const auto result = engine.build(request); check(result); run(result, 42);
      require(result.plan.tasks.size() == 2, "consumer repeated dependency build work");
      const auto warmDependencies = e::prepare_native_dependency_libraries(engine, request, state); check(warmDependencies);
      require(tasks(warmDependencies) == 0, "unchanged dependencies did new work");
      request.resolvedTargets = warmDependencies.targets;
      const auto warm = engine.build(request); check(warm); require(warm.plan.tasks.empty(), "warm consumer did new work");
      write(request.projectRoot / "main.cpp", "#include <cstdio>\nextern \"C\" int top();int main(){std::printf(\"%d\\n\",top());}\n// consumer edit\n");
      const auto editedDependencies = e::prepare_native_dependency_libraries(engine, request, state); check(editedDependencies);
      require(tasks(editedDependencies) == 0, "consumer source edit rebuilt a package");
      request.resolvedTargets = editedDependencies.targets;
      const auto edited = engine.build(request); check(edited); run(edited, 42);
      if (index != 3) continue;
      fs::remove_all(request.projectRoot / ".vix");
      const auto preserved = e::prepare_native_dependency_libraries(engine, request, state); check(preserved);
      require(tasks(preserved) == 0, "consumer build cleanup removed shared package state");
      request.resolvedTargets = preserved.targets;
      const auto rebuilt = engine.build(request); check(rebuilt); run(rebuilt, 42);
      const auto stamp = fs::last_write_time(bottom / "value.hpp");
      for (const int value : {42, 41})
      {
        write(bottom / "value.hpp", "#define VALUE " + std::to_string(value) + "\n"); fs::last_write_time(bottom / "value.hpp", stamp);
        const auto changed = e::prepare_native_dependency_libraries(engine, request, state); check(changed);
        request.resolvedTargets = changed.targets;
        const auto current = engine.build(request); check(current); run(current, value + 1);
      }
      const auto binary = e::sha256_file(program(rebuilt));
      write(bottom / "core.cpp", "invalid fixture source syntax\n");
      const auto failed = e::prepare_native_dependency_libraries(engine, request, state);
      require(!failed.success() && !failed.libraries.empty() && !failed.libraries.back().result.library &&
          e::sha256_file(program(rebuilt)) == binary, "failed package preparation certified new inputs or replaced a consumer");
      write(bottom / "core.cpp", bottomSource);
      const auto resumed = e::prepare_native_dependency_libraries(engine, request, state); check(resumed);
      require(tasks(resumed) == 0, "valid package state was discarded after a failed compilation");
      const auto publish = [&] { const auto concurrent = e::prepare_native_dependency_libraries(engine, request, state); check(concurrent); require(tasks(concurrent) == 0, "concurrent warm preparation repeated work"); };
      auto first = std::async(std::launch::async, publish); auto second = std::async(std::launch::async, publish); first.get(); second.get();
      std::atomic<bool> stop{true}; auto cancelled = request; cancelled.stopRequested = &stop;
      require(e::prepare_native_dependency_libraries(engine, cancelled, state).status == e::ExecutionStatus::Cancelled,
          "dependency preparation ignored cancellation");
      auto unsafe = state; unsafe.at("bottom-provider") = bottom / "build";
      require(!e::prepare_native_dependency_libraries(engine, request, unsafe).success(), "dependency build state was admitted inside immutable sources");
    }
    auto relative = make(root / "nested/request/with/different/depth");
    const auto cxx = std::string{VIX_ENGINE_TEST_COMPILER}; const auto cc = std::string{VIX_ENGINE_TEST_C_COMPILER};
    const auto cxxRelative = fs::path{std::u8string{cxx.begin(), cxx.end()}}.lexically_relative(relative.projectRoot);
    const auto cRelative = fs::path{std::u8string{cc.begin(), cc.end()}}.lexically_relative(relative.projectRoot);
    if (!cxxRelative.empty() && !cRelative.empty())
    {
      const auto bytes = cxxRelative.generic_u8string(); relative.compiler = {bytes.begin(), bytes.end()};
      const auto cBytes = cRelative.generic_u8string(); relative.cCompiler = {cBytes.begin(), cBytes.end()};
      const auto prepared = e::prepare_native_dependency_libraries(engine, relative, state); check(prepared);
      relative.resolvedTargets = prepared.targets;
      const auto result = engine.build(relative); check(result); run(result, 42);
    }
  }
}
int main(int argc, char **argv) try
{
  for (const auto os : {n::NativeOperatingSystem::linux_, n::NativeOperatingSystem::windows,
      n::NativeOperatingSystem::macos, n::NativeOperatingSystem::android, n::NativeOperatingSystem::wasi})
  {
    n::NativeSourcePlatform platform; platform.operatingSystem = os;
    require(n::native_toolchain_probe_mode(platform, true, false) == n::NativeToolchainProbeMode::standard_library,
        "a final target link did not require standard-library observations");
    require(n::native_toolchain_probe_mode(platform, false, false) == (os == n::NativeOperatingSystem::linux_ ?
        n::NativeToolchainProbeMode::standard_library : n::NativeToolchainProbeMode::compiler_only),
        "an archive unexpectedly changed its normal observation contract");
    require(n::native_toolchain_probe_mode(platform, true, true) ==
        (os == n::NativeOperatingSystem::macos || os == n::NativeOperatingSystem::wasi ?
            n::NativeToolchainProbeMode::compiler_only : n::NativeToolchainProbeMode::standard_library),
        "runtime-free emission changed an unrelated backend's observation policy");
  }
  if (argc == 2 && std::string_view{argv[1]} == "--observation-policy")
  { std::cout << "Native dependency observation policy: PASS\n"; return 0; }
  require(argc == 1, "unexpected dependency build fixture argument");
  n::detail::CompilerToolQueryDirectory fixture; require(!fixture.path.empty(), "cannot create isolated dependency fixture");
  reuse(fixture.path / "static", false); reuse(fixture.path / "shared", true);
  std::cout << "Native dependency build: PASS\n";
}
catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
