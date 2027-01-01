#include "EnvGuard.hpp"
#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <algorithm>
#include <chrono>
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
  { if (!value) throw std::runtime_error(message); }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix target environment " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot create isolated target environment fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  void write(const fs::path &path, const std::string &bytes)
  {
    fs::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary); stream << bytes;
    require(stream.good(), "cannot write target environment fixture");
  }
  void check(const NativeBuildResult &result, int expected)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.output << '\n';
    }
    require(result.success(), "explicit target environment build failed");
    const auto artifact = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(),
        [](const auto &value) { return value.target == "app"; });
    require(artifact != result.plan.artifacts.end(), "target environment fixture produced no executable");
    process::Command command; command.argv = {artifact->path.string()};
    const auto executed = process::execute(command);
    require(executed.exitCode == expected, "C/C++ or generated inputs do not match their selected environment");
  }
}
int main()
{
  try
  {
    Root root, cache;
    tests::EnvGuard home("HOME"); home.set(cache.path.string());
    tests::EnvGuard parentFlags("CXXFLAGS"); parentFlags.set("--untracked-parent-flag");
    tests::EnvGuard parentLink("LDFLAGS"); parentLink.set("--untracked-parent-link-input");
    write(root.path / "vix.toml", R"(format=2
[project]
name="target-environment"
[[targets]]
name="codegen"
kind="executable"
host-tool=true
sources=["codegen.cpp"]
[[generators]]
name="header"
tool={host-target="codegen"}
outputs=["generated.hpp"]
arguments=["{output:0}"]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp","unit.c"]
generated-includes=[{generator="header",visibility="private"}]
)");
    write(root.path / "first includes/selected.h", "#define VALUE 41\n");
    write(root.path / "other includes/selected.h", "#define VALUE 42\n");
    write(root.path / "host includes/selected.h", "#define VALUE 9\n");
    write(root.path / "codegen.cpp", R"(#include <fstream>
#include <selected.h>
static_assert(VALUE==9,"target environment leaked into host compilation");
int main(int argc,char**argv){if(argc!=2)return 1;std::ofstream out(argv[1]);out<<"#define GENERATED "<<VALUE<<"\n";return out?0:2;}
)");
    write(root.path / "main.cpp", "#include <selected.h>\n#include <generated.hpp>\nextern \"C\" int c_value(void);\nint main(){return c_value()==VALUE&&GENERATED==9?VALUE:89;}\n");
    write(root.path / "unit.c", "#include <selected.h>\nint c_value(void){return VALUE;}\n");
    const auto inheritedPath = vix::env::get_or("PATH");
    n::NativeToolchainEnvironment target;
    target.variables = {{"PATH", inheritedPath}, {"CXX", VIX_ENGINE_TEST_COMPILER}, {"CC", VIX_ENGINE_TEST_C_COMPILER},
        {"CPATH", (root.path / "first includes").string()}};
    NativeBuildRequest request;
    request.projectRoot = root.path; request.target = "app"; request.jobs = 2;
    request.environment = target;
    request.host.compiler = VIX_ENGINE_TEST_COMPILER;
    request.host.environment = n::NativeToolchainEnvironment{{{"PATH", inheritedPath},
        {"CPATH", (root.path / "host includes").string()}}};
    // Invalid closed environments fail before creating or locking build state.
    request.environment->variables.emplace_back("CPATH", "duplicate");
    const auto invalid = Engine{}.build(request);
    require(!invalid.success() && invalid.diagnostic.find("duplicate") != std::string::npos &&
        !fs::exists(root.path / ".vix"), "invalid target environment reached tool execution or state creation");
    request.environment = target;
    const auto first = Engine{}.build(request); check(first, 41);
    require(!first.plan.tasks.empty() && std::all_of(first.plan.tasks.begin(), first.plan.tasks.end(),
        [&](const auto &task) { return !task.inheritEnvironment && task.environment == target.variables; }),
        "target execution did not retain its closed environment");
    require(first.environment && first.environment->variables == target.variables,
        "effective target environment was not retained for owned runtime execution");
    const auto hostId = first.preparation.hostContext->id;
    const auto warm = Engine{}.build(request); check(warm, 41);
    require(warm.execution.tasksRun == 0 && warm.preparation.execution.tasksRun == 0,
        "unchanged closed target environment rebuilt tasks");
    request.environment->variables.back().second = (root.path / "other includes").string();
    const auto changed = Engine{}.build(request); check(changed, 42);
    require(changed.context.id != first.context.id && changed.preparation.hostContext->id == hostId &&
        std::none_of(changed.preparation.plan.tasks.begin(), changed.preparation.plan.tasks.end(),
            [](const auto &task) { return task.id.starts_with("host:"); }),
        "changing a target environment reused its context or rebuilt a compatible host tool");
    request.environment = target;
    const auto restored = Engine{}.build(request); check(restored, 41);
    require(restored.context.id == first.context.id && restored.execution.tasksRun == 0,
        "returning to a previously verified target environment did unnecessary work");
    request.environment->variables.emplace_back("CXXFLAGS", "--still-untracked");
    const auto flags = Engine{}.build(request);
    require(!flags.success() && flags.diagnostic.find("CXXFLAGS") != std::string::npos,
        "explicit target environments bypassed compiler input admission");
    request.environment.reset();
    const auto inherited = Engine{}.build(request);
    require(!inherited.success() && inherited.diagnostic.find("CXXFLAGS") != std::string::npos,
        "absence of a closed environment stopped validating the inherited environment");
    std::cout << "closed target environment: mixed C/C++, host separation, A-B-A and warm reuse passed\n";
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
