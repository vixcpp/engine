#include <vix/engine/Engine.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/Process.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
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
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        auto candidate = fs::temp_directory_path() / ("vix link map " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim isolated link map fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &path, std::string_view text)
  { fs::create_directories(path.parent_path()); std::ofstream file(path, std::ios::binary); file << text; require(file.good(), "fixture write failed"); }
  std::string read(const fs::path &path)
  { std::ifstream file(path, std::ios::binary); return {std::istreambuf_iterator<char>{file}, {}}; }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    { std::cerr << result.diagnostic << '\n'; for (const auto &task : result.execution.taskResults) std::cerr << task.output; }
    require(result.success(), "native link map build failed");
  }
  bool task(const NativeBuildResult &result, BuildTaskKind kind)
  { return std::any_of(result.plan.tasks.begin(), result.plan.tasks.end(), [&](const auto &value) { return value.kind == kind; }); }
  void run(const fs::path &path, int expected)
  { process::Command command; command.argv = {path.string()}; const auto result = process::execute(command); require(result.started && result.exitCode == expected, "mapped artifact has stale behavior"); }
  const n::NativeEmittedArtifact &map(const NativeBuildResult &result)
  {
    const auto found = std::find_if(result.emittedArtifacts.begin(), result.emittedArtifacts.end(), [](const auto &value) { return value.category == n::NativeArtifactKind::link_map; });
    require(found != result.emittedArtifacts.end() && !found->contentIdentity.empty(), "verified linker map was not returned"); return *found;
  }
  n::NativeBuildPlan link_only_plan(const NativeBuildResult &built)
  {
    auto plan = built.plan;
    std::erase_if(plan.publications, [](const auto &value) { return value.compileObject || value.additionalOutputs.empty(); });
    if (plan.publications.size() != 1 || plan.publications.front().additionalOutputs.size() != 1)
    {
      std::cerr << "retained link publications: " << plan.publications.size() << '\n';
      for (const auto &publication : built.plan.publications)
        std::cerr << publication.taskId << " compile=" << publication.compileObject << " associated=" << publication.additionalOutputs.size() << '\n';
    }
    require(plan.publications.size() == 1 && plan.publications.front().additionalOutputs.size() == 1,
        "fixture does not exercise one associated link output");
    for (auto &input : plan.publications.front().linkInputs)
    { input.actualPath = input.stablePath; input.contentIdentityAtPlan.clear(); }
    return plan;
  }
}
int main()
{
  Root root;
  write(root.path / "value.hpp", "inline constexpr int value=41;\n");
  write(root.path / "value.cpp", "#include \"value.hpp\"\nint answer(){return value;}\n");
  write(root.path / "main.cpp", "int answer();int main(){return answer();}\n");
  write(root.path / "vix.toml", R"(format=2
[project]
name="link-map"
[[targets]]
name="core"
kind="static"
sources=["value.cpp"]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["core"]}
[[targets]]
name="shared"
kind="shared"
sources=["value.cpp"]
)" );
  NativeBuildRequest request; request.projectRoot = root.path; request.target = "app";
  request.compiler = VIX_ENGINE_TEST_COMPILER; request.jobs = 2;
  request.controls.emit = n::parse_native_artifact_selection("link-map").kinds;
  request.controls.linkerArguments = {"-Wl,--as-needed"};
  Engine engine;
  const auto first = engine.build(request); check(first);
  require(first.emittedArtifacts.size() == 1 && task(first, BuildTaskKind::Link), "map-only emission skipped its necessary link or exposed an unrequested binary");
  const auto mapPath = map(first).path;
  require(read(mapPath).find("main") != std::string::npos && map(first).producer.find("same successful") != std::string::npos,
      "map lacks actual linker symbols or its precise provenance");
  const auto app = std::find_if(first.plan.artifacts.begin(), first.plan.artifacts.end(), [](const auto &value) { return value.target == "app"; });
  require(app != first.plan.artifacts.end(), "map emission has no linked artifact");
  const auto binary = app->path;
  run(binary, 41);
  const auto binaryIdentity = sha256_file(binary);
  const auto receipt = fs::path{binary.string() + ".vix-signature"};
  const auto firstReceipt = read(receipt), firstMap = read(mapPath);
  require(firstReceipt.starts_with("native-link-publication-v4\n"), "associated output has no complete publication receipt");
  const auto warm = engine.build(request); check(warm);
  require(warm.execution.tasksRun == 0, "unchanged map emission repeated work");
  auto left = std::async(std::launch::async, [&] { return engine.build(request); });
  auto right = std::async(std::launch::async, [&] { return engine.build(request); });
  const auto concurrentLeft = left.get(), concurrentRight = right.get();
  check(concurrentLeft); check(concurrentRight);
  require(concurrentLeft.execution.tasksRun == 0 && concurrentRight.execution.tasksRun == 0,
      "concurrent compatible map builds repeated work or lost success evidence");


  // A successful process status cannot certify a partial associated output set.
  auto incomplete = link_only_plan(first);
  write(incomplete.publications.front().temporaryPath, read(binary));
  ExecutionResult successful; successful.status = ExecutionStatus::Succeeded; successful.exitCode = 0;
  std::string diagnostic;
  require(!n::publish_native_plan_outputs(incomplete, successful, diagnostic) && diagnostic.find("associated output") != std::string::npos,
      "missing staged map was certified as a successful link");
  require(sha256_file(binary) == binaryIdentity && read(mapPath) == firstMap && read(receipt) == firstReceipt,
      "partial output validation damaged a previously published link");

  auto cancelledPlan = link_only_plan(first);
  write(cancelledPlan.publications.front().temporaryPath, read(binary));
  write(cancelledPlan.publications.front().additionalOutputs.front().temporaryPath, firstMap);
  std::atomic<bool> stopped{true}; Options options; options.stopRequested = &stopped;
  const auto cancelled = engine.execute_native_plan(cancelledPlan, options);
  require(!cancelled.success() && cancelled.execution.status == ExecutionStatus::Cancelled &&
      read(receipt) == firstReceipt && read(mapPath) == firstMap,
      "cancelled map operation certified or damaged a pending output set");

  const auto mapTime = fs::last_write_time(mapPath);
  auto corrupted = firstMap; corrupted.front() = corrupted.front() == 'X' ? 'Y' : 'X';
  write(mapPath, corrupted); fs::last_write_time(mapPath, mapTime);
  const auto repaired = engine.build(request); check(repaired);
  require(task(repaired, BuildTaskKind::Link) && !task(repaired, BuildTaskKind::Compile), "same-size map corruption was accepted or recompiled objects unnecessarily");
  const auto verifiedMap = read(mapPath);
  fs::remove(mapPath);
  const auto missing = engine.build(request); check(missing);
  require(task(missing, BuildTaskKind::Link) && !task(missing, BuildTaskKind::Compile), "missing map did not relink from valid objects");

  const auto stamp = fs::last_write_time(root.path / "value.hpp");
  write(root.path / "value.hpp", "inline constexpr int value=42;\n"); fs::last_write_time(root.path / "value.hpp", stamp);
  check(engine.build(request)); run(binary, 42);
  write(root.path / "value.hpp", "inline constexpr int value=41;\n"); fs::last_write_time(root.path / "value.hpp", stamp);
  const auto restored = engine.build(request); check(restored); run(binary, 41);
  require(task(restored, BuildTaskKind::Link) && !task(restored, BuildTaskKind::Compile), "cached object return left a stale mapped artifact");

  const auto beforeFailure = read(mapPath);
  write(root.path / "main.cpp", "int missing();int main(){return missing();}\n");
  const auto failed = engine.build(request);
  require(!failed.success() && task(failed, BuildTaskKind::Link) && failed.emittedArtifacts.empty() && read(mapPath) == beforeFailure,
      "failed linkage certified or replaced a linker map");
  run(binary, 41);
  write(root.path / "main.cpp", "int answer();int main(){return answer();}\n");
  const auto recovered = engine.build(request); check(recovered); run(binary, 41);

  // A plan predating the main.cpp mutations must not authorize publication,
  // even when its original source bytes and valid final artifact have returned.
  auto stale = link_only_plan(first);
  write(stale.publications.front().temporaryPath, read(binary));
  write(stale.publications.front().additionalOutputs.front().temporaryPath, verifiedMap);
  const auto beforeStale = read(receipt);
  require(!n::publish_native_plan_outputs(stale, successful, diagnostic) &&
      diagnostic.find("native compiler lookup input changed") != std::string::npos && read(receipt) == beforeStale,
      "a stale source observation authorized publication after source mutations");

  // Claim a current link plan without changing sources or compilation objects.
  // Missing receipt evidence deliberately requires one qualifying linkage.
  fs::remove(receipt);
  const auto publicationReference = engine.build(request); check(publicationReference);
  require(task(publicationReference, BuildTaskKind::Link) && !task(publicationReference, BuildTaskKind::Compile),
      "fresh publication fixture did not requalify linkage from unchanged objects");

  // Simulate a destination obstruction after the process produced both files.
  auto obstructed = link_only_plan(publicationReference);
  const auto &publication = obstructed.publications.front();
  write(publication.temporaryPath, read(binary));
  write(publication.additionalOutputs.front().temporaryPath, verifiedMap);
  fs::remove(mapPath); fs::create_directory(mapPath);
  const bool obstructionPublished = n::publish_native_plan_outputs(obstructed, successful, diagnostic);
  if (obstructionPublished || diagnostic.find("cannot publish native associated") == std::string::npos)
    std::cerr << "Unexpected associated publication result: " << diagnostic << '\n';
  require(!obstructionPublished && diagnostic.find("cannot publish native associated") != std::string::npos,
      "associated output publication failure was not observed");
  require(!fs::exists(receipt), "failed associated publication retained a success certificate");
  fs::remove(mapPath);
  const auto retried = engine.build(request); check(retried); run(binary, 41);
  require(task(retried, BuildTaskKind::Link) && !task(retried, BuildTaskKind::Compile), "missing success evidence did not cause a necessary retry");
  write(receipt, "invalid receipt\n");
  const auto invalid = engine.build(request); check(invalid);
  require(task(invalid, BuildTaskKind::Link), "invalid associated receipt certified stale results");
  const auto qualifiedWarm = engine.build(request); check(qualifiedWarm);
  require(qualifiedWarm.execution.tasksRun == 0, "qualified map did not return to a no-work build");

  request.controls.linkerArguments.clear(); request.target = "core";
  const auto archive = engine.build(request);
  require(!archive.success() && archive.execution.tasksRun == 0 && archive.diagnostic.find("not an archive") != std::string::npos,
      "static archiving was treated as a map-producing link");
  request.target = "shared";
  const auto shared = engine.build(request); check(shared);
  require(!read(map(shared).path).empty(), "shared-library map is missing");
  Root collision;
  write(collision.path / "core.cpp", "int answer(){return 41;}\n");
  write(collision.path / "main.cpp", "int answer();int main(){return answer();}\n");
  write(collision.path / "vix.toml", R"(format=2
[project]
name="map-staging-collision"
[[targets]]
name="core"
kind="shared"
sources=["core.cpp"]
[[targets]]
name="libcore.so.map"
kind="executable"
sources=["main.cpp"]
uses={private=["core"]}
)");
  request.projectRoot = collision.path; request.target.reset();
  const auto disjoint = engine.build(request); check(disjoint);
  require(disjoint.emittedArtifacts.size() == 2, "default targets lost one independently produced map");
  for (const auto &item : disjoint.plan.artifacts)
    if (item.kind == n::TargetKind::executable) run(item.path, 41);
  const auto disjointWarm = engine.build(request); check(disjointWarm);
  require(disjointWarm.execution.tasksRun == 0, "associated staging name collision caused repeated work");

}
