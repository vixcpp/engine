#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/NativeBuildLock.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/Process.hpp>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace n = vix::engine::native;
namespace
{
  void write(const fs::path &path, std::string_view text)
  { fs::create_directories(path.parent_path()); std::ofstream out(path, std::ios::binary); out << text; assert(out.good()); }
  std::string read(const fs::path &path)
  { std::ifstream input(path, std::ios::binary); return {std::istreambuf_iterator<char>{input}, {}}; }
  void check(const NativeBuildResult &built)
  {
    if (!built.success())
    { std::cerr << built.diagnostic << '\n'; for (const auto &task : built.execution.taskResults) std::cerr << task.output; }
    assert(built.success());
  }
  void output(const fs::path &program, std::string_view expected)
  {
    process::Command command; command.argv = {program.string()};
    const auto ran = process::execute(command);
    assert(ran.success() && ran.output == expected);
  }
  void only_link(const NativeBuildResult &built)
  { check(built); assert(built.plan.tasks.size() == 1 && built.plan.tasks.front().kind == BuildTaskKind::Link); }
}
int main()
{
  const auto root = fs::temp_directory_path() / ("vix-native-import-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto producer = root / "vendor/producer";
  write(producer / "vix.toml", R"(format=2
[project]
name="producer"
[[targets]]
name="provided"
kind="static"
sources=["provided.cpp"]
)");
  constexpr auto original = "#include <string>\nextern \"C\" int provided(){volatile int value=41;return std::stoi(std::to_string(value));}\n";
  write(producer / "provided.cpp", original);
  Engine engine;
  NativeBuildRequest produce;
  produce.projectRoot = producer; produce.profile = "release"; produce.compiler = VIX_ENGINE_TEST_COMPILER;
  auto produced = engine.build(produce); check(produced);
  const auto raw = read(produced.plan.artifacts.front().path);
  const auto imported = root / "vendor/libprovided.a";
  write(imported, raw);
  const auto timestamp = fs::last_write_time(imported);
  write(root / "vendor/include/provided.h", "int provided(void);\n");
  write(root / "vendor/vix.toml", R"(format=2
[project]
name="vendor"
[[targets]]
name="provided"
kind="static"
artifact="libprovided.a"
includes={public=["include"]}
definitions={public=["IMPORTED_LIBRARY=1"]}
)");
  write(root / "app/main.c", "#include <provided.h>\n#include <stdio.h>\n#ifndef IMPORTED_LIBRARY\n#error missing imported requirement\n#endif\nint main(void){printf(\"%d\\n\",provided());return 0;}\n");
  write(root / "app/vix.toml", R"(format=2
[project]
name="app"
[[targets]]
name="app"
kind="executable"
sources=["main.c"]
[[targets.local-uses]]
member="vendor"
target="provided"
visibility="private"
)");
  write(root / "vix.toml", R"(format=2
[project]
name="consumer"
cxx-standard="c++23"
[[workspace.members]]
name="vendor"
path="vendor"
[[workspace.members]]
name="app"
path="app"
)");
  NativeBuildRequest request;
  request.projectRoot = root; request.profile = "release";
  request.compiler = VIX_ENGINE_TEST_COMPILER; request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
  auto first = engine.build(request); check(first);
  assert(first.plan.artifacts.size() == 2);
  const auto executable = std::find_if(first.plan.artifacts.begin(), first.plan.artifacts.end(),
      [](const auto &artifact) { return artifact.target == "app::app"; });
  assert(executable != first.plan.artifacts.end() && !executable->imported);
  const auto program = executable->path;
  const auto library = std::find_if(first.plan.artifacts.begin(), first.plan.artifacts.end(),
      [](const auto &artifact) { return artifact.target == "vendor::provided"; });
  assert(library != first.plan.artifacts.end() && library->imported && library->path == imported);
  assert(read(imported) == raw && fs::last_write_time(imported) == timestamp);
  output(program, "41\n");
  const auto warm = engine.build(request); check(warm); assert(warm.plan.tasks.empty());
  write(imported, raw);
  fs::last_write_time(imported, timestamp + std::chrono::seconds{2});
  const auto identical = engine.build(request); check(identical);
  assert(identical.plan.tasks.empty());
  fs::last_write_time(imported, timestamp);
  auto changed = std::string{original}; changed.replace(changed.find("41"), 2, "42");
  write(producer / "provided.cpp", changed);
  produced = engine.build(produce); check(produced);
  const auto replacement = read(produced.plan.artifacts.front().path);
  assert(replacement != raw && replacement.size() == raw.size());
  write(imported, replacement); fs::last_write_time(imported, timestamp);
  only_link(engine.build(request)); output(program, "42\n");
  write(imported, raw); fs::last_write_time(imported, timestamp);
  only_link(engine.build(request)); output(program, "41\n");
  const auto prior = sha256_file(program);
  assert(prior);
  auto invalidMember = raw;
  const auto elf = invalidMember.find("\x7f" "ELF");
  assert(elf != std::string::npos);
  invalidMember[elf] = '\0';
  write(imported, invalidMember);
  const auto failed = engine.build(request);
  assert(!failed.success() && !failed.execution.taskResults.empty());
  assert(sha256_file(program) == prior);
  write(imported, replacement); fs::last_write_time(imported, timestamp);
  only_link(engine.build(request)); output(program, "42\n");
  fs::remove(imported);
  const auto missing = engine.build(request);
  assert(!missing.success() && missing.diagnostic.find("imported artifact file does not exist") != std::string::npos);
  write(imported, raw); fs::last_write_time(imported, timestamp);
  only_link(engine.build(request)); output(program, "41\n");
  // A verified planning observation cannot certify a later replacement.
  {
    n::NativeBuildLock lock(root); assert(lock.valid());
    fs::remove(program.string() + ".vix-signature");
    auto loaded = n::load_native_workspace(root); assert(loaded.valid());
    const auto cTools = n::native_toolchain_identity(root, VIX_ENGINE_TEST_C_COMPILER, nullptr, n::NativeLanguage::c);
    const auto plan = n::plan_resolved_native_graph(loaded.value->projects.front().project,
        loaded.value->targets, root, first.context.backendDir, first.plan.compiler,
        first.plan.compilerIdentity, request.profile, SanitizerMode::None, {}, {}, {}, {}, nullptr,
        &cTools, loaded.value->defaultTargets);
    assert(plan.valid() && plan.tasks.size() == 1);
    write(imported, replacement); fs::last_write_time(imported, timestamp);
    Options options;
    const auto observed = engine.execute_native_plan(plan, options);
    assert(!observed.success() && observed.diagnostic.find("native link input changed during build") != std::string::npos);
    assert(sha256_file(program) == prior); output(program, "41\n");
  }
  only_link(engine.build(request)); output(program, "42\n");
  const auto final = engine.build(request); check(final); assert(final.plan.tasks.empty());
  assert(read(imported) == replacement);
  const auto cProducer = root / "c-producer";
  write(cProducer / "vix.toml", R"(format=2
[project]
name="c-producer"
[[targets]]
name="provided"
kind="static"
sources=["provided.c"]
)");
  write(cProducer / "provided.c", "int provided(void){return 41;}\n");
  NativeBuildRequest produceC;
  produceC.projectRoot = cProducer; produceC.profile = "release";
  produceC.compiler = "/missing-unused-cxx"; produceC.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
  const auto builtC = engine.build(produceC); check(builtC);
  write(imported, read(builtC.plan.artifacts.front().path));
  auto cManifest = read(root / "vendor/vix.toml");
  const std::string artifactDeclaration = "artifact=\"libprovided.a\"";
  cManifest.replace(cManifest.find(artifactDeclaration), artifactDeclaration.size(),
      artifactDeclaration + "\nlanguage=\"c\"");
  write(root / "vendor/vix.toml", cManifest);
  request.compiler = "/missing-unused-cxx";
  const auto pureC = engine.build(request); check(pureC);
  const auto cProgram = std::find_if(pureC.plan.artifacts.begin(), pureC.plan.artifacts.end(),
      [](const auto &artifact) { return artifact.target == "app::app"; });
  assert(cProgram != pureC.plan.artifacts.end()); output(cProgram->path, "41\n");
  const auto cWarm = engine.build(request); check(cWarm); assert(cWarm.plan.tasks.empty());
  const auto outside = root.parent_path() / (root.filename().string() + "-outside.a");
  write(outside, raw);
  fs::remove(imported);
  fs::create_symlink(outside, imported);
  const auto escape = engine.build(request);
  assert(!escape.success() && escape.diagnostic.find("resolves outside project root") != std::string::npos);
  fs::remove(outside);
  fs::remove_all(root);
}
