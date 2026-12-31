#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/NativeBuildLock.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/ContentHash.hpp>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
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
    // An independent bootstrap-shaped closure must not acquire an unused
    // provider just to read its publication inventory. Selected provider
    // artifacts and actual public header projection still require real files.
    std::ifstream input(root / "vix.toml", std::ios::binary);
    const std::string manifest{std::istreambuf_iterator<char>{input}, {}};
    fs::create_directories(root / "provider");
    write(root / "provider/vix.toml", R"(format=2
[project]
name="provider"
[[targets]]
name="unavailable"
kind="static"
artifact="local/lib/provider.a"
default-build=false
[[targets.public-headers]]
root="local/include"
files=["provider.h"]
)");
    write(root / "vix.toml", manifest + "\n[[workspace.members]]\nname='provider'\npath='provider'\n");
    request.target = "root-tool";
    const auto independent = Engine{}.build(request);
    check(independent);
    output(independent, "root-tool", "41");
    write(root / "vix.toml", manifest);
    request.target.reset();
  }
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
#ifndef _WIN32
  const auto alias = root / "core", firstRoot = root / "core-a", secondRoot = root / "core-b";
  fs::rename(alias, firstRoot);
  fs::copy(firstRoot, secondRoot, fs::copy_options::recursive);
  fs::create_directory_symlink(firstRoot, alias);
  std::string originalCore;
  { std::ifstream source(firstRoot / "core.cpp", std::ios::binary); originalCore.assign(std::istreambuf_iterator<char>{source}, {}); }
  const auto replaceValue = [&](int increment) {
    auto text = originalCore;
    text.replace(text.find("value+base()"), std::string{"value+base()"}.size(), "value+base()+" + std::to_string(increment));
    return text;
  };
  write(secondRoot / "core.cpp", replaceValue(2));
  request.target = "app::app";
  const auto beforeAliasChange = Engine{}.build(request); check(beforeAliasChange); output(beforeAliasChange, "app::app", "41");
  const auto consumerArtifact = std::find_if(beforeAliasChange.plan.artifacts.begin(), beforeAliasChange.plan.artifacts.end(), [](const auto &item) {
    return item.target == "app::app";
  });
  assert(consumerArtifact != beforeAliasChange.plan.artifacts.end());
  const auto previous = sha256_file(consumerArtifact->path); assert(previous);
  write(firstRoot / "core.cpp", replaceValue(1));
  {
    native::NativeBuildLock lock(root); assert(lock.valid());
    const auto observed = native::load_native_workspace(root); assert(observed.valid());
    const auto cTools = native::native_toolchain_identity(root, VIX_ENGINE_TEST_C_COMPILER, nullptr, native::NativeLanguage::c);
    auto plan = native::plan_resolved_native_graph(observed.value->projects.front().project, observed.value->targets,
        root, beforeAliasChange.context.backendDir, beforeAliasChange.plan.compiler, beforeAliasChange.plan.compilerIdentity,
        request.profile, SanitizerMode::None, observed.value->targetIdentities.at("app::app"), {}, {}, {}, nullptr, &cTools,
        observed.value->defaultTargets);
    assert(plan.valid() && !plan.tasks.empty());
    plan.configurationInputs = observed.value->configurationInputs;
    fs::remove(alias); fs::create_directory_symlink(secondRoot, alias);
    const auto rejected = Engine{}.execute_native_plan(plan, {});
    assert(!rejected.success() && rejected.execution.taskResults.empty() &&
        rejected.diagnostic.find("configuration source root changed") != std::string::npos);
    assert(sha256_file(consumerArtifact->path) == previous);
    for (const auto &publication : plan.publications)
    {
      assert(!fs::exists(publication.temporaryPath));
      if (!publication.temporaryDependencyFile.empty()) assert(!fs::exists(publication.temporaryDependencyFile));
      if (publication.temporaryPath.parent_path().filename().string().starts_with(".vix-tmp-"))
        assert(!fs::exists(publication.temporaryPath.parent_path()));
    }
  }
  const auto recovered = Engine{}.build(request); check(recovered); output(recovered, "app::app", "43");
  write(firstRoot / "core.cpp", originalCore);
  fs::remove(alias); fs::create_directory_symlink(firstRoot, alias);
  const auto restored = Engine{}.build(request); check(restored); output(restored, "app::app", "41");
  // The current .d files name the other physical source tree. Requalifying
  // those units is safe; unrelated units and the next warm build stay reusable.
  for (const auto &task : restored.plan.tasks)
    if (task.kind == BuildTaskKind::Compile)
      assert(task.inputs.size() == 1 && fs::path{task.inputs.front()}.parent_path() == firstRoot);
  const auto unchanged = Engine{}.build(request); check(unchanged); assert(unchanged.plan.tasks.empty());
#endif
  fs::remove_all(root);
}
