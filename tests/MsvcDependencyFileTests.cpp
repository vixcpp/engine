#include <vix/engine/DependencyFile.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <vix/engine/BuildTask.hpp>
#include <vix/engine/BuildGraphExecutor.hpp>
#include <vix/env/Get.hpp>
#include "EnvGuard.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace vix::engine;
namespace
{
  unsigned checks = 0;
  void require(bool condition, const char *message)
  { ++checks; if (!condition) { std::cerr << message << '\n'; std::exit(1); } }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix MSVC dependency report " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot create isolated MSVC dependency fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  std::string bytes(const fs::path &path)
  { const auto value = path.u8string(); return {value.begin(), value.end()}; }
  void write(const fs::path &path, const std::string &text)
  { std::ofstream output(path, std::ios::binary); output << text; require(output.good(), "cannot write MSVC dependency fixture"); }
  nlohmann::json report(const std::string &source, const std::vector<std::string> &includes)
  { return {{"Version", "1.2"}, {"Data", {{"Source", source}, {"Includes", includes}}}}; }
  void bad(const std::string &text, const char *reason)
  {
    std::string diagnostic;
    require(!parse_msvc_dependency_file_text(text, "object.obj", diagnostic) && diagnostic.find(reason) != std::string::npos,
        "MSVC dependency rejection did not preserve its expected reason");
  }
}
int main(int argc, char **argv)
{
  if (argc == 6 && std::string_view{argv[1]} == "--compiler-evidence-fixture")
  {
    const auto selected = vix::env::get("VIX_TEST_BACKEND");
    if (!selected || selected.value() != "enabled" || vix::env::get("VIX_TEST_PARENT_ONLY")) return 73;
    write(argv[4], "simulated object; the production task executor launched this fixture\n");
    write(argv[5], report(bytes(fs::path{argv[2]}), {bytes(fs::path{argv[3]})}).dump());
    return 0;
  }
  std::string diagnostic;
  auto windows = report(R"(C:\project files\main.cpp)", {R"(C:\include\header.hpp)", R"(C:\include\header.hpp)"});
  auto parsed = parse_msvc_dependency_file_text(windows.dump(), "bound object.obj", diagnostic);
  require(parsed && diagnostic.empty() && parsed->target == "bound object.obj" && parsed->dependencies.size() == 2,
      "explicit object binding or Windows path deduplication was lost");
  require(bytes(parsed->dependencies.front()) == R"(C:\project files\main.cpp)", "Windows path spelling was rewritten by the host parser");
  auto unicode = report("C:/project/\xc3\xa9tude.cpp", {"//server/share/space path.hpp"});
  parsed = parse_msvc_dependency_file_text(unicode.dump(), "object.obj", diagnostic);
  require(parsed && bytes(parsed->dependencies.front()) == "C:/project/\xc3\xa9tude.cpp", "UTF-8 source identity was not preserved");
  windows["Data"]["ProvidedModule"] = "sample";
  windows["Data"]["ImportedModules"] = {{{"Name", "base"}, {"BMI", R"(C:\build\base.ifc)"}}};
  windows["Data"]["ImportedHeaderUnits"] = {{{"Header", R"(C:\include\unit.hpp)"}, {"BMI", R"(C:\build\unit.ifc)"}}};
  parsed = parse_msvc_dependency_file_text(windows.dump(), "object.obj", diagnostic);
  require(parsed && parsed->dependencies.size() == 5 &&
      std::find(parsed->dependencies.begin(), parsed->dependencies.end(), fs::path{R"(C:\build\base.ifc)"}) != parsed->dependencies.end(),
      "MSVC BMI or imported-header inputs were silently omitted");
  auto invalid = windows; invalid["Version"] = "9.0"; bad(invalid.dump(), "Version");
  invalid = windows; invalid["Data"]["Source"] = 42; bad(invalid.dump(), "Source");
  invalid = windows; invalid["Data"]["Includes"] = "header.hpp"; bad(invalid.dump(), "Includes");
  invalid = windows; invalid["Data"]["Includes"] = {42}; bad(invalid.dump(), "path");
  invalid = windows; invalid["Data"]["Includes"] = {"relative.hpp"}; bad(invalid.dump(), "absolute");
  invalid = windows; invalid["Data"]["Includes"] = {std::string{"C:/invalid\0path", 15}}; bad(invalid.dump(), "control");
  invalid = windows; invalid["Data"]["Includes"] = {"C:/" + std::string(128 * 1024, 'x')}; bad(invalid.dump(), "bounded");
  invalid = windows; invalid["Unexpected"] = true; bad(invalid.dump(), "fields");
  invalid = windows; invalid["Data"]["UnexpectedInput"] = "C:/hidden"; bad(invalid.dump(), "fields");
  invalid = windows; invalid["Data"]["ImportedModules"][0]["BMI"] = 42; bad(invalid.dump(), "path");
  invalid = windows; invalid["Data"]["ImportedModules"][0]["Name"] = ""; bad(invalid.dump(), "Name");
  invalid = windows; invalid["Data"]["ImportedHeaderUnits"][0].erase("BMI"); bad(invalid.dump(), "fields");
  bad(R"({"Version":"1.2","Version":"1.2","Data":{}})", "duplicate");
  bad(R"({"Version":"1.2","Data":{"Source":"C:/s","Source":"C:/other","Includes":[]}})", "duplicate");
  bad(windows.dump().substr(0, windows.dump().size() - 2), "JSON");
  bad("{\"a\":" + std::string(20, '[') + "0" + std::string(20, ']') + "}", "depth");
  bad(std::string(16 * 1024 * 1024 + 1, ' '), "16 MiB");
  invalid = report("C:/s", {});
  for (unsigned index = 0; index < 65536; ++index) invalid["Data"]["Includes"].push_back("C:/header" + std::to_string(index));
  bad(invalid.dump(), "distinct file inputs");
  invalid = report("C:/s", {});
  invalid["Data"]["Includes"] = std::vector<std::string>(524288, "C:/same");
  bad(invalid.dump(), "JSON events");
  require(!parse_msvc_dependency_file_text(windows.dump(), {}, diagnostic) && diagnostic.find("object") != std::string::npos,
      "unbound MSVC report was allowed to assert an output-object identity");

  Root root;
  const auto source = root.path / "source.cpp", header = root.path / "header with spaces.hpp", object = root.path / "output.obj";
  const auto other = root.path / "other.cpp", depfile = root.path / "source.json";
  write(source, "#include \"header with spaces.hpp\"\n"); write(header, "#define VALUE 41\n"); write(other, "other source\n");
  const auto valid = report(bytes(source), {bytes(header)}).dump();
  write(depfile, valid);
  std::vector<fs::path> dependencies;
  require(msvc_dependency_file_matches(depfile, source, object, dependencies, diagnostic) && dependencies == std::vector<fs::path>{header},
      "MSVC report did not bind its source and complete file input closure");
  const std::vector<fs::path> sentinel{root.path / "retained"};
  dependencies = sentinel;
  write(depfile, report(bytes(other), {bytes(source), bytes(header)}).dump());
  require(!msvc_dependency_file_matches(depfile, source, object, dependencies, diagnostic) && dependencies == sentinel &&
      diagnostic.find("Source") != std::string::npos, "an include was allowed to impersonate the reported source");
  write(depfile, valid); fs::remove(header);
  require(!msvc_dependency_file_matches(depfile, source, object, dependencies, diagnostic) && dependencies == sentinel,
      "a missing MSVC input altered the caller's dependency set");
  write(header, "#define VALUE 41\n"); dependencies.clear();
  require(msvc_dependency_file_matches(depfile, source, object, dependencies, diagnostic), "MSVC file input verification did not recover");
  require(!dependency_file_matches(depfile, source, object, dependencies), "GNU dependency validation accepted MSVC JSON without an explicit format");
  dependencies.clear();
  require(compiler_dependency_file_matches(depfile, CompilerDependencyFormat::msvc_source_dependencies,
      source, object, dependencies, diagnostic) && dependencies == std::vector<fs::path>{header},
      "the common dependency contract did not consume explicitly selected MSVC evidence");
  require(read_compiler_dependency_file(depfile, CompilerDependencyFormat::msvc_source_dependencies, object, diagnostic).has_value(),
      "the common dependency reader lost explicit MSVC object bindings");
  const auto owned = parse_compiler_dependency_file_text(valid, CompilerDependencyFormat::msvc_source_dependencies,
      object, diagnostic, depfile);
  std::vector<fs::path> ownedDependencies;
  require(owned && parsed_compiler_dependency_file_matches(*owned, CompilerDependencyFormat::msvc_source_dependencies,
      source, object, ownedDependencies, diagnostic) && ownedDependencies == std::vector<fs::path>{header},
      "caller-bounded MSVC evidence did not preserve its source and output binding");
  ownedDependencies = sentinel;
  require(!parsed_compiler_dependency_file_matches(*owned, CompilerDependencyFormat::msvc_source_dependencies,
      source, root.path / "different.obj", ownedDependencies, diagnostic) && ownedDependencies == sentinel && diagnostic.find("binding") != std::string::npos,
      "caller-bounded MSVC evidence accepted another output-object binding");
  const auto wrongSource = parse_compiler_dependency_file_text(report(bytes(other), {bytes(source), bytes(header)}).dump(),
      CompilerDependencyFormat::msvc_source_dependencies, object, diagnostic, depfile);
  require(wrongSource && !parsed_compiler_dependency_file_matches(*wrongSource, CompilerDependencyFormat::msvc_source_dependencies,
      source, object, ownedDependencies, diagnostic) && ownedDependencies == sentinel && diagnostic.find("Source") != std::string::npos,
      "generic caller-bounded matching let an include impersonate MSVC Data.Source");
  const auto retained = dependencies;
  require(!compiler_dependency_file_matches(depfile, static_cast<CompilerDependencyFormat>(999), source, object, dependencies, diagnostic) &&
      dependencies == retained && diagnostic.find("unsupported") != std::string::npos,
      "an unknown dependency format altered the caller's inputs");
  BuildTask task; task.id = "compile-evidence"; task.kind = BuildTaskKind::Compile;
  task.dependencyFormat = static_cast<CompilerDependencyFormat>(999);
  require(!task.valid(), "a compile task with an unknown evidence format was admitted");
  task.commandHash = "legacy-command";
  require(build_task_configuration_hash(task).empty(), "an unknown evidence format received a reusable cache identity");
  task.dependencyFormat = CompilerDependencyFormat::make;
  require(build_task_configuration_hash(task) == "legacy-command", "default GNU task cache identities changed unnecessarily");
  const auto inputHash = ObjectCache::compute_input_hash(source, dependencies);
  const auto time = fs::last_write_time(header);
  write(header, "#define VALUE 42\n"); fs::last_write_time(header, time);
  require(ObjectCache::compute_input_hash(source, dependencies) != inputHash, "MSVC dependency content was reduced to metadata");
  write(header, "#define VALUE 41\n"); fs::last_write_time(header, time);
  write(object, "fixture object bytes; no compiler execution is claimed\n");
  ObjectCache cache(root.path / "build", root.path / "cache");
  const auto key = ObjectCache::compute_object_key(source, inputHash, "msvc-fixture-command", "fixture-context");
  require(cache.store(key, source, object, depfile, inputHash, "msvc-fixture-command"), "existing object cache rejected opaque MSVC dependency evidence");
  fs::remove(object); fs::remove(depfile);
  require(cache.restore(key, object, depfile).hit, "existing object cache did not restore MSVC evidence");
  dependencies.clear();
  require(msvc_dependency_file_matches(depfile, source, object, dependencies, diagnostic) && dependencies == std::vector<fs::path>{header},
      "cached MSVC evidence lost its explicit compilation-context binding");
  write(cache.dependency_path_for_key(key), "corrupt evidence");
  require(!cache.restore(key, object, depfile).hit, "corrupt MSVC dependency evidence bypassed existing cache integrity checks");
  require(!read_msvc_dependency_file(root.path, object, diagnostic) && diagnostic.find("regular") != std::string::npos,
      "a directory was read as a compiler dependency report");
  {
    // Simulated compiler/target callbacks exercise the real Engine cache path.
    // Neither MSVC nor Ninja is executed by this fixture.
    const auto build = root.path / "graph build"; fs::create_directory(build);
    const auto output = build / "native.obj"; const auto json = build / "dependencies.json";
    BuildGraphConfig config; config.projectDir = root.path; config.buildDir = build;
    config.objectDir = build; config.compiler = "fixture"; config.buildFingerprint = "msvc-evidence-fixture";
    BuildGraph graph(config);
    BuildNode sourceNode; sourceNode.id = make_build_node_id(BuildNodeKind::Source, source);
    sourceNode.kind = BuildNodeKind::Source; sourceNode.path = source; sourceNode.state = BuildNodeState::Dirty;
    BuildNode objectNode; objectNode.id = make_build_node_id(BuildNodeKind::Object, output);
    objectNode.kind = BuildNodeKind::Object; objectNode.path = output; objectNode.state = BuildNodeState::Missing;
    require(graph.add_node(sourceNode) && graph.add_node(objectNode), "cannot construct isolated MSVC evidence graph");
    BuildTask compile; compile.id = "compile:source"; compile.kind = BuildTaskKind::Compile;
    compile.inputs = {sourceNode.id}; compile.outputs = {objectNode.id}; compile.command = {"fixture"};
    compile.commandHash = "explicit-msvc-command"; compile.workingDirectory = root.path; compile.logFile = json;
    compile.dependencyFormat = CompilerDependencyFormat::msvc_source_dependencies;
    require(graph.add_task(compile), "the graph rejected a supported explicit dependency format");
    BuildNode libraryNode; libraryNode.id = make_build_node_id(BuildNodeKind::Library, build / "fixture.lib");
    libraryNode.kind = BuildNodeKind::Library; libraryNode.path = build / "fixture.lib"; libraryNode.state = BuildNodeState::Missing;
    require(graph.add_node(libraryNode), "cannot add the graph adapter's simulated final target");
    BuildTask archive; archive.id = "archive:fixture"; archive.kind = BuildTaskKind::Archive;
    archive.inputs = {objectNode.id}; archive.outputs = {libraryNode.id}; archive.deps = {compile.id};
    archive.command = {"simulated archive"}; archive.commandHash = "archive-fixture";
    require(graph.add_task(archive), "cannot connect the graph adapter's simulated final task");
    unsigned calls = 0; bool poison = false;
    BuildGraphExecutorDependencies hooks; hooks.objectCacheRoot = root.path / "graph cache";
    hooks.executeCompileTask = [&](BuildTask &request) {
      ++calls;
      std::ifstream input(header, std::ios::binary);
      const std::string contents{std::istreambuf_iterator<char>{input}, {}};
      write(output, contents);
      write(json, report(bytes(poison ? other : source), {bytes(source), bytes(header)}).dump());
      BuildTaskResult completed; completed.taskId = request.id; completed.state = BuildTaskState::Done; return completed;
    };
    hooks.executeNinjaTarget = [](const BuildGraphExecutorNinjaRequest &) {
      BuildGraphExecutorNinjaResult simulated; simulated.started = true; return simulated;
    };
    BuildGraphExecutorOptions options; options.buildDir = build; options.target = libraryNode.path.filename().string(); options.jobs = 1;
    BuildGraphExecutor executor(options, hooks);
    require(executor.run_target(graph).success() && calls == 1, "the first explicit MSVC evidence task failed");
    fs::remove(output);
    auto warm = executor.run_target(graph);
    require(warm.success() && warm.skippedCompileTasks == 1 && calls == 1, "MSVC evidence did not enable ordinary object cache restoration");
    write(header, "#define VALUE 42\n"); fs::last_write_time(header, time); fs::remove(output);
    require(executor.run_target(graph).success() && calls == 2, "MSVC transitive header changes reused a stale object");
    write(header, "#define VALUE 41\n"); fs::last_write_time(header, time); fs::remove(output);
    warm = executor.run_target(graph);
    require(warm.success() && warm.skippedCompileTasks == 1 && calls == 2, "MSVC A-B-A restoration recompiled a verified object");
    const auto snapshot = root.path / "legacy.graph"; write(snapshot, "retained graph");
    require(!graph.save(snapshot), "legacy serialization silently discarded the MSVC evidence contract");
    { std::ifstream retainedGraph(snapshot); std::string contents; std::getline(retainedGraph, contents);
      require(contents == "retained graph", "a rejected lossy graph export replaced the previous file"); }
    graph.find_task(compile.id)->commandHash = "new-source-evidence-policy"; poison = true;
    fs::remove(output); fs::remove(json);
    require(executor.run_target(graph).success() && calls == 3, "the source-impersonation fixture never compiled");
    fs::remove(output);
    require(executor.run_target(graph).success() && calls == 4, "an include impersonated MSVC Data.Source and certified a cache hit");
    poison = false;
    require(executor.run_target(graph).success() && calls == 5, "correct MSVC evidence could not recover from an invalid report");
    fs::remove(output);
    require(executor.run_target(graph).success() && calls == 5, "valid MSVC recovery did not restore cache reuse");
    graph.load_dependency_files();
    require(graph.find_node(make_build_node_id(BuildNodeKind::Header, header)) != nullptr,
        "graph dependency loading ignored the explicitly selected MSVC report");
    auto *nativeTask = graph.find_task(compile.id);
    nativeTask->command = {fs::absolute(argv[0]).string(), "--compiler-evidence-fixture", source.string(), header.string(), output.string(), json.string()};
    nativeTask->commandHash = hash_build_command(nativeTask->command);
    nativeTask->environment = {{"VIX_TEST_BACKEND", "enabled"}}; nativeTask->inheritEnvironment = false;
    if (const auto system = vix::env::get("SystemRoot")) nativeTask->environment.emplace_back("SystemRoot", system.value());
    vix::engine::tests::EnvGuard parent("VIX_TEST_PARENT_ONLY"); parent.set("must not reach the compiler");
    auto realHooks = hooks; realHooks.executeCompileTask = {};
    BuildGraphExecutor processExecutor(options, realHooks);
    fs::remove(output); fs::remove(json);
    require(processExecutor.run_target(graph).success(), "the production compile executor did not preserve its closed tool environment");
    fs::remove(output);
    require(processExecutor.run_target(graph).skippedCompileTasks == 1, "explicit compiler environment prevented valid cache restoration");
    nativeTask->environment.front().second = "disabled";
    fs::remove(output);
    require(!processExecutor.run_target(graph).success(), "changed compiler environment reused an incompatible cached object");
    graph.find_node(objectNode.id)->mark_clean();
    const auto previous = graph;
    const auto fingerprint = graph.fingerprint();
    nativeTask->environment.front().second = "another environment";
    require(graph.fingerprint() != fingerprint, "the graph fingerprint omitted its compiler environment");
    graph.mark_clean_from_previous(previous);
    require(graph.find_node(objectNode.id)->dirty(), "restoring graph state certified outputs from a different compiler environment");
    graph.find_node(objectNode.id)->mark_clean();
    const auto previousContext = graph;
    auto changedContext = graph.config(); changedContext.buildFingerprint = "different observed toolchain context";
    graph.set_config(std::move(changedContext)); graph.mark_clean_from_previous(previousContext);
    require(graph.find_node(objectNode.id)->dirty(), "restoring graph state certified outputs from a different toolchain fingerprint");
    nativeTask->environment.clear(); nativeTask->inheritEnvironment = true;
    nativeTask->dependencyFormat = CompilerDependencyFormat::make;
    nativeTask->environment.emplace_back("VIX_TEST_BACKEND", "enabled");
    require(!graph.save(snapshot), "legacy serialization silently discarded an explicit GNU task environment");
  }
  std::cout << checks << " MSVC dependency checks passed; no MSVC execution was performed\n";
}
