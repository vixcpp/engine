#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/env/Env.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace vix::engine;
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
        const auto next = fs::temp_directory_path() / ("vix host tool " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(next)) { path = fs::canonical(next); return; }
      }
      throw std::runtime_error("cannot create isolated host tool fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
  };
  struct Environment
  {
    std::string name; std::optional<std::string> previous;
    Environment(std::string key, std::string value) : name(std::move(key))
    {
      if (const auto old = vix::env::get(name)) previous = old.value();
      require(vix::env::set(name, value).ok(), "cannot configure host environment fixture");
    }
    ~Environment() { if (previous) (void)vix::env::set(name, *previous); else (void)vix::env::unset(name); }
  };
  void write(const fs::path &path, const std::string &bytes)
  { fs::create_directories(path.parent_path()); std::ofstream file(path, std::ios::binary); file << bytes; require(file.good(), "fixture write failed"); }
  std::string read(const fs::path &path)
  { std::ifstream file(path, std::ios::binary); return {std::istreambuf_iterator<char>{file}, {}}; }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n'; for (const auto &issue : result.plan.issues) std::cerr << issue << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.taskId << ": " << task.output << '\n';
    }
    require(result.success(), "native host tool integration failed");
  }
  void run(const NativeBuildResult &result, std::string_view expected)
  {
    const auto artifact = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(), [](const auto &item) { return item.kind == native::TargetKind::executable; });
    require(artifact != result.plan.artifacts.end(), "host fixture produced no selected executable");
    process::Command command; command.argv = {artifact->path.string()}; const auto executed = process::execute(command);
    require(executed.success() && executed.output == expected, "generated target behavior does not match host tool inputs");
  }
  void qualify(const fs::path &self, bool workspace, bool shared)
  {
    Root root;
    const auto tools = workspace ? root.path / "tools member" : root.path;
    fs::create_directories(tools);
#ifdef _WIN32
    const auto executable = "fixture.exe";
#else
    const auto executable = "fixture";
#endif
    fs::copy_file(self, root.path / executable);
    if (workspace) fs::copy_file(self, tools / executable);
    write(root.path / "seed", "5"); if (workspace) write(tools / "seed", "5");
    write(root.path / "input", "6");
    const auto seedManifest = std::string{R"([[generators]]
name="seed"
tool={executable="./)"} + executable + R"("}
arguments=["--seed","{input:0}","{output:0}","{output:1}"]
inputs=["seed"]
outputs=["include/bootstrap.hpp","seed-value"]
)";
    auto hostManifest = std::string{R"([[targets]]
name="tool-lib"
kind=")"} + (shared ? "shared" : "static") + R"("
sources=["helper.cpp"]
default-build=false
[[targets]]
name="codegen"
kind="executable"
host-tool=true
sources=["codegen.cpp"]
uses={private=["tool-lib"]}
generated-includes=[{generator="seed",path="include",visibility="private"}]
)";
    const std::string versionFields = shared && workspace ?
        "output-name=\"tool, api\"\nlibrary-prefix=\"\"\nshared-version={version=\"1.2.3\",abi=\"1\"}\n" : "";
    if (!versionFields.empty()) hostManifest.insert(hostManifest.find("sources="), versionFields);
    if (workspace) write(tools / "vix.toml", "format=2\n[project]\nname=\"tools\"\n" + seedManifest + hostManifest);
    write(tools / "helper.cpp", "#ifdef TARGET_ONLY\n#error target definitions leaked to host library\n#endif\nint base(){return 30;}\n");
    write(tools / "codegen.cpp", R"(#include <fstream>
#include <string>
#include "bootstrap.hpp"
#ifndef NDEBUG
#error target Debug profile leaked into the default Release host tool
#endif
#ifdef TARGET_ONLY
#error target definitions leaked into the host tool
#endif
int base();
int main(int argc,char**argv){
  if(argc!=4)return 17;
  std::ifstream input(argv[1]),seedInput(argv[2]);int value=0,seed=0;input>>value;seedInput>>seed;
  if(!input||!seedInput||seed!=bootstrap_value)return 18;
  try{std::ofstream output(argv[3]);output<<"#pragma once\ninline constexpr int generated_value="<<(base()+bootstrap_value+value)<<";\n";return output?0:19;}
  catch(...){return 20;}
}
)");
    const auto tool = workspace ? "tool={host-target=\"codegen\",member=\"tools\"}\n" : "tool={host-target=\"codegen\"}\n";
    write(root.path / "vix.toml", std::string{"format=2\n[project]\nname=\"host-consumer\"\n"} +
        (workspace ? "[[workspace.members]]\nname=\"tools\"\npath=\"tools member\"\n" : "") + seedManifest +
        "[[generators]]\nname=\"final\"\n" + tool + R"(arguments=["{input:0}","{input:1}","{output:0}"]
inputs=["input",{generator="seed",output="seed-value"}]
outputs=["generated.hpp"]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
definitions={private=["TARGET_ONLY=1"]}
compile={private={exceptions=false}}
generated-includes=[{generator="final",visibility="private"}]
)" + (workspace ? "" : hostManifest));
    write(root.path / "main.cpp", R"(#include <iostream>
#include "generated.hpp"
#ifndef TARGET_ONLY
#error selected target definition was lost
#endif
#ifdef NDEBUG
#error host Release profile leaked to Debug target
#endif
int main(){std::cout<<generated_value;}
)");
    write(root.path / "target-headers/fstream", "#error target CPATH leaked into host compiler\n");
    Environment targetIncludes("CPATH", (root.path / "target-headers").string());
    Environment targetArchiver("AR", (root.path / "missing target archiver").string());
#ifndef _MSC_VER
    Environment targetLinkerFlags("LDFLAGS", "-Wl,--as-needed");
#endif
    NativeBuildRequest request; request.projectRoot = root.path; request.target = "app";
    request.compiler = VIX_ENGINE_TEST_COMPILER; request.host.compiler = VIX_ENGINE_TEST_COMPILER; request.jobs = 2;
    const auto first = Engine{}.build(request); check(first); run(first, "41");
    require(first.preparation.hostContext && first.preparation.hostContext->configuration == "release" &&
        first.context.configuration == "debug" && first.context.id != first.preparation.hostContext->id,
        "host and target profile identities were not separated");
    require(std::all_of(first.preparation.hostArtifacts.begin(), first.preparation.hostArtifacts.end(), [](const auto &artifact) { return artifact.role == native::NativeBuildRole::host; }),
        "host artifacts lost their structured provenance");
    bool sawHost = false;
    for (const auto &task : first.preparation.plan.tasks)
      if (task.id.starts_with("host:"))
      {
        sawHost = true;
        require(!task.inheritEnvironment && std::find(task.command.begin(), task.command.end(), "-Wl,--as-needed") == task.command.end(),
            "target environment or linker options leaked into host command");
        require(std::none_of(task.environment.begin(), task.environment.end(), [](const auto &entry) {
          return entry.first == "CPATH" || entry.first == "AR" || entry.first == "LDFLAGS";
        }), "host compiler inherited target input search paths or tools");
      }
    require(sawHost, "no actual host build tasks were executed");
    const auto warm = Engine{}.build(request); check(warm); run(warm, "41");
    require(warm.execution.tasksRun == 0, "unchanged host tool or generated consumers rebuilt");
    if (!versionFields.empty())
    {
      const auto runtime = std::find_if(warm.preparation.hostArtifacts.begin(), warm.preparation.hostArtifacts.end(),
          [](const auto &value) { return value.kind == native::TargetKind::shared_library; });
      require(runtime != warm.preparation.hostArtifacts.end() && runtime->aliases.size() == 2, "versioned host library aliases were not retained");
      const auto alias = runtime->aliases.front();
      const auto observed = std::find_if(warm.preparation.inputs.observations.begin(), warm.preparation.inputs.observations.end(),
          [&](const auto &value) { return value.path == alias; });
      require(observed != warm.preparation.inputs.observations.end() && observed->symbolicTargetAtLoad == runtime->path.filename(),
          "production host preparation omitted the literal runtime alias identity");
      native::NativeBuildPlan gate; gate.configurationInputs = warm.preparation.inputs.observations;
      std::string diagnostic;
      fs::remove(alias); fs::create_symlink(runtime->path, alias);
      require(!native::native_plan_configuration_matches(gate, diagnostic) && diagnostic.find("alias changed") != std::string::npos,
          "a changed host alias was accepted because its resolved bytes remained identical");
      fs::remove(alias); fs::create_symlink(runtime->path.filename(), alias);
      require(native::native_plan_configuration_matches(gate, diagnostic), "restoring the runtime alias did not restore its observed contract");
    }
    if (!workspace)
    {
      auto defaults = request; defaults.target.reset();
      defaults.resolvedTargets = native::plan_native_generation(first.project, {}, root.path).targets;
      defaults.resolvedManifestIdentity = *sha256_file(root.path / "vix.toml");
      const auto resolvedDefault = Engine{}.build(defaults); check(resolvedDefault); run(resolvedDefault, "41");
      require(resolvedDefault.execution.tasksRun == 0 && resolvedDefault.plan.artifacts.size() == 1 &&
          resolvedDefault.plan.artifacts.front().target == "app",
          "resolved default build compiled a host-only tool in the target context");
    }
    write(root.path / "input", "7"); const auto changedInput = Engine{}.build(request); check(changedInput); run(changedInput, "42");
    require(std::none_of(changedInput.preparation.plan.tasks.begin(), changedInput.preparation.plan.tasks.end(), [](const auto &task) { return task.id.starts_with("host:"); }),
        "ordinary generator input change recompiled a host tool");
    write(root.path / "input", "6");
    const auto toolArtifact = std::find_if(first.preparation.hostArtifacts.begin(), first.preparation.hostArtifacts.end(),
        [](const auto &artifact) { return artifact.kind == native::TargetKind::executable; });
    require(toolArtifact != first.preparation.hostArtifacts.end(), "host tool provenance omitted its executable");
    const auto oldToolBytes = sha256_file(toolArtifact->path);
    const auto helper = read(tools / "helper.cpp"); auto changedHelper = helper;
    const auto helperStamp = fs::last_write_time(tools / "helper.cpp");
    changedHelper.replace(changedHelper.find("30"), 2, "31"); write(tools / "helper.cpp", changedHelper);
    fs::last_write_time(tools / "helper.cpp", helperStamp);
    const auto changedTool = Engine{}.build(request); check(changedTool); run(changedTool, "42");
#if defined(__linux__)
    if (shared) require(oldToolBytes == sha256_file(toolArtifact->path),
        "shared runtime fixture changed executable bytes and no longer independently exercises runtime closure identity");
#endif
    write(tools / "helper.cpp", helper); fs::last_write_time(tools / "helper.cpp", helperStamp);
    const auto restored = Engine{}.build(request); check(restored); run(restored, "41");
    request.host.compiler = (root.path / "missing host compiler").string();
    const auto incompatible = Engine{}.build(request);
    require(!incompatible.success() && incompatible.execution.tasksRun == 0 && incompatible.diagnostic.find("host tool compiler") != std::string::npos,
        "invalid host compiler silently fell back to a target executable");
    request.host.compiler = VIX_ENGINE_TEST_COMPILER;
    const auto manifest = tools / "vix.toml"; const auto previous = read(manifest);
    auto imported = previous;
    if (!versionFields.empty()) imported.erase(imported.find(versionFields), versionFields.size());
    const std::string source = "sources=[\"helper.cpp\"]";
    imported.replace(imported.find(source), source.size(), "artifact=\"unused.a\"");
    if (shared) imported.replace(imported.find("kind=\"shared\""), std::string_view{"kind=\"shared\""}.size(), "kind=\"static\"");
    write(manifest, imported);
    const auto wrongRole = Engine{}.build(request);
    require(!wrongRole.success() && wrongRole.execution.tasksRun == 0 && wrongRole.diagnostic.find("target-role imported library") != std::string::npos,
        "host tool implicitly consumed an imported target binary");
    write(manifest, previous);
  }
}
int main()
{
  native::NativeToolchainEnvironment absent, empty; empty.variables = {{"PATH", ""}};
  require(!absent.value("PATH") && empty.value("PATH") == "" && absent.identity() != empty.identity(), "absent and empty host environments were conflated");
  native::NativeToolchainEnvironment overrides; overrides.variables = {{"LC_ALL", "ignored"}};
  process::Command probe; probe.environment = {{"LC_ALL", "C"}}; overrides.apply(probe);
  require(!probe.inheritEnvironment && probe.environment.size() == 1 && probe.environment.front().second == "C", "explicit probe override lost its precedence");
  const fs::path self{VIX_ENGINE_TEST_GENERATOR}; qualify(self, false, false); qualify(self, true, true);
}
