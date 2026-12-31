#include <vix/engine/Engine.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/Process.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include <algorithm>
#include <atomic>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace fs = std::filesystem;
namespace e = vix::engine;
namespace n = e::native;
namespace
{
  void require(bool condition, std::string_view message)
  { if (!condition) throw std::runtime_error(std::string{message}); }

  void write(const fs::path &file, std::string_view contents)
  {
    fs::create_directories(file.parent_path());
    std::ofstream output(file, std::ios::binary); output << contents;
    require(output.good(), "cannot write verified-input fixture");
  }

  fs::path utf8_path(std::string_view value)
  {
    std::u8string bytes;
    for (const char byte : value) bytes.push_back(static_cast<char8_t>(static_cast<unsigned char>(byte)));
    return fs::path{bytes};
  }

  std::string utf8_text(const fs::path &file)
  {
    const auto bytes = file.generic_u8string();
    return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
  }

  void check(const e::NativeBuildResult &built)
  {
    if (!built.success())
    {
      std::cerr << built.diagnostic << '\n';
      for (const auto &task : built.execution.taskResults) std::cerr << task.output;
    }
    require(built.success(), "native verified-input build failed");
  }

  fs::path program(const e::NativeBuildResult &built)
  {
    const auto found = std::find_if(built.plan.artifacts.begin(), built.plan.artifacts.end(),
        [](const auto &artifact) { return artifact.target == "app"; });
    require(found != built.plan.artifacts.end(), "verified-input executable missing");
    return found->path;
  }

  void output(const fs::path &file, std::string_view expected)
  {
    e::process::Command command; command.argv = {utf8_text(file)};
    const auto ran = e::process::execute(command);
    require(ran.success() && ran.output == expected, "verified-input executable has stale contents");
  }

  bool matches(const std::vector<n::NativeBuildInputSnapshot> &snapshots)
  {
    require(!snapshots.empty(), "successful input snapshot was not returned");
    for (const auto &snapshot : snapshots)
    {
      std::string issue;
      if (!n::native_input_snapshot_matches(snapshot, issue)) return false;
    }
    return true;
  }

  bool contains(const std::vector<n::NativeBuildInputSnapshot> &snapshots, const fs::path &file)
  {
    return std::any_of(snapshots.begin(), snapshots.end(), [&](const auto &snapshot) {
      return snapshot.files.contains(file) || std::any_of(snapshot.configurationInputs.begin(), snapshot.configurationInputs.end(),
          [&](const auto &input) { return input.path == file; });
    });
  }

  void source_contract()
  {
    n::detail::CompilerToolQueryDirectory temporary;
    require(!temporary.path.empty(), "cannot create input snapshot fixture");
    const auto root = temporary.path;
    const std::string manifest = "format=2\n[project]\nname=\"verified-inputs\"\n[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\n";
    const std::string source = "#include <cstdio>\n#include \"value.hpp\"\nint main(){std::printf(\"%d\\n\",value);}\n";
    write(root / "vix.toml", manifest);
    write(root / "main.cpp", "#include <cstdio>\nint main(){std::puts(\"41\");}\n");
    write(root / "value.hpp", "inline constexpr int value=42;\n");
    e::Engine engine; e::NativeBuildRequest request;
    request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER;
    request.profile = "release"; request.jobs = 1;
    const auto ordinary = engine.build(request); check(ordinary);
    require(ordinary.verifiedInputSnapshots.empty(), "ordinary build retained unrequested snapshots");
    request.controls.retainInputSnapshots = true;
    const auto observedWarm = engine.build(request); check(observedWarm);
    require(observedWarm.plan.tasks.empty() && matches(observedWarm.verifiedInputSnapshots),
        "snapshot selection invalidated a compatible ordinary build");
    write(root / "main.cpp", source);
    std::vector<n::NativeBuildInputSnapshot> retained;
    fs::path executable;
    {
      const auto cold = engine.build(request); check(cold); output(program(cold), "42\n");
      require(!cold.plan.tasks.empty() && contains(cold.verifiedInputSnapshots, root / "main.cpp") &&
          contains(cold.verifiedInputSnapshots, root / "value.hpp") && contains(cold.verifiedInputSnapshots, root / "vix.toml"),
          "cold evidence lost a newly discovered dependency or manifest");
      executable = program(cold); retained = cold.verifiedInputSnapshots;
    }
    require(matches(retained), "returned snapshots borrow destroyed build-result data");
    const auto identity = e::sha256_file(executable);
    const auto warm = engine.build(request); check(warm);
    require(warm.plan.tasks.empty() && matches(warm.verifiedInputSnapshots), "verified build did redundant warm work");
    write(root / "vix.toml", manifest + "# changed\n");
    require(!matches(retained), "returned evidence ignored changed manifest bytes");
    write(root / "vix.toml", manifest);
    const auto stamp = fs::last_write_time(root / "value.hpp");
    write(root / "value.hpp", "inline constexpr int value=43;\n");
    fs::last_write_time(root / "value.hpp", stamp);
    require(!matches(retained), "same-size/restored-time dependency change reused returned evidence");
    e::Options options; options.jobs = 1;
    const auto stale = engine.execute_native_plan(warm.plan, options);
    require(!stale.success() && stale.execution.tasksRun == 0 && stale.verifiedInputSnapshots.empty() &&
        e::sha256_file(executable) == identity, "stale snapshot plan published or certified an artifact");
    const auto changed = engine.build(request); check(changed); output(program(changed), "43\n");
    write(root / "value.hpp", "inline constexpr int value=42;\n"); fs::last_write_time(root / "value.hpp", stamp);
    const auto restored = engine.build(request); check(restored); output(program(restored), "42\n");
    require(std::none_of(restored.plan.tasks.begin(), restored.plan.tasks.end(),
        [](const auto &task) { return task.kind == e::BuildTaskKind::Compile; }) && matches(restored.verifiedInputSnapshots),
        "cached source restoration recompiled or returned invalid snapshots");
    write(root / "main.cpp", "int main( { invalid syntax }\n");
    const auto failed = engine.build(request);
    require(!failed.success() && failed.verifiedInputSnapshots.empty() && e::sha256_file(executable) == identity,
        "compilation failure certified inputs or replaced a valid executable");
    write(root / "main.cpp", "extern int missing_verified_input_symbol();int main(){return missing_verified_input_symbol();}\n");
    const auto failedLink = engine.build(request);
    require(!failedLink.success() && failedLink.verifiedInputSnapshots.empty() && e::sha256_file(executable) == identity,
        "link failure certified inputs or replaced a valid executable");
    write(root / "main.cpp", source);
    const auto recovered = engine.build(request); check(recovered);
    require(recovered.plan.tasks.empty() && matches(recovered.verifiedInputSnapshots), "failed build lost compatible published evidence");
    request.controls.retainInputSnapshots = false;
    const auto disabled = engine.build(request); check(disabled);
    require(disabled.plan.tasks.empty() && disabled.verifiedInputSnapshots.empty(), "disabling snapshots changed cache identity");
    request.controls.retainInputSnapshots = true;
    request.controls.emit = n::parse_native_artifact_selection("object").kinds;
    const auto intermediate = engine.build(request); check(intermediate);
    const auto object = std::find_if(intermediate.emittedArtifacts.begin(), intermediate.emittedArtifacts.end(),
        [](const auto &artifact) { return artifact.category == n::NativeArtifactKind::object; });
    require(object != intermediate.emittedArtifacts.end() && matches(intermediate.verifiedInputSnapshots),
        "object emission did not return valid input/publication snapshots");
    require(std::any_of(intermediate.verifiedInputSnapshots.begin(), intermediate.verifiedInputSnapshots.end(),
        [&](const auto &snapshot) { return snapshot.artifactContents.contains(object->path); }),
        "compiler-only publication omitted the actual object content identity");
    write(object->path, "corrupt owned compiler output\n");
    require(!matches(intermediate.verifiedInputSnapshots), "changed emitted object passed retained snapshot validation");
    const auto repairedObject = engine.build(request); check(repairedObject);
    require(repairedObject.plan.tasks.empty() && matches(repairedObject.verifiedInputSnapshots),
        "verified object-cache restoration compiled or returned stale output evidence");
    request.controls.emit.reset();
    std::atomic<bool> stop{true}; request.stopRequested = &stop; request.controls.retainInputSnapshots = true;
    const auto cancelled = engine.build(request);
    require(!cancelled.success() && cancelled.execution.status == e::ExecutionStatus::Cancelled && cancelled.verifiedInputSnapshots.empty(),
        "cancelled build certified an input snapshot");
  }

  void generated_contract(const fs::path &self)
  {
    n::detail::CompilerToolQueryDirectory temporary;
    require(!temporary.path.empty(), "cannot create generated snapshot fixture");
    write(temporary.path / "main.cpp", "#include <cstdio>\n#include <value.hpp>\nint main(){std::printf(\"%d\\n\",value);}\n");
    n::NativeProject project; project.format = 2; project.name = "generated-input-snapshot";
    n::NativeGenerator generator; generator.name = "header"; generator.executable = utf8_text(self);
    generator.inheritedEnvironment = {"PATH", "SystemRoot"};
    generator.arguments = {"--files", "{output:0}", "{output:1}"};
    generator.outputs = {"include/value.hpp", "metadata.txt"}; project.generators.push_back(generator);
    n::NativeTarget target; target.name = "app"; target.sources = {"main.cpp"};
    target.generatedIncludes = {{n::UsageVisibility::private_, "header", "include"}};
    project.targets.push_back(target);
    e::NativeBuildRequest request; request.projectRoot = temporary.path; request.sourceProject = project;
    request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release"; request.jobs = 1;
    request.controls.retainInputSnapshots = true; e::Engine engine;
    const auto built = engine.build(request); check(built); output(program(built), "42\n");
    require(matches(built.verifiedInputSnapshots), "generated input snapshots were not valid on return");
    require(std::any_of(built.verifiedInputSnapshots.begin(), built.verifiedInputSnapshots.end(),
        [](const auto &snapshot) { return !snapshot.generatedFileSets.empty(); }), "returned evidence lost generated output-set ownership");
    const auto &files = *built.plan.generatedFileSets.front();
    require(fs::remove(files.directory / "metadata.txt"), "generated metadata fixture missing");
    require(!matches(built.verifiedInputSnapshots), "an incomplete output set passed snapshot validation");
    const auto repaired = engine.build(request); check(repaired); output(program(repaired), "42\n");
    require(repaired.plan.tasks.empty() && repaired.preparation.execution.tasksRun == 1 && matches(repaired.verifiedInputSnapshots),
        "identical generated-output repair recompiled, relinked or returned incomplete evidence");
  }
}
int main(int argc, char **argv) try
{
  if (argc == 4 && std::string_view{argv[1]} == "--files")
  {
    write(utf8_path(argv[2]), "#pragma once\ninline constexpr int value=42;\n");
    write(utf8_path(argv[3]), "complete\n"); return 0;
  }
  require(argc == 1, "unexpected verified-input test argument");
  source_contract(); generated_contract(fs::absolute(utf8_path(argv[0])));
  std::cout << "Native verified input snapshots: PASS\n";
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n'; return 1;
}
