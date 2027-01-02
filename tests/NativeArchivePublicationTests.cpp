#include <vix/engine/Engine.hpp>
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
namespace
{
  void write(const fs::path &path, std::string_view text)
  { std::ofstream file(path, std::ios::binary); file << text; assert(file.good()); }
  void check(const NativeBuildResult &result)
  { if (!result.success()) std::cerr << result.diagnostic << '\n'; assert(result.success()); }
  void no_temporary_files(const fs::path &root)
  {
    for (const auto &entry : fs::recursive_directory_iterator(root / ".vix"))
      assert(entry.path().filename().string().find(".vix-tmp-") == std::string::npos);
  }
}
int main()
{
  const auto root = fs::temp_directory_path() / ("vix-archive-publication-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root);
  write(root / "vix.toml", R"(format=1
[project]
name="archive"
[[targets]]
name="core"
kind="static"
sources=["core.cpp"]
)");
  const auto source = root / "core.cpp";
  constexpr auto original = "int answer(){return 41;}\n";
  write(source, original);
  const auto timestamp = fs::last_write_time(source);
  NativeBuildRequest request; request.jobs = 2;
  request.projectRoot = root; request.profile = "release";
  request.compiler = VIX_ENGINE_TEST_COMPILER; request.target = "core";
  Engine engine;
  const auto first = engine.build(request);
  check(first);
  assert(first.plan.artifacts.size() == 1);
  const auto archive = first.plan.artifacts.front().path;
  process::Command members; members.argv = {"ar", "t", archive.string()};
  const auto listing = process::execute(members);
  assert(listing.success());
  if (listing.output != "core.cpp.0.o\n") std::cerr << "Unexpected archive member: " << listing.output;
  assert(listing.output == "core.cpp.0.o\n");
  const auto identity = sha256_file(archive);
  assert(identity);
  request.clean = true;
  check(engine.build(request));
  request.clean = false;
  assert(sha256_file(archive) == identity);
  const auto warm = engine.build(request);
  check(warm);
  assert(warm.plan.tasks.empty() && warm.execution.tasksRun == 0);
  // Legacy records cannot establish artifact ownership across interrupted colliding
  // publications. Preserve compilation objects but requalify the archive once.
  const fs::path receipt = archive.string() + ".vix-signature";
  const std::string currentPrefix = "native-link-publication-v3\n";
  for (const auto &oldPrefix : {"native-link-publication-v1\n", "native-link-publication-v2\n"})
  {
    std::ifstream evidence(receipt, std::ios::binary);
    std::string legacy{std::istreambuf_iterator<char>{evidence}, {}};
    evidence.close();
    assert(legacy.starts_with(currentPrefix));
    legacy.replace(0, currentPrefix.size(), oldPrefix);
    write(receipt, legacy);
    const auto qualified = engine.build(request);
    check(qualified);
    assert(qualified.plan.tasks.size() == 1 && qualified.plan.tasks.front().kind == BuildTaskKind::Archive);
    assert(sha256_file(archive) == identity);
    const auto qualifiedWarm = engine.build(request); check(qualifiedWarm);
    assert(qualifiedWarm.plan.tasks.empty());
  }

  write(source, "int answer(){return 42;}\n"); fs::last_write_time(source, timestamp);
  check(engine.build(request));
  assert(sha256_file(archive) != identity);
  write(source, original); fs::last_write_time(source, timestamp);
  const auto restored = engine.build(request);
  check(restored);
  assert(!restored.plan.cachedObjects.empty());
  assert(sha256_file(archive) == identity);
  assert(std::none_of(restored.plan.tasks.begin(), restored.plan.tasks.end(),
      [](const auto &task) { return task.kind == BuildTaskKind::Compile; }));
  fs::remove(archive);
  const auto missing = engine.build(request);
  check(missing);
  assert(missing.plan.tasks.size() == 1 && missing.plan.tasks.front().kind == BuildTaskKind::Archive);
  assert(sha256_file(archive) == identity);
  write(source, "#error expected compilation failure\n");
  const auto failed = engine.build(request);
  assert(!failed.success());
  assert(std::any_of(failed.execution.diagnostics.begin(), failed.execution.diagnostics.end(),
      [](const auto &finding) { return finding.title.find("expected compilation failure") != std::string::npos; }));
  assert(sha256_file(archive) == identity);
  no_temporary_files(root);
  write(source, original); fs::last_write_time(source, timestamp);
  check(engine.build(request));
  assert(sha256_file(archive) == identity);
  no_temporary_files(root);
  fs::remove_all(root);
}
