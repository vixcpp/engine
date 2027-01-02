#include "EnvGuard.hpp"
#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace vix::engine;
namespace n = vix::engine::native;
namespace
{
  void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix logical dependencies " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot create isolated logical dependency fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  void write(const fs::path &path, std::string_view text)
  { fs::create_directories(path.parent_path()); std::ofstream file(path, std::ios::binary); file << text; require(file.good(), "fixture write failed"); }
  void check(const NativeBuildResult &result, int expected)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.output << '\n';
    }
    require(result.success(), "logical dependency project did not build");
    const auto artifact = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(),
        [](const auto &value) { return value.target == "app"; });
    require(artifact != result.plan.artifacts.end(), "logical dependency executable is missing");
    process::Command command; command.argv = {artifact->path.string()};
    const auto run = process::execute(command);
    if (!run.started || run.exitCode != expected)
      std::cerr << "expected " << expected << ", observed " << run.exitCode << ", planned tasks " << result.plan.tasks.size() << '\n';
    require(run.started && run.exitCode == expected, "native executable used the lexically collapsed header instead of the observed logical input");
  }
}
int main()
{
  try
  {
    Root root, cache;
    tests::EnvGuard home("HOME"); home.set(cache.path.string());
    fs::create_directories(root.path / "sdk/real/child");
    fs::create_directory_symlink("real/child", root.path / "sdk/alias");
    const auto actual = root.path / "sdk/real/headers/value.hpp";
    const auto collapsed = root.path / "sdk/headers/value.hpp";
    write(actual, "inline constexpr int value=41;\n"); write(collapsed, "inline constexpr int value=41;\n");
    write(root.path / "vix.toml", "format=2\n[project]\nname='logical-dependencies'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\n");
    write(root.path / "main.cpp", "#include <value.hpp>\nint main(){return value;}\n");
    NativeBuildRequest request; request.jobs = 2; request.projectRoot = root.path; request.compiler = VIX_ENGINE_TEST_COMPILER; request.target = "app";
    request.environment = n::NativeToolchainEnvironment{{{"PATH", vix::env::get_or("PATH")}}};
    request.controls.compilerArguments = {"-I", "sdk/alias/../headers"};
    const auto first = Engine{}.build(request); check(first, 41);
    const auto warm = Engine{}.build(request); check(warm, 41);
    require(warm.execution.tasksRun == 0, "unchanged logical header rebuilt compiler or linker tasks");
    const auto stamp = fs::last_write_time(actual);
    write(actual, "inline constexpr int value=42;\n"); fs::last_write_time(actual, stamp);
    const auto changed = Engine{}.build(request); check(changed, 42);
    write(actual, "inline constexpr int value=41;\n"); fs::last_write_time(actual, stamp);
    const auto restored = Engine{}.build(request); check(restored, 41);
    require(std::none_of(restored.plan.tasks.begin(), restored.plan.tasks.end(),
        [](const auto &task) { return task.kind == BuildTaskKind::Compile; }), "logical header rollback did not reuse a verified object");
    require(std::any_of(restored.plan.tasks.begin(), restored.plan.tasks.end(),
        [](const auto &task) { return task.kind == BuildTaskKind::Link; }), "restoring a different object left the previous linked binary in place");
    const auto restoredWarm = Engine{}.build(request); check(restoredWarm, 41);
    require(restoredWarm.execution.tasksRun == 0, "a qualified logical-header rollback repeated build work");
    write(collapsed, "inline constexpr int other=40;\n");
    write(root.path / "main.cpp", "#include <value.hpp>\n#include \"sdk/headers/value.hpp\"\nint main(){return value+other;}\n");
    check(Engine{}.build(request), 81);
    const auto otherStamp = fs::last_write_time(collapsed);
    write(collapsed, "inline constexpr int other=41;\n"); fs::last_write_time(collapsed, otherStamp);
    check(Engine{}.build(request), 82);
    write(actual, "inline constexpr int value=42;\n"); fs::last_write_time(actual, stamp);
    check(Engine{}.build(request), 83);
    request.profile = "release";
    const auto release = Engine{}.build(request); check(release, 83);
    require(release.context.id != first.context.id, "logical dependency profiles shared one artifact context");
    const auto releaseWarm = Engine{}.build(request); check(releaseWarm, 83);
    require(releaseWarm.execution.tasksRun == 0, "unchanged Release logical inputs rebuilt tasks");
    request.profile = "debug";
    const auto debugAgain = Engine{}.build(request); check(debugAgain, 83);
    require(debugAgain.context.id == first.context.id && debugAgain.execution.tasksRun == 0,
        "returning to a compatible Debug context repeated build work");
    std::cout << "logical symlink/.. dependencies, distinct inputs and cache rollback passed\n";
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
