#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeBuildLock.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/ArtifactPublication.hpp>
#include <vix/engine/Process.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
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
      for (unsigned i = 0; i < 100; ++i)
      {
        auto candidate = fs::temp_directory_path() / ("vix shared import, " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(i));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim isolated shared import fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &file, std::string_view bytes)
  { fs::create_directories(file.parent_path()); std::ofstream out(file, std::ios::binary); out << bytes; require(out.good(), "fixture write failed"); }
  std::string read(const fs::path &file)
  { std::ifstream input(file, std::ios::binary); return {std::istreambuf_iterator<char>{input}, {}}; }
  void check(const NativeBuildResult &result)
  {
    if (!result.success()) { std::cerr << result.diagnostic << '\n'; for (const auto &task : result.execution.taskResults) std::cerr << task.output; }
    require(result.success(), "shared import build failed");
  }
  void run(const fs::path &file, int expected)
  { process::Command command; command.argv = {file.string()}; const auto result = process::execute(command); require(result.started && result.exitCode == expected, "shared import consumer is stale or cannot resolve its closure"); }
  bool compiled(const NativeBuildResult &result)
  { return std::any_of(result.plan.tasks.begin(), result.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }); }
  const n::NativePlannedArtifact &artifact(const NativeBuildResult &result, std::string_view name)
  {
    const auto found = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(), [&](const auto &value) { return value.target == name; });
    require(found != result.plan.artifacts.end(), "artifact not present"); return *found;
  }
  std::vector<fs::path> runtime_files(const n::NativeBuildPlan &plan)
  {
    std::vector<fs::path> result;
    for (const auto &input : plan.configurationInputs)
      if (input.path.parent_path().parent_path() == plan.buildRoot / ".vix-runtime") result.push_back(input.path);
    return result;
  }
}
int main()
{
  const auto declaration = [](std::string_view runtime) {
    return n::parse_native_manifest_text(std::string{"format=2\n[project]\nname='contract'\n[[targets]]\nname='library'\nkind='shared'\nartifact='library.data'\n"} + std::string{runtime});
  };
  for (const auto *text : {"runtime='opaque'", "runtime={name=7}", "runtime={name='libx.so',hidden=true}", "runtime={name='libx.so',system=7}"})
    require(!declaration(text).valid(), "malformed runtime field was silently accepted");
  for (const auto *text : {"runtime={name='../escape'}", "runtime={name='CON'}", "runtime={name='libx.so',system=['libc.so.6','libc.so.6']}"})
  {
    const auto parsed = declaration(text);
    require(parsed.valid() && !n::validate_native_project(*parsed.value).valid(), "unsafe runtime declaration passed semantic validation");
  }
  Root producer, consumer, relocated;
  {
    n::NativeBuildPlan bounded; const auto file = producer.path / "bounded.data"; write(file, "abc");
    bounded.configurationInputs.push_back({file, sha256_hex("abc"), false, {}, {}, {}, 3});
    std::string diagnostic; require(n::native_plan_configuration_matches(bounded, diagnostic), "bounded input verification rejected matching bytes");
    fs::resize_file(file, 64 * 1024 * 1024 + 1);
    require(!n::native_plan_configuration_matches(bounded, diagnostic), "bounded input verification admitted grown source contents");
    write(file, "small"); RuntimeBundle excessive; excessive.fingerprint = sha256_hex("oversized-runtime-metadata");
    for (unsigned i = 0; i < 64; ++i)
    {
      const auto name = std::string(100, 'x') + std::to_string(i) + ".so";
      excessive.libraries.emplace(name, file); excessive.expectedDigests.emplace(name, sha256_hex("small"));
    }
    require(!publish_runtime_bundle(producer.path, excessive, diagnostic) && diagnostic.find("metadata exceeds 8192") != diagnostic.npos &&
        !fs::exists(producer.path / ".vix-runtime" / excessive.fingerprint), "runtime publication produced an ownership record it could not read on retry");
  }

  write(producer.path / "vix.toml", R"(format=2
[project]
name="runtime-producer"
[[targets]]
name="base"
kind="shared"
output-name="vendor-base"
shared-version={version="1.0.0",abi="1"}
sources=["base.cpp"]
[[targets]]
name="upper"
kind="shared"
output-name="vendor-upper"
shared-version={version="1.0.0",abi="1"}
sources=["upper.cpp"]
uses={private=["base"]}
)");
  write(producer.path / "base.cpp", "#include <cstdio>\nint value(){std::fflush(stdout);return 41;}\n");
  write(producer.path / "upper.cpp", "int value();int answer(){return value();}\n");
  NativeBuildRequest produce; produce.projectRoot = producer.path; produce.compiler = VIX_ENGINE_TEST_COMPILER;
  produce.target = "upper"; produce.jobs = 2; produce.profile = "release";
  Engine engine; const auto built = engine.build(produce); check(built);
  const auto original = read(artifact(built, "base").path);
  write(consumer.path / "vendor/payload-base.data", original);
  write(consumer.path / "vendor/payload-upper.data", read(artifact(built, "upper").path));
  const auto baseTime = fs::last_write_time(consumer.path / "vendor/payload-base.data");
  const auto imports = std::string{R"(format=2
[project]
name="runtime-imports"
[[targets]]
name="base"
kind="shared"
artifact="payload-base.data"
runtime={name="libvendor-base.so.1",system=["libc.so.6","libstdc++.so.6","libm.so.6","libgcc_s.so.1"]}
[[targets]]
name="upper"
kind="shared"
artifact="payload-upper.data"
runtime={name="libvendor-upper.so.1",system=["libc.so.6","libstdc++.so.6","libm.so.6","libgcc_s.so.1"]}
uses={private=["base"]}
)"};
  write(consumer.path / "vendor/vix.toml", imports);
  write(consumer.path / "vix.toml", R"(format=2
[project]
name="runtime-consumer"
[workspace]
members=[{name="vendor",path="vendor"}]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp","helper.cpp"]
local-uses=[{member="vendor",target="upper",visibility="private"}]
)");
  write(consumer.path / "main.cpp", "int answer();int helper();int main(){return answer()+helper();}\n");
  write(consumer.path / "helper.cpp", "int helper(){return 0;}\n");
  NativeBuildRequest request; request.projectRoot = consumer.path; request.compiler = VIX_ENGINE_TEST_COMPILER;
  request.target = "app"; request.jobs = 2;
  const auto first = engine.build(request); check(first);
  const auto executable = artifact(first, "app").path;
  run(executable, 41);
  const auto files = runtime_files(first.plan); require(files.size() == 2, "transitive imported runtime closure is incomplete");
  const auto warm = engine.build(request); check(warm); require(warm.execution.tasksRun == 0, "unchanged shared import rebuilt");
  fs::remove(files.front()); const auto repaired = engine.build(request); check(repaired);
  require(repaired.execution.tasksRun == 0 && fs::is_regular_file(files.front()), "missing owned runtime file did not reuse its verified source");
  const auto validCopy = read(files.front()); auto corrupt = validCopy; corrupt.back() ^= 1; write(files.front(), corrupt);
  const auto rejectedCopy = engine.build(request);
  require(!rejectedCopy.success() && rejectedCopy.execution.tasksRun == 0 && rejectedCopy.diagnostic.find("changed outside Vix") != std::string::npos,
      "corrupt owned runtime was silently trusted or repaired");
  write(files.front(), validCopy); check(engine.build(request));
  write(producer.path / "base.cpp", "#include <cstdio>\nint value(){std::fflush(stdout);return 42;}\n");
  const auto newLibrary = engine.build(produce); check(newLibrary);
  const auto changedBytes = read(artifact(newLibrary, "base").path);
  require(changedBytes != original && changedBytes.size() == original.size(), "binary mutation fixture lost its equal-size transition");
  write(consumer.path / "vendor/payload-base.data", changedBytes); fs::last_write_time(consumer.path / "vendor/payload-base.data", baseTime);
  const auto changed = engine.build(request); check(changed); run(executable, 42);
  require(!compiled(changed), "shared dependency update recompiled unchanged consumer objects");
  write(consumer.path / "vendor/payload-base.data", original); fs::last_write_time(consumer.path / "vendor/payload-base.data", baseTime);
  const auto restored = engine.build(request); check(restored); run(executable, 41);
  require(!compiled(restored), "restored shared dependency recompiled unchanged objects");
  auto left = std::async(std::launch::async, [&] { return engine.build(request); });
  auto right = std::async(std::launch::async, [&] { return engine.build(request); });
  const auto l = left.get(), r = right.get(); check(l); check(r);
  require(l.execution.tasksRun == 0 && r.execution.tasksRun == 0, "concurrent runtime materialization repeated build tasks");
  // Existing runtime publication and $ORIGIN paths remain relocatable; neither
  // the upstream source files nor their original contexts may supply libraries.
  fs::copy_file(executable, relocated.path / "app");
  fs::copy(first.plan.buildRoot / ".vix-runtime", relocated.path / ".vix-runtime", fs::copy_options::recursive);
  fs::rename(consumer.path / "vendor", consumer.path / "hidden-vendor");
  fs::rename(first.plan.buildRoot, relocated.path / "hidden-backend");
  run(relocated.path / "app", 41);
  fs::rename(relocated.path / "hidden-backend", first.plan.buildRoot);
  fs::rename(consumer.path / "hidden-vendor", consumer.path / "vendor");
  const auto fail = [&](std::string text, std::string_view reason) {
    write(consumer.path / "vendor/vix.toml", text);
    const auto result = engine.build(request);
    if (result.success() || result.diagnostic.find(reason) == result.diagnostic.npos) std::cerr << result.diagnostic << '\n';
    require(!result.success() && result.execution.tasksRun == 0 && result.diagnostic.find(reason) != result.diagnostic.npos,
        "invalid shared import failed for the wrong reason or executed a consumer");
    write(consumer.path / "vendor/vix.toml", imports);
  };
  auto missing = imports; missing.erase(missing.find("uses={private")); fail(missing, "absent from the declared runtime closure");
  auto wrong = imports; wrong.replace(wrong.find("libvendor-upper.so.1"), std::string_view{"libvendor-upper.so.1"}.size(), "wrong.so.1"); fail(wrong, "SONAME");
  auto undeclaredSystem = imports; const auto systemField = std::string_view{"\"libc.so.6\","};
  undeclaredSystem.erase(undeclaredSystem.find(systemField), systemField.size()); fail(undeclaredSystem, "absent from the declared runtime closure: libc.so.6");
  auto unknown = imports; unknown.replace(unknown.find("libc.so.6"), std::string_view{"libc.so.6"}.size(), "libhidden.so.1");
  fail(unknown, "unsupported platform runtime dependency");
  auto conflict = imports + "[[targets]]\nname='collision'\nkind='shared'\nartifact='payload-base.data'\nruntime={name='libvendor-base.so.1',system=['libc.so.6']}\n";
  conflict.replace(conflict.find("uses={private=[\"base\"]}"), std::string_view{"uses={private=[\"base\"]}"}.size(), "uses={private=[\"base\",\"collision\"]}");
  fail(conflict, "runtime loader name conflicts");
  // A successful linker process does not prove that it retained the requested
  // runtime search contract. Observe the actual ELF before any publication.
  write(consumer.path / "main.cpp", "int answer();int helper();int main(){return answer()+helper()+0;}\n");
  {
    n::NativeBuildLock lock(consumer.path); require(lock.valid(), "cannot hold runtime proof fixture lock");
    const auto tools = n::native_toolchain_identity(consumer.path, VIX_ENGINE_TEST_COMPILER);
    const auto loaded = n::load_native_workspace(consumer.path); require(loaded.valid(), "cannot load runtime proof workspace");
    auto plan = n::plan_resolved_native_graph(loaded.value->projects.front().project, loaded.value->targets,
        consumer.path, first.plan.buildRoot, tools.compilerPath, tools.compilerVersion, "debug", SanitizerMode::None,
        loaded.value->targetIdentities.at("app"));
    require(plan.valid() && !plan.runtimeRequirements.empty(), "runtime proof was not recorded");
    bool removed = false;
    for (auto &task : plan.tasks)
      if (task.kind == BuildTaskKind::Link)
        for (std::size_t i = 0; i + 3 < task.command.size(); ++i)
          if (task.command[i] == "-Xlinker" && task.command[i + 1] == "-rpath" && task.command[i + 3].starts_with("$ORIGIN/.vix-runtime/"))
          { task.command.erase(task.command.begin() + static_cast<std::ptrdiff_t>(i), task.command.begin() + static_cast<std::ptrdiff_t>(i + 4)); removed = true; break; }
    const auto previous = sha256_file(executable); const auto result = engine.execute_native_plan(plan, Options{});
    require(removed && !result.success() && result.diagnostic.find("does not preserve its declared imported runtime closure") != result.diagnostic.npos &&
        sha256_file(executable) == previous && std::any_of(result.execution.taskResults.begin(), result.execution.taskResults.end(),
          [](const auto &task) { return task.started && task.taskId.starts_with("link:") && task.state == BuildTaskState::Done && task.exitCode == 0; }),
        "successful link without the required runtime path was published");
  }
  // An external process mutating a declared input during linking must not
  // publish an executable or successful-link proof for that mixed observation.
  write(consumer.path / "main.cpp", "int answer();int helper();int main(){return answer()+helper()+0;}\n");
  {
    n::NativeBuildLock lock(consumer.path); require(lock.valid(), "cannot hold build transaction lock");
    const auto tools = n::native_toolchain_identity(consumer.path, VIX_ENGINE_TEST_COMPILER);
    const auto parsed = n::load_native_workspace(consumer.path); require(parsed.valid(), "cannot load workspace for mutation fixture");
    const auto plan = n::plan_resolved_native_graph(parsed.value->projects.front().project, parsed.value->targets, consumer.path, first.plan.buildRoot,
        tools.compilerPath, tools.compilerVersion, "debug", SanitizerMode::None, parsed.value->targetIdentities.at("app"));
    require(plan.valid() && !plan.tasks.empty(), "cannot plan mutation fixture");
    const auto oldExecutable = sha256_file(executable); bool mutated = false;
    Options options; options.onEvent = [&](const Event &event) {
      if (!mutated && event.kind == EventKind::TaskStarted && event.taskId.starts_with("link:"))
      { write(consumer.path / "vendor/payload-base.data", changedBytes); fs::last_write_time(consumer.path / "vendor/payload-base.data", baseTime); mutated = true; }
    };
    const auto result = engine.execute_native_plan(plan, options);
    require(mutated && !result.success() && result.diagnostic.find("configuration input changed") != result.diagnostic.npos && sha256_file(executable) == oldExecutable,
        "runtime mutation certified an obsolete or mixed executable");
  }
  write(consumer.path / "vendor/payload-base.data", original); check(engine.build(request)); run(executable, 41);
  Root host;
  write(host.path / "vendor.data", original);
  write(host.path / "tool.cpp", R"(#include <cstdio>
#include <fstream>
#include <filesystem>
#include <thread>
#include <chrono>
int value();
int main(int argc,char **argv)
{
  if(argc==3)
  {
    {std::ofstream ready(argv[1]);ready<<"ready";}
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
    while(!std::filesystem::exists(argv[2]))
    {
      if(std::chrono::steady_clock::now()>deadline)return 99;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  return std::printf("#pragma once\ninline constexpr int generated=%d;\n",value())<0;
}
)");
  write(host.path / "unit.cpp", "#include <value.hpp>\nint main(){return generated;}\n");
  const auto hostManifest = std::string{R"(format=2
[project]
name="host-runtime"
[[targets]]
name="vendor"
kind="shared"
artifact="vendor.data"
artifact-role="host"
runtime={name="libvendor-base.so.1",system=["libc.so.6","libstdc++.so.6","libm.so.6","libgcc_s.so.1"]}
[[targets]]
name="tool"
kind="executable"
host-tool=true
sources=["tool.cpp"]
uses={private=["vendor"]}
[[generators]]
name="header"
tool={host-target="tool"}
outputs=["include/value.hpp"]
stdout-output="include/value.hpp"
[[targets]]
name="app"
kind="executable"
sources=["unit.cpp"]
generated-includes=[{generator="header",path="include",visibility="private"}]
)"};
  write(host.path / "vix.toml", hostManifest);
  NativeBuildRequest hostRequest; hostRequest.jobs = 2; hostRequest.projectRoot = host.path; hostRequest.compiler = VIX_ENGINE_TEST_COMPILER;
  hostRequest.host.compiler = VIX_ENGINE_TEST_COMPILER; hostRequest.target = "app";
  const auto hostFirst = engine.build(hostRequest); check(hostFirst); run(artifact(hostFirst, "app").path, 41);
  const auto hostWarm = engine.build(hostRequest); check(hostWarm);
  require(std::any_of(hostWarm.preparation.inputs.hostInputs.begin(), hostWarm.preparation.inputs.hostInputs.end(),
      [](const auto &snapshot) { return std::any_of(snapshot.configurationInputs.begin(), snapshot.configurationInputs.end(),
          [](const auto &input) { return input.maximumBytes == 64 * 1024 * 1024; }); }),
      "host execution lost bounded runtime verification after its preparation stage");
  require(hostWarm.execution.tasksRun == 0, "unchanged imported host dependency repeated generation or compilation");
  // Use the real task prepared by the host pipeline. Mutating the loader's
  // materialized bytes after input observation must not admit a generated set
  // under the identity of its unchanged import source/tool executable.
  const auto generatorTask = std::find_if(hostWarm.preparation.plan.tasks.begin(), hostWarm.preparation.plan.tasks.end(),
      [](const auto &task) { return task.kind == BuildTaskKind::Generate && task.generation; });
  require(generatorTask != hostWarm.preparation.plan.tasks.end(), "host pipeline did not expose its real generator task");
  fs::path loadedLibrary;
  for (const auto &snapshot : hostWarm.preparation.inputs.hostInputs)
    for (const auto &input : snapshot.configurationInputs)
      if (input.path.filename() == "libvendor-base.so.1" && input.path.parent_path().parent_path().filename() == ".vix-runtime") loadedLibrary = input.path;
  require(!loadedLibrary.empty(), "host runtime copy was not observed");
  Root synchronization;
  const auto ready = synchronization.path / "ready", release = synchronization.path / "release";
  Options mutation; mutation.tasks = {*generatorTask}; mutation.tasks.front().commandHash += "/runtime-input-mutation";
  mutation.tasks.front().command.push_back(ready.string()); mutation.tasks.front().command.push_back(release.string());
  mutation.tasks.front().timeout = std::chrono::seconds(20);
  auto running = std::async(std::launch::async, [&] { return engine.execute(mutation); });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!fs::exists(ready) && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  const bool changedDuringGeneration = fs::exists(ready);
  if (changedDuringGeneration)
  {
    // Linux's mapped text pages observe equal-size writes through the file
    // cache. Do not truncate a file currently mapped by the fixture process.
    std::fstream library(loadedLibrary, std::ios::binary | std::ios::in | std::ios::out);
    library.write(changedBytes.data(), static_cast<std::streamsize>(changedBytes.size())); library.flush();
    require(library.good(), "cannot mutate synchronized runtime fixture");
  }
  write(release, "continue"); const auto poisoned = running.get();
  if (poisoned.success() && !poisoned.taskResults.empty() && poisoned.taskResults.front().generatedFiles)
  {
    const auto &accepted = *poisoned.taskResults.front().generatedFiles;
    std::cerr << "incorrectly accepted generated output: " << read(accepted.directory / "include/value.hpp");
  }
  require(changedDuringGeneration && !poisoned.success() && !poisoned.taskResults.empty() && poisoned.taskResults.front().started &&
      !poisoned.taskResults.front().generatedFiles, "host generator admitted output under an unchanged-source key after its actual loader bytes changed");
  write(loadedLibrary, original); mutation.onEvent = {};
  const auto generationRetry = engine.execute(mutation);
  require(generationRetry.success() && generationRetry.tasksRun == 1 && generationRetry.taskResults.front().generatedFiles,
      "retry reused a poisoned generator cache result instead of executing with valid runtime inputs");
  const auto &generated = *generationRetry.taskResults.front().generatedFiles;
  require(read(generated.directory / "include/value.hpp").find("generated=41") != std::string::npos,
      "repaired host runtime reused a generated header from different runtime bytes");
  write(host.path / "vendor.data", changedBytes);
  const auto hostChanged = engine.build(hostRequest); check(hostChanged); run(artifact(hostChanged, "app").path, 42);
  write(host.path / "vendor.data", original);
  const auto hostRestored = engine.build(hostRequest); check(hostRestored); run(artifact(hostRestored, "app").path, 41);
  auto wrongRole = hostManifest; const auto role = std::string_view{"artifact-role=\"host\"\n"}; wrongRole.erase(wrongRole.find(role), role.size());
  write(host.path / "vix.toml", wrongRole); const auto incompatible = engine.build(hostRequest);
  require(!incompatible.success() && incompatible.execution.tasksRun == 0 && incompatible.diagnostic.find("role") != incompatible.diagnostic.npos,
      "target runtime import was executed as a host dependency");
}
