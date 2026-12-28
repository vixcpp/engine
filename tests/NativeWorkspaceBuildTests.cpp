#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace
{
  void write(const fs::path &path, std::string_view text)
  { std::ofstream output(path, std::ios::binary); output << text; assert(output.good()); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.output;
    }
    assert(result.success());
  }
  void output(const NativeBuildResult &result, std::string_view name, std::string_view expected)
  {
    const auto found = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(),
        [&](const auto &artifact) { return artifact.target == name; });
    assert(found != result.plan.artifacts.end());
    process::Command command; command.argv = {found->path.string()};
    const auto executed = process::execute(command);
    assert(executed.success() && executed.output == expected);
  }
}
int main()
{
  const auto root = fs::temp_directory_path() / ("vix-workspace-build-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  for (const auto *path : {"headers/include", "core/private", "app", "other"}) fs::create_directories(root / path);
  write(root / "vix.toml", R"(format=2
[project]
name="workspace"
cxx-standard="c++23"
c-standard="c99"
[[workspace.members]]
name="headers"
path="headers"
[[workspace.members]]
name="core"
path="core"
[[workspace.members]]
name="app"
path="app"
[[workspace.members]]
name="other"
path="other"
[[targets]]
name="root-tool"
kind="executable"
sources=["root.cpp"]
[[targets.local-uses]]
member="core"
target="core"
visibility="private"
)");
  write(root / "headers/vix.toml", R"(format=2
[project]
name="headers"
[[targets]]
name="headers"
kind="interface"
includes={interface=["include"]}
definitions={interface=["PUBLIC_REQUIREMENT=1"]}
)");
  write(root / "core/vix.toml", R"(format=2
[project]
name="core"
[[targets]]
name="core"
kind="static"
sources=["core.cpp","base.c"]
includes={private=["private"]}
[[targets.local-uses]]
member="headers"
target="headers"
visibility="public"
)");
  write(root / "app/vix.toml", R"(format=2
[project]
name="app"
cxx-standard="c++20"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
[[targets.local-uses]]
member="core"
target="core"
visibility="private"
)");
  write(root / "other/vix.toml", R"(format=2
[project]
name="other"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
)");
  write(root / "headers/include/value.hpp", "inline constexpr int value=41;\n");
  write(root / "core/private/private.hpp", "#pragma once\n");
  write(root / "core/base.c", "_Static_assert(__STDC_VERSION__==201710L, \"member C17\"); int base(void){return 0;}\n");
  write(root / "core/core.cpp", "static_assert(__cplusplus==202002L, \"member default C++20\");\n#include <value.hpp>\n#include <private.hpp>\n#ifndef PUBLIC_REQUIREMENT\n#error public interface requirement missing\n#endif\nextern \"C\" int base(void); int answer(){return value+base();}\n");
  constexpr auto program = "#include <iostream>\n#include <value.hpp>\n#ifndef PUBLIC_REQUIREMENT\n#error public requirement missing\n#endif\n#if __has_include(<private.hpp>)\n#error private requirement leaked\n#endif\nint answer(); int main(){std::cout<<answer();}\n";
  write(root / "root.cpp", std::string{"static_assert(__cplusplus>=202100L);\n"} + program);
  write(root / "app/main.cpp", std::string{"static_assert(__cplusplus==202002L);\n"} + program);
  write(root / "other/main.cpp", "#include <iostream>\nint main(){std::cout<<\"other\";}\n");
  NativeBuildRequest request;
  request.projectRoot = root; request.profile = "release";
  request.compiler = VIX_ENGINE_TEST_COMPILER;
  request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
  request.jobs = 2;
  auto built = Engine{}.build(request);
  check(built);
  assert(built.plan.artifacts.size() == 4 && built.plan.targetNames.size() == 4);
  assert(built.plan.configurationInputs.size() == 5);
  output(built, "root-tool", "41"); output(built, "app::app", "41"); output(built, "other::app", "other");
  {
    const auto workspace = native::load_native_workspace(root);
    assert(workspace.valid());
    auto incomplete = workspace.value->targets;
    const auto consumer = std::find_if(incomplete.begin(), incomplete.end(), [](const auto &entry) {
      return entry.packageNodeId.empty() && entry.localName == "root-tool";
    });
    assert(consumer != incomplete.end());
    consumer->target.localUses = {{native::UsageVisibility::private_, "core", "core"}};
    consumer->resolvedUses.clear();
    const auto invalid = native::plan_resolved_native_graph(workspace.value->projects.front().project,
        incomplete, root, built.context.backendDir, built.plan.compiler, built.plan.compilerIdentity,
        request.profile, SanitizerMode::None, {}, {}, {}, {}, nullptr, nullptr, workspace.value->defaultTargets);
    assert(!invalid.valid() && std::any_of(invalid.issues.begin(), invalid.issues.end(), [](const auto &issue) {
      return issue.find("unresolved local target uses") != std::string::npos;
    }));
  }
  auto warm = Engine{}.build(request);
  check(warm); assert(warm.plan.tasks.empty());
  request.target = "app::app";
  auto selected = Engine{}.build(request);
  check(selected); assert(selected.plan.tasks.empty() && selected.plan.artifacts.size() == 2);
  const auto header = root / "headers/include/value.hpp";
  const auto time = fs::last_write_time(header);
  for (const auto value : {42, 41, 42, 41})
  {
    write(header, "inline constexpr int value=" + std::to_string(value) + ";\n");
    fs::last_write_time(header, time);
    const auto changed = Engine{}.build(request);
    check(changed); output(changed, "app::app", std::to_string(value));
    const auto repeated = Engine{}.build(request);
    check(repeated); assert(repeated.plan.tasks.empty());
  }
  request.target = "headers::headers";
  const auto headers = Engine{}.build(request);
  check(headers); assert(headers.plan.tasks.empty() && headers.plan.artifacts.empty());
  request.target = "missing::app";
  const auto missing = Engine{}.build(request);
  assert(!missing.success() && missing.diagnostic.find("workspace target was not found") != std::string::npos);
  assert(missing.execution.taskResults.empty());
  fs::remove_all(root);
}
