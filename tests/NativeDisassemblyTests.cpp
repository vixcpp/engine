#include "EnvGuard.hpp"
#include <vix/engine/Engine.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/NativeBuildLock.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <future>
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
void require(bool condition, const char *message)
{
  if (!condition)
  {
    std::cerr << message << '\n';
    std::exit(1);
  }
}
struct Root
{
  fs::path path;
  Root()
  {
    for (unsigned attempt = 0; attempt < 100; ++attempt)
    {
      const auto candidate =
          fs::temp_directory_path() /
          ("vix disassembly " + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
           std::to_string(attempt));
      if (fs::create_directory(candidate))
      {
        path = fs::canonical(candidate);
        return;
      }
    }
    throw std::runtime_error("cannot create isolated disassembly fixture");
  }
  ~Root()
  {
    std::error_code ignored;
    fs::remove_all(path, ignored);
  }
};
void write(const fs::path &path, std::string_view data)
{
  fs::create_directories(path.parent_path());
  std::ofstream output(path, std::ios::binary);
  output << data;
  require(output.good(), "fixture write failed");
}
std::string read(const fs::path &path)
{
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>{input}, {}};
}
void check(const NativeBuildResult &result)
{
  if (!result.success())
  {
    std::cerr << result.diagnostic << '\n';
    for (const auto &task : result.execution.taskResults)
      std::cerr << task.output << '\n';
  }
  require(result.success(), "native disassembly failed");
}
const n::NativeEmittedArtifact &disassembly(const NativeBuildResult &result)
{
  const auto found =
      std::find_if(result.emittedArtifacts.begin(), result.emittedArtifacts.end(),
                   [](const auto &artifact) { return artifact.category == n::NativeArtifactKind::disassembly; });
  require(found != result.emittedArtifacts.end(), "requested disassembly was not emitted");
  return *found;
}
bool task(const NativeBuildResult &result, BuildTaskKind kind)
{
  return std::any_of(result.plan.tasks.begin(), result.plan.tasks.end(),
                     [&](const auto &value) { return value.kind == kind; });
}
void run(const fs::path &path, const fs::path &root, int expected)
{
  process::Command command;
  command.argv = {path.string()};
  command.workingDirectory = root;
  const auto result = process::execute(command);
  require(result.started && result.exitCode == expected, "inspected artifact has stale behavior");
}
} // namespace
int main()
{
  Root root, runtime, cache;
  tests::EnvGuard home("HOME"); home.set(cache.path.string());
  write(root.path / "value.hpp", "inline constexpr int value=41;\n");
  write(root.path / "core.cpp", "#include \"value.hpp\"\nint answer(){return value;}\n");
  write(root.path / "main.cpp", "#include <cstdio>\nint answer();int main(){if(auto "
                                "*f=std::fopen(\"executed\",\"w\"))std::fclose(f);return answer();}\n");
  write(root.path / "vix.toml", R"(format=2
[project]
name="disassembly"
[[targets]]
name="core"
kind="static"
sources=["core.cpp"]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["core"]}
[[targets]]
name="shared"
kind="shared"
shared-version={version="1.2.3",abi="1"}
sources=["core.cpp"]
)");
  NativeBuildRequest request; request.jobs = 2;
  request.projectRoot = root.path;
  request.target = "app";
  request.compiler = VIX_ENGINE_TEST_COMPILER;
  request.controls.emit = n::parse_native_artifact_selection("disassembly").kinds;
  Engine engine;
  const auto first = engine.build(request);
  check(first);
  const auto &report = disassembly(first);
  require(first.emittedArtifacts.size() == 1 && first.plan.inspections.size() == 1 && !report.contentIdentity.empty(),
          "inspection did not stay scoped to its selected target");
  require(read(report.path).find("<main>") != std::string::npos && report.producer.find("objdump") != std::string::npos,
          "disassembly did not contain machine instructions and their actual tool provenance");
  require(!fs::exists(root.path / "executed"), "disassembly implicitly executed the target program");
  const auto digest = sha256_file(report.source);
  require(digest && report.sourceContentIdentity == "sha256:" + *digest &&
              report.toolchainIdentity.find("inspection-tool-sha256:") != std::string::npos,
          "inspection lost the identities of its actual machine input or tool");
  require(std::any_of(first.execution.taskResults.begin(), first.execution.taskResults.end(),
                      [](const auto &value)
                      {
                        return value.taskId.starts_with("inspect:disassembly:") && value.generatedFiles &&
                               value.state == BuildTaskState::Done;
                      }),
          "inspection did not use an ordinary Engine generated-file task");
  run(report.source, runtime.path, 41);
  const auto warm = engine.build(request);
  check(warm);
  require(warm.execution.tasksRun == 0 && warm.execution.tasksSkipped >= 1 && disassembly(warm).path == report.path,
          "unchanged disassembly repeated compiler, linker or inspector work");
  const auto stamp = fs::last_write_time(root.path / "value.hpp");
  write(root.path / "value.hpp", "inline constexpr int value=42;\n");
  fs::last_write_time(root.path / "value.hpp", stamp);
  const auto changed = engine.build(request);
  check(changed);
  run(disassembly(changed).source, runtime.path, 42);
  require(disassembly(changed).sourceContentIdentity != report.sourceContentIdentity,
          "new machine input reused an obsolete inspection identity");
  write(root.path / "value.hpp", "inline constexpr int value=41;\n");
  fs::last_write_time(root.path / "value.hpp", stamp);
  const auto restored = engine.build(request);
  check(restored);
  run(disassembly(restored).source, runtime.path, 41);
  require(!task(restored, BuildTaskKind::Compile) && task(restored, BuildTaskKind::Link),
          "cached source return left an obsolete executable or recompiled objects");
  const auto ready = engine.build(request);
  check(ready);
  const auto machineIdentity = sha256_file(disassembly(ready).source);
  {
    n::NativeBuildLock lock(root.path);
    require(lock.valid(), "cannot hold fixture build lock");
    auto broken = ready.plan;
    broken.inspections.front().task.command = {broken.inspections.front().task.command.front(),
                                               "--vix-invalid-inspector-option", "{input:0}"};
    Options options;
    const auto failed = engine.execute_native_plan(broken, options);
    require(!failed.success() && failed.emittedArtifacts.empty() &&
                sha256_file(disassembly(ready).source) == machineIdentity &&
                std::any_of(failed.execution.taskResults.begin(), failed.execution.taskResults.end(),
                            [](const auto &value)
                            { return value.taskId.starts_with("inspect:") && value.started && value.exitCode != 0; }),
            "inspector failure certified output, hid its status or damaged the linked binary");
  }
  const auto retried = engine.build(request);
  check(retried);
  require(retried.execution.tasksRun == 0, "failed inspector invalidated successful compiler/linker evidence");
  auto damaged = read(disassembly(retried).path);
  require(!damaged.empty(), "inspection fixture is empty");
  damaged.front() = damaged.front() == 'X' ? 'Y' : 'X';
  write(disassembly(retried).path, damaged);
  const auto repaired = engine.build(request);
  check(repaired);
  require(repaired.execution.tasksRun == 1 && !task(repaired, BuildTaskKind::Compile) &&
              !task(repaired, BuildTaskKind::Link) &&
              read(disassembly(repaired).path).find("<main>") != std::string::npos,
          "corrupt inspection was accepted or needlessly rebuilt its machine input");
  auto left = std::async(std::launch::async, [&] { return engine.build(request); });
  auto right = std::async(std::launch::async, [&] { return engine.build(request); });
  const auto concurrentLeft = left.get(), concurrentRight = right.get();
  check(concurrentLeft);
  check(concurrentRight);
  require(concurrentLeft.execution.tasksRun == 0 && concurrentRight.execution.tasksRun == 0,
          "compatible concurrent inspection repeated work or lost publication evidence");
  request.profile = "release";
  const auto release = engine.build(request);
  check(release);
  run(disassembly(release).source, runtime.path, 41);
  require(release.context.id != first.context.id && release.context.backendDir != first.context.backendDir,
          "inspection merged incompatible profile contexts");
  request.controls.emit = n::parse_native_artifact_selection("artifact,assembly,disassembly,link-map").kinds;
  const auto combined = engine.build(request);
  check(combined);
  require(combined.emittedArtifacts.size() == 4 && read(disassembly(combined).path).find("<main>") != std::string::npos,
          "combined requests lost the distinction between compiler listing, linked artifact, map and disassembly");
  request.controls.emit = n::parse_native_artifact_selection("disassembly").kinds;
  request.target = "core";
  const auto archive = engine.build(request);
  check(archive);
  require(disassembly(archive).source.extension() == ".a" &&
      disassembly(archive).producer.find("archive") != std::string::npos &&
      read(disassembly(archive).path).find("answer") != std::string::npos,
      "native archive inspection lost its member code or actual input provenance");
  request.target = "shared";
  const auto shared = engine.build(request);
  check(shared);
  require(!read(disassembly(shared).path).empty(), "shared-library disassembly was not produced");
  for (const auto *mutation : {"alias", "receipt", "dependency"})
  {
    request.target = std::string_view{mutation} == "dependency" ? "app" : "shared";
    const auto builtInput = engine.build(request);
    check(builtInput);
    const auto prepared = engine.build(request);
    check(prepared);
    require(prepared.plan.tasks.empty(), "inspection mutation fixture did not obtain a fresh cache-only plan");
    const auto selected =
        std::find_if(prepared.plan.artifacts.begin(), prepared.plan.artifacts.end(), [&](const auto &value)
                     { return value.target == (std::string_view{mutation} == "dependency" ? "core" : "shared"); });
    require(selected != prepared.plan.artifacts.end() &&
                prepared.plan.inputSnapshot.artifactContents.contains(selected->path),
            "inspection plan did not retain the validated runtime artifact evidence");
    {
      n::NativeBuildLock lock(root.path);
      require(lock.valid(), "cannot hold inspection mutation lock");
      auto observed = prepared.plan;
      observed.inspections.front().task.commandHash += std::string{"/mutation/"} + mutation;
      bool changedDuringInspection = false;
      Options options;
      options.onEvent = [&](const Event &event)
      {
        if (event.kind != EventKind::TaskStarted || !event.taskId.starts_with("inspect:"))
          return;
        changedDuringInspection = true;
        if (std::string_view{mutation} == "alias")
        {
          fs::remove(selected->aliases.front());
          fs::create_symlink(selected->path, selected->aliases.front());
        }
        else if (std::string_view{mutation} == "receipt")
          write(selected->path.string() + ".vix-signature", "invalid");
        else
          write(selected->path, "corrupted archive");
      };
      const auto rejected = engine.execute_native_plan(observed, options);
      const auto expected = std::string_view{mutation} == "alias"     ? "artifact alias changed"
                            : std::string_view{mutation} == "receipt" ? "publication record changed"
                                                                      : "published artifact changed";
      if (rejected.success() || rejected.diagnostic.find(expected) == std::string::npos)
      {
        std::cerr << "inspection mutation=" << mutation << " changed=" << changedDuringInspection
                  << " success=" << rejected.success() << " diagnostic=" << rejected.diagnostic << '\n';
        for (const auto &value : rejected.execution.taskResults)
          std::cerr << value.taskId << " state=" << static_cast<int>(value.state) << " started=" << value.started
                    << " code=" << value.exitCode << '\n';
      }
      require(changedDuringInspection && !rejected.success() && rejected.emittedArtifacts.empty() &&
                  rejected.diagnostic.find(expected) != std::string::npos &&
                  std::any_of(rejected.execution.taskResults.begin(), rejected.execution.taskResults.end(),
                              [](const auto &value)
                              {
                                return value.taskId.starts_with("inspect:") && value.started &&
                                       value.state == BuildTaskState::Done && value.exitCode == 0;
                              }),
              "a successful inspector certified an altered dependency, alias or successful-link receipt");
    }
    const auto repairedInput = engine.build(request);
    check(repairedInput);
    require(!task(repairedInput, BuildTaskKind::Compile), "inspection mutation recovery recompiled valid objects");
  }

  Root memory, storage;
  write(memory.path / "unit.cpp", "int main(){return 41;}\n");
  NativeBuildRequest standalone; standalone.jobs = 2;
  standalone.projectRoot = memory.path;
  standalone.stateDirectory = storage.path;
  standalone.compiler = VIX_ENGINE_TEST_COMPILER;
  standalone.target = "source";
  n::NativeProject model;
  model.format = 2;
  model.name = "source";
  n::NativeTarget unit;
  unit.name = "source";
  unit.sources = {"unit.cpp"};
  model.targets.push_back(unit);
  standalone.sourceProject = model;
  standalone.controls.emit = n::parse_native_artifact_selection("disassembly").kinds;
  standalone.outputPath = storage.path / "machine listing with spaces.txt";
  const auto published = engine.build(standalone);
  check(published);
  require(disassembly(published).path == *standalone.outputPath &&
              read(*standalone.outputPath).find("<main>") != std::string::npos && !fs::exists(memory.path / ".vix"),
          "scalar inspection publication failed or polluted the source tree");
  const auto publishedWarm = engine.build(standalone);
  check(publishedWarm);
  require(publishedWarm.execution.tasksRun == 0, "unchanged scalar disassembly repeated work");

  // First-build headers are discovered by the compiler, after planning. A
  // later inspection cannot certify an artifact if that closure has changed.
  Root changing;
  write(changing.path / "value.hpp", "inline constexpr int value=41;\n");
  write(changing.path / "unit.cpp", "#include \"value.hpp\"\nint main(){return value;}\n");
  n::NativeBuildControls controls;
  controls.emit = n::parse_native_artifact_selection("disassembly").kinds;
  const auto toolchain = n::native_toolchain_identity(changing.path, VIX_ENGINE_TEST_COMPILER);
  const auto coldPlan = n::plan_native_project(model, changing.path, changing.path / ".vix" / "inspection-fixture",
                                               toolchain.compilerPath, toolchain.compilerVersion, "debug",
                                               SanitizerMode::None, "source", {}, {}, std::nullopt, nullptr, nullptr,
                                               nullptr, nullptr, nullptr, n::NativeBuildRole::target, &controls);
  require(coldPlan.valid(), "cannot plan cold inspection mutation fixture");
  {
    n::NativeBuildLock lock(changing.path);
    require(lock.valid(), "cannot hold cold fixture build lock");
    bool changedDuringInspection = false;
    Options options;
    options.onEvent = [&](const Event &event)
    {
      if (event.kind == EventKind::TaskStarted && event.taskId.starts_with("inspect:"))
      {
        write(changing.path / "value.hpp", "inline constexpr int value=42;\n");
        changedDuringInspection = true;
      }
    };
    const auto invalidated = engine.execute_native_plan(coldPlan, options);
    require(changedDuringInspection && !invalidated.success() && invalidated.emittedArtifacts.empty() &&
                invalidated.diagnostic.find("source input changed") != std::string::npos,
            "source changed during inspection was certified using a stale first-build dependency observation");
  }
  Root coldAlias;
  write(coldAlias.path / "library.cpp", "int answer(){return 41;}\n");
  n::NativeProject coldModel;
  coldModel.format = 2;
  coldModel.name = "cold-inspection";
  n::NativeTarget coldLibrary;
  coldLibrary.name = "library";
  coldLibrary.kind = n::TargetKind::shared_library;
  coldLibrary.sources = {"library.cpp"};
  coldLibrary.sharedVersion = n::NativeSharedVersion{"1.2.3", "1"};
  coldModel.targets.push_back(coldLibrary);
  const auto coldTools = n::native_toolchain_identity(coldAlias.path, VIX_ENGINE_TEST_COMPILER);
  const auto coldAliasPlan = n::plan_native_project(
      coldModel, coldAlias.path, coldAlias.path / ".vix" / "inspection-fixture", coldTools.compilerPath,
      coldTools.compilerVersion, "debug", SanitizerMode::None, "library", {}, {}, std::nullopt, nullptr, nullptr,
      nullptr, nullptr, nullptr, n::NativeBuildRole::target, &controls);
  require(coldAliasPlan.valid() && !coldAliasPlan.publications.empty() &&
              coldAliasPlan.inputSnapshot.artifactAliases.empty(),
          "cold alias fixture did not exercise newly published evidence");
  {
    n::NativeBuildLock lock(coldAlias.path);
    require(lock.valid(), "cannot hold cold alias fixture lock");
    bool changedDuringInspection = false;
    Options options;
    options.onEvent = [&](const Event &event)
    {
      if (event.kind != EventKind::TaskStarted || !event.taskId.starts_with("inspect:"))
        return;
      const auto &value = coldAliasPlan.artifacts.front();
      require(!value.aliases.empty() && fs::is_symlink(value.aliases.front()),
              "cold inspector ran before complete library publication");
      fs::remove(value.aliases.front());
      fs::create_symlink(value.path, value.aliases.front());
      changedDuringInspection = true;
    };
    const auto invalidated = engine.execute_native_plan(coldAliasPlan, options);
    require(changedDuringInspection && !invalidated.success() && invalidated.emittedArtifacts.empty() &&
                invalidated.diagnostic.find("artifact alias changed") != std::string::npos &&
                std::any_of(invalidated.execution.taskResults.begin(), invalidated.execution.taskResults.end(),
                            [](const auto &value)
                            {
                              return value.taskId.starts_with("inspect:") && value.started &&
                                     value.state == BuildTaskState::Done && value.exitCode == 0;
                            }),
            "cold publication did not retain its real successful evidence through inspection");
  }
}
