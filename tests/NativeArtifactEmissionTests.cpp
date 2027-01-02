#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/ExecutableLookup.hpp>
#include "EnvGuard.hpp"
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
  { if (!condition) { std::cerr << message << '\n'; std::exit(1); } }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix artifact emission " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot create isolated artifact fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &path, std::string_view bytes)
  { fs::create_directories(path.parent_path()); std::ofstream stream(path, std::ios::binary); stream << bytes; require(stream.good(), "fixture write failed"); }
  std::string read(const fs::path &path)
  { std::ifstream stream(path, std::ios::binary); return {std::istreambuf_iterator<char>{stream}, {}}; }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.taskId << ": " << task.output << '\n';
    }
    require(result.success(), "native artifact request failed");
    for (const auto &output : result.emittedArtifacts)
      require(fs::is_regular_file(output.path) && !output.contentIdentity.empty() && !output.producer.empty(),
          "emitted artifact lacks verified content or provenance");
  }
  bool work(const NativeBuildResult &result, BuildTaskKind kind)
  { return std::any_of(result.plan.tasks.begin(), result.plan.tasks.end(), [&](const auto &task) { return task.kind == kind; }); }
  void selection(NativeBuildRequest &request, std::string_view names)
  {
    const auto parsed = n::parse_native_artifact_selection(names);
    require(parsed.valid(), "valid artifact selection did not parse"); request.controls.emit = parsed.kinds;
  }
  const n::NativeEmittedArtifact &output(const NativeBuildResult &result, n::NativeArtifactKind kind)
  {
    const auto found = std::find_if(result.emittedArtifacts.begin(), result.emittedArtifacts.end(), [&](const auto &item) { return item.category == kind; });
    require(found != result.emittedArtifacts.end(), "requested category was not emitted"); return *found;
  }
  void run(const fs::path &path, int expected)
  { process::Command command; command.argv = {path.string()}; const auto result = process::execute(command); require(result.started && result.exitCode == expected, "emitted final artifact has stale behavior"); }
}
int main()
{
  const auto all = n::parse_native_artifact_selection("object,all,assembly,object");
  require(all.valid() && all.kinds.size() == 4 && all.kinds.back() == n::NativeArtifactKind::artifact,
      "all includes inspections or duplicates were retained");
  for (const auto invalid : {"", ",object", "object,", "object,,assembly", " object", "ALL", "unknown"})
    require(!n::parse_native_artifact_selection(invalid).valid(), "malformed artifact selection was accepted");
  n::NativeBuildControls defaults;
  require(!n::native_disables_default_libraries(defaults), "ordinary linkage suppressed default runtime validation");
  defaults.linkerArguments = {"-nostdlib"}; require(n::native_disables_default_libraries(defaults), "explicit -nostdlib policy was lost");
  defaults.linkerArguments = {"-nostdlib++"}; require(!n::native_disables_default_libraries(defaults), "C++ library suppression also erased C runtime requirements");
  require(n::native_disables_default_libraries(defaults, {"-nodefaultlibs"}), "inherited default-library suppression was ignored");
  Root root, cache;
  tests::EnvGuard home("HOME"); home.set(cache.path.string());
  write(root.path / "value.hpp", "inline constexpr int value=41;\n");
  write(root.path / "helper.cpp", "#include \"value.hpp\"\n#ifdef SELECTED_ONLY\n#error compiler argument leaked\n#endif\nint helper(){return value;}\n");
  write(root.path / "main.cpp", "#include \"value.hpp\"\nint helper();int other();int main(){return helper()+other()-value;}\n");
  write(root.path / "other.cpp", "#include \"value.hpp\"\nint other(){return value;}\n");
  write(root.path / "vix.toml", R"(format=2
[project]
name="artifact-contract"
[[targets]]
name="core"
kind="static"
sources=["helper.cpp"]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp","other.cpp"]
uses={private=["core"]}
)" );
  NativeBuildRequest request; request.projectRoot = root.path; request.target = "app";
  request.compiler = VIX_ENGINE_TEST_COMPILER; request.jobs = 2;
  Engine engine;
  selection(request, "preprocessed");
  const auto preprocessed = engine.build(request); check(preprocessed);
  require(preprocessed.emittedArtifacts.size() == 2 && !work(preprocessed, BuildTaskKind::Link) &&
      !work(preprocessed, BuildTaskKind::Archive) && preprocessed.plan.artifacts.empty(), "preprocessing unnecessarily linked dependencies");
  require(read(output(preprocessed, n::NativeArtifactKind::preprocessed).path).find("int value=41") != std::string::npos,
      "preprocessed output does not contain its actual included source");
  const auto warmPreprocessed = engine.build(request); check(warmPreprocessed);
  require(warmPreprocessed.execution.tasksRun == 0, "unchanged preprocessing repeated work");
  selection(request, "assembly,object,dependencies");
  const auto intermediate = engine.build(request); check(intermediate);
  require(intermediate.emittedArtifacts.size() == 6 && !work(intermediate, BuildTaskKind::Link) &&
      !work(intermediate, BuildTaskKind::Archive), "intermediate request performed final work or lost a source");
  require(read(output(intermediate, n::NativeArtifactKind::dependencies).path).find("value.hpp") != std::string::npos,
      "dependency emission did not preserve compiler observations");
  require(!read(output(intermediate, n::NativeArtifactKind::assembly).path).empty(), "assembly output is empty");
  const auto warm = engine.build(request); check(warm); require(warm.execution.tasksRun == 0, "unchanged intermediates rebuilt");
  const auto objectPath = output(warm, n::NativeArtifactKind::object).path;
  const auto beforeObject = sha256_file(objectPath);
  write(objectPath, "corrupt");
  const auto repaired = engine.build(request); check(repaired);
  require(repaired.execution.tasksRun == 0 && sha256_file(objectPath) == beforeObject, "verified object cache did not restore emitted payload");
  selection(request, "all"); request.controls.compilerArguments = {"-DSELECTED_ONLY=1", "-O2"};
  request.controls.linkerArguments = {"-Wl,--as-needed"};
  const auto complete = engine.build(request); check(complete);
  require(complete.emittedArtifacts.size() == 7, "all did not expose exactly the selected target's four fundamental categories");
  const auto final = output(complete, n::NativeArtifactKind::artifact).path; run(final, 41);
  for (const auto &task : complete.plan.tasks)
    if (task.kind == BuildTaskKind::Compile && task.id.find(":core:") != std::string::npos)
      require(std::find(task.command.begin(), task.command.end(), "-DSELECTED_ONLY=1") == task.command.end(),
          "selected compiler arguments reached a dependency");
  const auto unchanged = engine.build(request); check(unchanged);
  require(unchanged.execution.tasksRun == 0, "unchanged all request repeated a compiler, archiver or linker");
  const auto stamp = fs::last_write_time(root.path / "value.hpp");
  write(root.path / "value.hpp", "inline constexpr int value=42;\n"); fs::last_write_time(root.path / "value.hpp", stamp);
  const auto changed = engine.build(request); check(changed); run(final, 42);
  write(root.path / "value.hpp", "inline constexpr int value=41;\n"); fs::last_write_time(root.path / "value.hpp", stamp);
  const auto restored = engine.build(request); check(restored); run(final, 41);
  require(!work(restored, BuildTaskKind::Compile) && work(restored, BuildTaskKind::Link), "restored emitted objects left a stale link or recompiled");
  request.controls.linkerArguments.clear();
  for (const auto &arguments : {std::vector<std::string>{"-o", "escape"}, {"-E"}, {"-S"}, {"-c"},
      {"@response"}, {"-fplugin=untracked"}, {"-include", "value.hpp"}})
  {
    request.controls.compilerArguments = arguments;
    const auto invalid = engine.build(request);
    require(!invalid.success() && invalid.execution.tasksRun == 0 && invalid.diagnostic.find("untracked native compiler") != std::string::npos,
        "raw driver controls or opaque inputs bypassed Engine");
  }
  request.controls.compilerArguments.clear(); request.controls.linkerArguments = {"-Wl,--as-needed"};
  selection(request, "object");
  const auto incoherent = engine.build(request);
  require(!incoherent.success() && incoherent.execution.tasksRun == 0 && incoherent.diagnostic.find("require emission") != std::string::npos,
      "linker arguments were ignored by an object-only request");
  request.controls.linkerArguments.clear(); request.target = "core";
  selection(request, "artifact"); const auto archive = engine.build(request); check(archive);
  require(read(output(archive, n::NativeArtifactKind::artifact).path).starts_with("!<arch>\n"), "static artifact emission is not an archive");
  request.controls.linkerArguments = {"-Wl,--as-needed"};
  const auto archiveFlags = engine.build(request);
  require(!archiveFlags.success() && archiveFlags.diagnostic.find("not an archive") != std::string::npos,
      "executable linker flags were passed to an archiver");
  request.controls.linkerArguments.clear();
  selection(request, "disassembly");
  const auto archiveIdentity = sha256_file(output(archive, n::NativeArtifactKind::artifact).path);
  const auto archiveInspection = engine.build(request);
  if (resolve_executable_on_path("objdump", root.path))
  {
    check(archiveInspection);
    const auto &listing = output(archiveInspection, n::NativeArtifactKind::disassembly);
    require(listing.producer.find("archive") != std::string::npos && read(listing.path).find("helper") != std::string::npos &&
        sha256_file(output(archive, n::NativeArtifactKind::artifact).path) == archiveIdentity,
        "archive disassembly lost its machine code, provenance or immutable input");
    const auto inspectionWarm = engine.build(request); check(inspectionWarm);
    require(inspectionWarm.execution.tasksRun == 0, "unchanged archive disassembly repeated work");
  }
  else
  {
    require(!archiveInspection.success() && archiveInspection.execution.tasksRun == 0 && archiveInspection.diagnostic.find("compatible objdump") != std::string::npos,
        "missing archive inspector was not diagnosed before execution");
    std::cout << "NOT RUN archive disassembly: objdump is unavailable\n";
  }
  selection(request, "link-map"); const auto invalidMap = engine.build(request);
  require(!invalidMap.success() && invalidMap.execution.tasksRun == 0 && invalidMap.diagnostic.find("not an archive") != std::string::npos,
      "a static archive acquired a fake linker map");
  request.target = "app"; selection(request, "artifact");
  const auto validSource = read(root.path / "main.cpp");
  write(root.path / "main.cpp", "#error deliberate_emission_compilation_failure\n");
  const auto failedCompile = engine.build(request);
  require(!failedCompile.success() && failedCompile.emittedArtifacts.empty(), "failed compilation certified emitted outputs");
  run(final, 41);
  write(root.path / "main.cpp", "int unresolved();int main(){return unresolved();}\n");
  const auto failedLink = engine.build(request);
  require(!failedLink.success() && failedLink.emittedArtifacts.empty() && work(failedLink, BuildTaskKind::Link),
      "failed linkage certified emitted outputs or did not exercise the linker");
  run(final, 41);
  write(root.path / "main.cpp", validSource);
  const auto recovered = engine.build(request); check(recovered); run(final, 41);

  Root workspace;
  write(workspace.path / "vix.toml", R"(format=2
[project]
name="emission-workspace"
[workspace]
members=[{name="member",path="member sources"}]
)" );
  const auto member = workspace.path / "member sources";
  write(member / "local include/selected.hpp", "inline constexpr int selected=10;\n");
  write(workspace.path / "local include/selected.hpp", "#error wrong_source_owner\n");
  write(member / "c-library.c", "#ifdef SELECTED_ONLY\n#error request_leaked_to_dependency\n#endif\nint c_value(void){return 1;}\n");
  write(member / "main.cpp", "#include <selected.hpp>\nint generated();extern \"C\" int c_value();int main(){return generated()+c_value()+selected;}\n");
  write(member / "tool.cpp", "#include <fstream>\n#ifdef SELECTED_ONLY\n#error request_leaked_to_host\n#endif\nint main(int argc,char**argv){if(argc!=2)return 17;std::ofstream file(argv[1]);file<<\"int generated(){return 30;}\\n\";return file?0:18;}\n");
  write(member / "vix.toml", R"(format=2
[project]
name="member"
[[generators]]
name="code"
tool={host-target="codegen"}
arguments=["{output:0}"]
outputs=["generated.cpp"]
[[targets]]
name="codegen"
kind="executable"
sources=["tool.cpp"]
host-tool=true
[[targets]]
name="c-library"
kind="static"
sources=["c-library.c"]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
generated-sources=[{generator="code",output="generated.cpp"}]
uses={private=["c-library"]}
[[targets]]
name="shared"
kind="shared"
sources=["c-library.c"]
[[targets]]
name="interface"
kind="interface"
)" );
  NativeBuildRequest scoped; scoped.jobs = 2; scoped.projectRoot = workspace.path; scoped.target = "member::app";
  scoped.compiler = VIX_ENGINE_TEST_COMPILER; scoped.host.compiler = VIX_ENGINE_TEST_COMPILER;
  scoped.cCompiler = "intentionally-missing-unused-c-compiler";
  scoped.controls.compilerArguments = {"-Ilocal include", "-DSELECTED_ONLY=1"}; selection(scoped, "object");
  const auto memberObjects = engine.build(scoped); check(memberObjects);
  require(memberObjects.emittedArtifacts.size() == 2 && !work(memberObjects, BuildTaskKind::Link) &&
      !work(memberObjects, BuildTaskKind::Archive), "workspace object emission built unnecessary target dependencies");
  for (const auto &item : memberObjects.emittedArtifacts)
    require(item.target == "member::app", "emission exposed internal workspace IDs or dependency intermediates");
  const auto memberWarm = engine.build(scoped); check(memberWarm); require(memberWarm.execution.tasksRun == 0, "generated workspace emissions repeated work");
  scoped.cCompiler.clear(); selection(scoped, "artifact"); scoped.profile = "release";
  const auto memberFinal = engine.build(scoped); check(memberFinal); run(output(memberFinal, n::NativeArtifactKind::artifact).path, 41);
  selection(scoped, "disassembly");
  const auto workspaceInspection = engine.build(scoped); check(workspaceInspection);
  const auto &inspected = output(workspaceInspection, n::NativeArtifactKind::disassembly);
  require(inspected.target == "member::app" && !inspected.sourceContentIdentity.empty() &&
      read(inspected.path).find("<main>") != std::string::npos,
      "workspace generated-source inspection lost its source closure or exposed an internal target identity");
  scoped.controls.compilerArguments.clear(); scoped.target = "member::shared"; selection(scoped, "artifact");
  const auto shared = engine.build(scoped); check(shared);
  require(output(shared, n::NativeArtifactKind::artifact).producer == "native linker operation", "shared artifact provenance identifies an archive");
  selection(scoped, "assembly"); const auto sharedAssembly = engine.build(scoped); check(sharedAssembly);
  require(!work(sharedAssembly, BuildTaskKind::Link), "shared-library assembly emission linked unnecessarily");
  scoped.target = "member::interface";
  const auto noObject = engine.build(scoped);
  require(!noObject.success() && noObject.diagnostic.find("does not produce") != std::string::npos && noObject.execution.tasksRun == 0,
      "interface target produced fictional compiler outputs");

  Root sourceTree, storage;
  write(sourceTree.path / "unit.cpp", "int main(){return 41;}\n");
  NativeBuildRequest memory; memory.jobs = 2; memory.projectRoot = sourceTree.path; memory.stateDirectory = storage.path;
  memory.compiler = VIX_ENGINE_TEST_COMPILER;
  n::NativeProject model; model.format = 2; model.name = "in-memory";
  n::NativeTarget unit; unit.name = "unit"; unit.sources = {"unit.cpp"}; model.targets.push_back(unit);
  memory.sourceProject = model; memory.target = "unit"; selection(memory, "object");
  memory.outputPath = storage.path / "object with spaces.o";
  const auto external = engine.build(memory); check(external);
  require(!fs::exists(sourceTree.path / ".vix") && !fs::exists(sourceTree.path / "vix.toml") &&
      external.emittedArtifacts.size() == 1 && external.emittedArtifacts.front().path == *memory.outputPath,
      "in-memory construction polluted sources or did not honor its explicit output");
  const auto original = sha256_file(*memory.outputPath);
  const auto externalWarm = engine.build(memory); check(externalWarm);
  require(externalWarm.execution.tasksRun == 0 && sha256_file(*memory.outputPath) == original,
      "unchanged external data publication repeated compiler work");
  write(*memory.outputPath, "maintainer modification");
  const auto obstructed = engine.build(memory);
  require(!obstructed.success() && read(*memory.outputPath) == "maintainer modification" && obstructed.emittedArtifacts.empty(),
      "output publication overwrote a file changed outside its ownership receipt");
  fs::remove(*memory.outputPath);
  const auto republished = engine.build(memory); check(republished);
  require(sha256_file(*memory.outputPath) == original, "a missing owned data output was not republished correctly");
  selection(memory, "all"); const auto ambiguous = engine.build(memory);
  require(!ambiguous.success() && ambiguous.execution.tasksRun == 0 && ambiguous.diagnostic.find("ambiguous") != std::string::npos,
      "a scalar output path silently selected one of several emitted files");
  selection(memory, "assembly"); memory.outputPath = sourceTree.path / "unit.cpp";
  const auto collision = engine.build(memory);
  require(!collision.success() && read(sourceTree.path / "unit.cpp") == "int main(){return 41;}\n", "output publication overwrote the input source");
  memory.outputPath.reset(); selection(memory, "object");
  memory.sourceProject->targets.front().interproceduralOptimization = true;
  const auto ltoObject = engine.build(memory); check(ltoObject);
  require(!fs::exists(sourceTree.path / ".vix"), "LTO tool observation wrote metadata into an isolated source tree");
}
