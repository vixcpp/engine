#include <vix/engine/Engine.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/Process.hpp>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace n = vix::engine::native;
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
  void run(const NativeBuildResult &result, std::string_view name, std::string_view expected)
  {
    const auto artifact = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(),
        [&](const auto &value) { return value.target == name; });
    assert(artifact != result.plan.artifacts.end());
    process::Command command;
    command.argv = {artifact->path.string()};
    const auto executed = process::execute(command);
    assert(executed.success() && executed.output == expected);
  }
}
int main()
{
  // c-shared exports C99 while its private implementation requires C17.
  // Both language assertions below must remain effective for their owners.
  constexpr auto manifest = R"(format=2
[project]
name="mixed"
c-standard="c17"
cxx-standard="c++20"
[[targets]]
name="base"
kind="static"
language="c"
c-standard="c11"
sources=["base.input"]
includes={private=["include"]}
[[targets]]
name="mixed"
kind="static"
sources=["wrapper.cpp","extra.c"]
uses={private=["base"]}
[[targets]]
name="app"
kind="executable"
sources=["main.c"]
uses={private=["mixed"]}
[[targets]]
name="pure"
kind="executable"
c-standard="c99"
sources=["pure.c"]
uses={private=["c-shared"]}
[[targets]]
name="c-shared"
kind="shared"
c-standard="c99"
sources=["shared.c"]
uses={private=["c-implementation"]}
[[targets]]
name="c-implementation"
kind="interface"
c-standard="c17"
[[targets]]
name="forced-cxx"
kind="static"
language="c++"
sources=["as-cxx.c"]
)";
  const auto root = fs::temp_directory_path() / ("vix-native-c-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root / "include");
  // Prepare tool aliases before observing source-directory identities. Adding
  // a directory entry during the test must legitimately invalidate includes.
  const auto alternateCompiler = root / "alternate-cc";
  fs::create_symlink(VIX_ENGINE_TEST_C_COMPILER, alternateCompiler);
  write(root / "vix.toml", manifest);
  write(root / "include/value.h", "#define VALUE 41\n");
  write(root / "base.input", "#include \"value.h\"\n_Static_assert(__STDC_VERSION__ == 201112L, \"C11 required\");\nint base(void){return VALUE;}\n");
  write(root / "extra.c", "_Static_assert(__STDC_VERSION__ == 201710L, \"C17 required\");\nint extra(void){return _Generic(1,int:0,default:1);}\n");
  write(root / "wrapper.cpp", "#include <string>\nextern \"C\" {int base(void);int extra(void);int answer(){return base()+extra()+std::stoi(std::string(\"0\"));}}\n");
  write(root / "main.c", "#include <stdio.h>\nint answer(void);int main(void){printf(\"%d\\n\",answer());return 0;}\n");
  write(root / "pure.c", "#include <stdio.h>\n#if __STDC_VERSION__ != 199901L\n#error C99 required\n#endif\nint shared_value(void); int main(void){puts(\"pure-c\");return shared_value()==17 ? 0 : 1;}\n");
  write(root / "shared.c", "_Static_assert(__STDC_VERSION__ == 201710L, \"C17 required\");\nint shared_value(void){return 17;}\n");
  write(root / "as-cxx.c", "#include <string>\nstd::string cpp(){return \"C++\";}\n");
  NativeBuildRequest request;
  request.projectRoot = root;
  request.compiler = VIX_ENGINE_TEST_COMPILER;
  request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
  request.jobs = 2;
  auto built = Engine{}.build(request);
  check(built); run(built, "app", "41\n"); run(built, "pure", "pure-c\n");
  assert(built.plan.minimumCStandards.at("pure") == n::CStandard::c99 &&
      built.plan.minimumCStandards.at("c-shared") == n::CStandard::c17);
  bool pureDriver = false, mixedDriver = false;
  for (const auto &task : built.plan.tasks)
  {
    if (task.id == "link:pure") pureDriver = task.command.front() == built.plan.cCompiler;
    if (task.id == "link:app") mixedDriver = task.command.front() == built.plan.compiler;
    if (task.kind == BuildTaskKind::Compile && task.command.front() == built.plan.cCompiler)
      assert(std::find(task.command.begin(), task.command.end(), "-Woverloaded-virtual") == task.command.end());
  }
  assert(pureDriver && mixedDriver);
  const auto warm = Engine{}.build(request);
  check(warm); assert(warm.plan.tasks.empty());
  const auto timestamp = fs::last_write_time(root / "include/value.h");
  for (const auto value : {42, 41, 42, 41})
  {
    write(root / "include/value.h", "#define VALUE " + std::to_string(value) + "\n");
    fs::last_write_time(root / "include/value.h", timestamp);
    built = Engine{}.build(request);
    check(built); run(built, "app", std::to_string(value) + "\n");
    const auto compiled = std::count_if(built.plan.tasks.begin(), built.plan.tasks.end(),
        [](const auto &task) { return task.kind == BuildTaskKind::Compile; });
    assert(compiled <= 1);
    assert(std::none_of(built.plan.tasks.begin(), built.plan.tasks.end(),
        [](const auto &task) { return task.id == "link:pure" || task.id == "link:mixed"; }));
  }
  // The same declarations retain their language defaults through a provider
  // graph, rather than inheriting the root's unrelated defaults after flattening.
  for (const auto &target : built.project.targets)
  {
    n::ResolvedNativeTarget resolved;
    resolved.localName = resolved.buildName = target.name;
    resolved.sourceRoot = root;
    resolved.target = target; resolved.resolvedUses = target.uses;
    resolved.projectStandard = built.project.cxxStandard;
    resolved.projectCStandard = built.project.cStandard;
    resolved.projectFormat = built.project.format;
    request.resolvedTargets.push_back(std::move(resolved));
  }
  request.resolvedManifestIdentity = sha256_hex(manifest);
  auto resolved = Engine{}.build(request);
  check(resolved); assert(resolved.plan.tasks.empty());
  request.resolvedTargets.front().projectFormat = 1;
  const auto inconsistent = Engine{}.build(request);
  assert(!inconsistent.success() && inconsistent.diagnostic.find("inconsistent resolved native project metadata") != std::string::npos);
  assert(inconsistent.execution.taskResults.empty());
  request.resolvedTargets.clear(); request.resolvedManifestIdentity.clear();
  request.profile = "release";
  auto release = Engine{}.build(request);
  check(release); run(release, "app", "41\n"); run(release, "pure", "pure-c\n");
  auto releaseWarm = Engine{}.build(request);
  check(releaseWarm); assert(releaseWarm.plan.tasks.empty());
  request.cCompiler = (root / "missing-c-compiler").string();
  const auto missing = Engine{}.build(request);
  assert(!missing.success() && missing.diagnostic.find("native C compilation requires") != std::string::npos);
  request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
  check(Engine{}.build(request));
  request.target = "pure";
  request.compiler = (root / "missing-unused-cxx-compiler").string();
  const auto onlyC = Engine{}.build(request);
  check(onlyC); run(onlyC, "pure", "pure-c\n");
  const auto onlyCWarm = Engine{}.build(request);
  check(onlyCWarm); assert(onlyCWarm.plan.tasks.empty());
  request.cCompiler = alternateCompiler.string();
  const auto alternate = Engine{}.build(request);
  check(alternate); run(alternate, "pure", "pure-c\n");
  assert(alternate.context.id != onlyC.context.id);
  request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
  const auto restoredCompiler = Engine{}.build(request);
  check(restoredCompiler);
  assert(restoredCompiler.context.id == onlyC.context.id && restoredCompiler.plan.tasks.empty());
  // A driver that defaults to C++ can still implement the declared C compiler
  // contract. Its successful -x c metadata probe must match real compilation.
  request.cCompiler = VIX_ENGINE_TEST_COMPILER;
  const auto cxxDefaultDriver = Engine{}.build(request);
  check(cxxDefaultDriver); run(cxxDefaultDriver, "pure", "pure-c\n");
  bool observedCCompilation = false;
  for (const auto &task : cxxDefaultDriver.plan.tasks)
    if (task.kind == BuildTaskKind::Compile)
    {
      observedCCompilation = true;
      const auto language = std::find(task.command.begin(), task.command.end(), "-x");
      assert(language != task.command.end() && language + 1 != task.command.end() && *(language + 1) == "c");
    }
  assert(observedCCompilation);
  const auto cxxDefaultWarm = Engine{}.build(request);
  check(cxxDefaultWarm); assert(cxxDefaultWarm.execution.tasksRun == 0);
  request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
  request.profile = "debug";
  request.diagnosticMode = SanitizerMode::AddressUndefined;
  const auto sanitized = Engine{}.build(request);
  check(sanitized); run(sanitized, "pure", "pure-c\n");
  const auto sanitizedWarm = Engine{}.build(request);
  check(sanitizedWarm); assert(sanitizedWarm.plan.tasks.empty());
  fs::remove_all(root);
}
