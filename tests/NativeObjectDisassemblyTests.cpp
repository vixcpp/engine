#include "EnvGuard.hpp"
#include <vix/engine/Engine.hpp>
#include <vix/engine/ContentHash.hpp>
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
        const auto candidate = fs::temp_directory_path() / ("vix object disassembly " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot create isolated object inspection fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  void write(const fs::path &path, std::string_view bytes)
  { std::ofstream file(path, std::ios::binary); file << bytes; require(file.good(), "cannot write object inspection fixture"); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.output << '\n';
    }
    require(result.success(), "native object inspection failed");
    require(result.plan.artifacts.empty(), "object inspection exposed a final artifact");
    for (const auto &task : result.plan.tasks)
      require(task.kind != BuildTaskKind::Link && task.kind != BuildTaskKind::Archive,
          "object inspection scheduled linkage or archiving");
  }
  std::size_t compilations(const NativeBuildResult &result)
  {
    return static_cast<std::size_t>(std::count_if(result.plan.tasks.begin(), result.plan.tasks.end(),
        [](const auto &task) { return task.kind == BuildTaskKind::Compile; }));
  }
}
int main()
{
  try
  {
    Root root, cache;
    tests::EnvGuard home("HOME"); home.set(cache.path.string());
    write(root.path / "vix.toml", R"(format=2
[project]
name="object-inspection"
[[targets]]
name="core"
kind="static"
sources=["first.cpp","second.cpp"]
)");
    write(root.path / "value.hpp", "inline constexpr int value=41;\n");
    write(root.path / "first.cpp", "#include \"value.hpp\"\nint first(){return value;}\n");
    write(root.path / "second.cpp", "int unavailable(); int second(){return unavailable();}\n");
    NativeBuildRequest request;
    request.projectRoot = root.path; request.compiler = VIX_ENGINE_TEST_COMPILER; request.target = "core"; request.jobs = 2;
    request.environment = n::NativeToolchainEnvironment{{{"PATH", vix::env::get_or("PATH")}}};
    request.controls.emit = n::parse_native_artifact_selection("object,disassembly").kinds;
    require(n::native_disassembly_uses_objects(request.controls) && !n::native_emission_requires_final_artifact(request.controls),
        "explicit object inspection implied final linkage");
    const auto first = Engine{}.build(request); check(first);
    require(first.emittedArtifacts.size() == 4 && first.plan.inspections.size() == 2 && compilations(first) == 2,
        "multiple objects or independent inspection tasks were lost");
    for (const auto &artifact : first.emittedArtifacts)
      if (artifact.category == n::NativeArtifactKind::disassembly)
      {
        const auto digest = sha256_file(artifact.source);
        require(digest && artifact.sourceContentIdentity == "sha256:" + *digest &&
            artifact.producer.find("native object") != std::string::npos && fs::file_size(artifact.path) != 0,
            "object report lost actual machine bytes or claimed final-artifact provenance");
      }
    const auto warm = Engine{}.build(request); check(warm);
    require(warm.execution.tasksRun == 0, "unchanged object inspection repeated compiler or inspector work");
    const auto stamp = fs::last_write_time(root.path / "value.hpp");
    write(root.path / "value.hpp", "inline constexpr int value=42;\n"); fs::last_write_time(root.path / "value.hpp", stamp);
    const auto changed = Engine{}.build(request); check(changed);
    require(compilations(changed) == 1, "a targeted header mutation recompiled an unrelated object");
    write(root.path / "value.hpp", "inline constexpr int value=41;\n"); fs::last_write_time(root.path / "value.hpp", stamp);
    const auto restored = Engine{}.build(request); check(restored);
    require(compilations(restored) == 0, "returning to a cached object forced recompilation");
    const auto report = std::find_if(restored.emittedArtifacts.begin(), restored.emittedArtifacts.end(),
        [](const auto &artifact) { return artifact.category == n::NativeArtifactKind::disassembly; });
    require(report != restored.emittedArtifacts.end(), "object report is absent after cache restoration");
    write(report->path, "damaged inspection\n");
    const auto repaired = Engine{}.build(request); check(repaired);
    require(repaired.execution.tasksRun == 1 && compilations(repaired) == 0,
        "corrupt object inspection was accepted or rebuilt unaffected objects");
    request.controls.linkerArguments = {"-lm"};
    const auto incoherent = Engine{}.build(request);
    require(!incoherent.success() && incoherent.execution.tasksRun == 0 && incoherent.diagnostic.find("linker arguments") != std::string::npos,
        "object inspection silently consumed linker arguments");
    request.controls = {};
    const auto archived = Engine{}.build(request);
    require(archived.success() && archived.plan.artifacts.size() == 1, "cannot produce the independent imported archive fixture");
    fs::create_directory(root.path / "provided");
    const auto importedFile = root.path / "provided/core.a";
    fs::copy_file(archived.plan.artifacts.front().path, importedFile);
    n::NativeProject imported;
    imported.format = 2; imported.name = "imported-inspection";
    n::NativeTarget target; target.name = "provided"; target.kind = n::TargetKind::static_library; target.artifact = "provided/core.a";
    imported.targets.push_back(target);
    request.sourceProject = imported; request.target = "provided";
    request.controls.emit = n::parse_native_artifact_selection("disassembly").kinds;
    const auto inspectedImport = Engine{}.build(request);
    if (!inspectedImport.success()) std::cerr << inspectedImport.diagnostic << '\n';
    require(inspectedImport.success() && inspectedImport.plan.tasks.empty() && inspectedImport.emittedArtifacts.size() == 1 &&
        inspectedImport.emittedArtifacts.front().source == importedFile &&
        inspectedImport.emittedArtifacts.front().producer.find("imported native archive") != std::string::npos,
        "imported archive inspection compiled, linked or lost provider provenance");
    const auto importDigest = sha256_file(importedFile);
    require(importDigest && inspectedImport.emittedArtifacts.front().sourceContentIdentity == "sha256:" + *importDigest,
        "imported archive inspection lost its actual content identity");
    const auto warmImport = Engine{}.build(request);
    require(warmImport.success() && warmImport.execution.tasksRun == 0,
        "unchanged imported archive inspection repeated tool work");
    std::cout << "native multi-object inspection, warm reuse, A-B-A and corruption recovery passed\n";
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
