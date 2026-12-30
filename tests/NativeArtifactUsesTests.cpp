#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/Process.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace n = vix::engine::native;
using namespace vix::engine;
namespace
{
  void require(bool value, const char *message)
  { if (!value) throw std::runtime_error(message); }
  const std::string manifest = R"(format=2
[project]
name="artifact-availability"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
artifact-uses=[{target="plugin",when={os=["linux"]}}]
[[targets]]
name="plugin"
kind="shared"
default-build=false
sources=["plugin.cpp"]
definitions={public=["PLUGIN_ONLY=1"]}
)";
  void model()
  {
    const auto parsed = n::parse_native_manifest_text(manifest);
    require(parsed.valid() && n::validate_native_project(*parsed.value).valid(), "artifact use model rejected");
    const auto &app = parsed.value->targets.front();
    require(!n::select_native_artifact_uses(app, {}).valid(), "artifact use guessed an unknown operating system");
    const auto host = n::select_native_artifact_uses(app, {n::NativeOperatingSystem::linux_, n::NativeArchitecture::x86_64});
    const auto other = n::select_native_artifact_uses(app, {n::NativeOperatingSystem::windows, n::NativeArchitecture::x86_64});
    require(host.valid() && host.target->artifactUses.size() == 1 && host.target->artifactUses.front().operatingSystems.empty(), "active artifact use not projected");
    require(other.valid() && other.target->artifactUses.empty() && app.artifactUses.size() == 1, "inactive artifact use survived or mutated source declarations");
    require(!n::resolve_targets(parsed.value->targets, "app").valid(), "unprojected artifact predicates silently ignored");
    auto project = *parsed.value; project.targets.front() = *host.target;
    const auto selected = n::resolve_targets(project.targets, "app");
    require(selected.valid() && selected.selected.size() == 2 && selected.dependencyOrder.front() == "plugin", "artifact producer not ordered before consumer");
    require(n::resolve_target_closure(project.targets, {"app"}, false).selected.size() == 1, "link-only closure included an availability edge");
    project.targets.back().artifactUses = {{"app"}};
    require(!n::validate_native_project(project).valid(), "unconditional availability cycle accepted");
    project = *parsed.value; project.targets.front().artifactUses.front().target = "missing";
    require(!n::validate_native_project(project).valid(), "unknown artifact producer accepted");
    project = *parsed.value; project.targets.back().kind = n::TargetKind::interface_library; project.targets.back().sources.clear();
    require(!n::validate_native_project(project).valid(), "interface target invented a physical artifact");
    project = *parsed.value; project.targets.front().artifactUses.resize(257);
    require(!n::validate_native_project(project).valid() && !n::select_native_artifact_uses(project.targets.front(), {}).valid(), "artifact use budget ignored");
    auto legacy = manifest; legacy.replace(legacy.find("format=2"), 8, "format=1");
    require(!n::parse_native_manifest_text(legacy).valid(), "legacy manifest accepted artifact availability");
    for (const auto value : {"42", "['plugin']", "[{target='plugin',visibility='private'}]", "[{target='plugin',when={os=['unknown']}}]"})
    {
      auto invalid = manifest;
      const auto begin = invalid.find("artifact-uses="); const auto end = invalid.find('\n', begin);
      invalid.replace(begin, end - begin, std::string{"artifact-uses="} + value);
      const auto rejected = n::parse_native_manifest_text(invalid);
      require(!rejected.valid() && rejected.issues.front().fieldPath.find("artifact-uses") != std::string::npos, "malformed artifact use lost its field diagnostic");
    }
    n::ResolvedNativeTarget consumer, producer;
    consumer.localName = "app"; consumer.buildName = "bound-app"; consumer.sourceRoot = fs::path{"/owner"}; consumer.target = app; consumer.projectFormat = 2;
    producer.localName = "plugin"; producer.buildName = "bound-plugin"; producer.sourceRoot = consumer.sourceRoot; producer.target = parsed.value->targets.back(); producer.projectFormat = 2;
    consumer.resolvedArtifactTargets = {producer.buildName};
    require(n::resolve_native_target_bindings({consumer, producer}).valid(), "complete artifact provider bindings rejected");
    producer.packageNodeId = "foreign";
    require(!n::resolve_native_target_bindings({consumer, producer}).valid(), "artifact binding crossed source-provider identity");
    producer.packageNodeId.clear(); consumer.resolvedArtifactTargets.clear();
    require(!n::resolve_native_target_bindings({consumer, producer}).valid(), "missing artifact provider binding inferred");
  }
#if defined(VIX_ENGINE_TEST_COMPILER) && defined(__linux__)
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix artifact uses " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim artifact use fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &file, std::string_view text)
  { fs::create_directories(file.parent_path()); std::ofstream out(file, std::ios::binary); out << text; require(out.good(), "fixture write failed"); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.preparation.execution.taskResults) std::cerr << task.output << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.output << '\n';
    }
    require(result.success(), "artifact availability build failed");
  }
  fs::path artifact(const NativeBuildResult &result, std::string_view target)
  {
    const auto found = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(), [&](const auto &item) { return item.target == target; });
    require(found != result.plan.artifacts.end(), "required artifact missing from structured result"); return found->path;
  }
  void run(const fs::path &program, int expected)
  { process::Command command; command.argv = {program.string()}; const auto result = process::execute(command); require(result.started && result.exitCode == expected, "consumer behavior is stale or implicitly links its companion"); }
  void live()
  {
    Root root;
    write(root.path / "vix.toml", manifest);
    const auto main = std::string{"#ifdef PLUGIN_ONLY\n#error availability propagated compile usage\n#endif\nint main(){return 41;}\n"};
    write(root.path / "main.cpp", main);
    write(root.path / "plugin.cpp", "int plugin(){return 41;}\n");
    NativeBuildRequest request; request.projectRoot = root.path; request.compiler = VIX_ENGINE_TEST_COMPILER;
    request.target = "app"; request.profile = "release"; request.jobs = 1;
    Engine engine; const auto initial = engine.build(request); check(initial);
    const auto program = artifact(initial, "app"), plugin = artifact(initial, "plugin");
    require(fs::is_regular_file(plugin), "companion was not actually published"); run(program, 41);
    const auto programBytes = sha256_file(program); const auto programTime = fs::last_write_time(program);
    const auto pluginBytes = sha256_file(plugin); require(programBytes && pluginBytes, "artifact identity unavailable");
    const auto warm = engine.build(request); check(warm); require(warm.plan.tasks.empty(), "unchanged companion build repeated work");
    require(warm.plan.inputSnapshot.artifactContents.contains(plugin), "availability output not retained for publication validation");
    const auto temporarilyAbsent = root.path / "saved-plugin";
    fs::rename(plugin, temporarilyAbsent); run(program, 41); fs::rename(temporarilyAbsent, plugin);
    const auto sourceTime = fs::last_write_time(root.path / "plugin.cpp");
    for (const auto value : {42, 41})
    {
      write(root.path / "plugin.cpp", "int plugin(){return " + std::to_string(value) + ";}\n");
      fs::last_write_time(root.path / "plugin.cpp", sourceTime);
      const auto changed = engine.build(request); check(changed); run(program, 41);
      require(sha256_file(program) == programBytes && fs::last_write_time(program) == programTime, "companion update unnecessarily relinked its consumer");
      const auto content = sha256_file(plugin);
      require(content && (value == 41 ? content == pluginBytes : content != pluginBytes), "companion transition did not preserve its actual content identity");
    }
    const auto observed = engine.build(request); check(observed);
    write(plugin, "corrupt"); Options options; options.jobs = 1;
    require(!engine.execute_native_plan(observed.plan, options).success(), "changed companion certified under an old observation");
    const auto repaired = engine.build(request); check(repaired); run(program, 41);
    require(sha256_file(program) == programBytes, "repairing a companion changed the consumer");
    write(root.path / "plugin.cpp", "#error deterministic companion failure\n");
    write(root.path / "main.cpp", "int main(){return 42;}\n");
    const auto failed = engine.build(request);
    require(!failed.success() && std::any_of(failed.execution.taskResults.begin(), failed.execution.taskResults.end(), [](const auto &task) {
      return task.output.find("deterministic companion failure") != std::string::npos;
    }), "companion failure was not actually observed");
    require(sha256_file(program) == programBytes, "consumer published before its required failed companion");
    write(root.path / "plugin.cpp", "int plugin(){return 41;}\n");
    const auto recovered = engine.build(request); check(recovered); run(program, 42);
    request.controls.emit = std::vector{n::NativeArtifactKind::object};
    write(root.path / "plugin.cpp", "#error unused companion must not compile\n");
    const auto intermediate = engine.build(request); check(intermediate);
    require(intermediate.emittedArtifacts.size() == 1 && intermediate.emittedArtifacts.front().category == n::NativeArtifactKind::object,
        "object emission built or exported an unnecessary companion");
  }
#ifdef VIX_ENGINE_TEST_C_COMPILER
  void imported_companion()
  {
    Root root;
    const auto producer = root.path / "producer";
    write(producer / "vix.toml", "format=2\n[project]\nname='archive'\n[[targets]]\nname='archive'\nkind='static'\nsources=['value.cpp']\n");
    write(producer / "value.cpp", "int value(){return 41;}\n");
    NativeBuildRequest produce; produce.projectRoot = producer; produce.compiler = VIX_ENGINE_TEST_COMPILER; produce.jobs = 1;
    Engine engine; const auto archive = engine.build(produce); check(archive);
    fs::copy_file(artifact(archive, "archive"), root.path / "import.a");
    write(root.path / "vix.toml", R"(format=2
[project]
name="C-with-imported-companion"
[[targets]]
name="vendor"
kind="static"
artifact="import.a"
[[targets]]
name="app"
kind="executable"
sources=["main.c"]
artifact-uses=[{target="vendor"}]
)");
    write(root.path / "main.c", "int main(void){return 0;}\n");
    NativeBuildRequest request; request.projectRoot = root.path; request.target = "app"; request.jobs = 1;
    request.compiler = "/missing-unused-cxx-compiler"; request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
    const auto built = engine.build(request); check(built); run(artifact(built, "app"), 0);
    require(built.plan.minimumCxxStandards.empty(), "unlinked C++ archive forced C++ compilation requirements");
    const auto warm = engine.build(request); check(warm); require(warm.plan.tasks.empty(), "unchanged imported companion repeated work");
    fs::remove(root.path / "import.a");
    const auto missing = engine.build(request);
    require(!missing.success() && missing.diagnostic.find("imported artifact file does not exist") != std::string::npos,
        "required imported companion was not verified");
    request.controls.emit = std::vector{n::NativeArtifactKind::object};
    check(engine.build(request));
  }
#endif
#ifdef VIX_ENGINE_TEST_CROSS_COMPILER
  void host_companion()
  {
    Root root;
    write(root.path / "vix.toml", R"(format=2
[project]
name="host-companion"
[[targets]]
name="companion"
kind="executable"
host-tool=true
output-name="companion"
[[targets.source-groups]]
sources=["companion.cpp"]
when={os=["linux"]}
[[targets]]
name="codegen"
kind="executable"
host-tool=true
output-name="codegen"
sources=["tool.cpp"]
artifact-uses=[{target="companion",when={os=["linux"]}}]
[[generators]]
name="header"
tool={host-target="codegen"}
arguments=["{output:0}"]
outputs=["generated.hpp"]
[[targets]]
name="app"
kind="static"
sources=["app.cpp"]
generated-includes=[{generator="header",visibility="private"}]
)");
    write(root.path / "companion.cpp", "int main(){return 41;}\n");
    write(root.path / "tool.cpp", R"(#include <filesystem>
#include <fstream>
#include <sys/wait.h>
#include <unistd.h>
int main(int n,char**v){if(n!=2)return 2;const auto helper=(std::filesystem::path(v[0]).parent_path()/"companion").string();
const auto child=fork();if(child<0)return 3;if(child==0){execl(helper.c_str(),helper.c_str(),static_cast<char*>(nullptr));_exit(127);}
int status=0;if(waitpid(child,&status,0)!=child||!WIFEXITED(status))return 4;
std::ofstream out(v[1]);out<<"#define VALUE "<<WEXITSTATUS(status)<<'\n';return out.good()?0:5;}
)");
    write(root.path / "app.cpp", "#include <generated.hpp>\nint value(){return VALUE;}\n");
    std::string quoted{"'"};
    for (const char ch : std::string_view{VIX_ENGINE_TEST_CROSS_COMPILER}) quoted += ch == '\'' ? "'\\''" : std::string(1, ch);
    quoted += '\'';
    write(root.path / "target-compiler", "#!/bin/sh\nexec " + quoted + " --target=x86_64-w64-windows-gnu \"$@\"\n");
    fs::permissions(root.path / "target-compiler", fs::perms::owner_all);
    NativeBuildRequest request; request.projectRoot = root.path; request.target = "app"; request.jobs = 1;
    request.compiler = (root.path / "target-compiler").string(); request.host.compiler = VIX_ENGINE_TEST_COMPILER;
    request.targetTriple = "x86_64-w64-windows-gnu"; request.profile = "release";
    request.controls.emit = std::vector{n::NativeArtifactKind::object};
    Engine engine;
    const auto build = [&] {
      auto result = engine.build(request); check(result);
      require(result.emittedArtifacts.size() == 1, "cross artifact missing");
      const auto info = n::inspect_native_artifact(result.emittedArtifacts.front().path);
      require(info.valid() && info.machines.size() == 1 && info.machines.front().format == n::NativeObjectFormat::coff &&
          info.machines.front().architecture == n::NativeArchitecture::x86_64, "host companion fixture did not produce actual x86-64 COFF");
      return result;
    };
    const auto first = build(); const auto bytes = sha256_file(first.emittedArtifacts.front().path);
    require(bytes.has_value(), "cross object identity missing");
    const auto warm = build(); require(warm.plan.tasks.empty() && warm.preparation.execution.tasksRun == 0, "unchanged host companion repeated work");
    for (const auto value : {42, 41})
    {
      write(root.path / "companion.cpp", "int main(){return " + std::to_string(value) + ";}\n");
      const auto changed = build(); const auto content = sha256_file(changed.emittedArtifacts.front().path);
      require(content && (value == 41 ? content == bytes : content != bytes), "host companion content was absent from generator identity");
    }
  }
#endif
#endif
}
int main()
{
  try
  {
    model();
#if defined(VIX_ENGINE_TEST_COMPILER) && defined(__linux__)
    live();
#ifdef VIX_ENGINE_TEST_C_COMPILER
    imported_companion();
#endif
#ifdef VIX_ENGINE_TEST_CROSS_COMPILER
    host_companion();
#endif
#endif
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
