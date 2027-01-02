#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <chrono>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto next = fs::temp_directory_path() / ("vix native generator " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(next)) { path = fs::canonical(next); return; }
      }
      throw std::runtime_error("cannot create isolated native generation fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
  };
  void write(const fs::path &path, const std::string &bytes)
  { fs::create_directories(path.parent_path()); std::ofstream file(path, std::ios::binary); file << bytes; require(file.good(), "fixture write failed"); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &issue : result.plan.issues) std::cerr << issue << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.taskId << ": " << task.output << '\n';
    }
    require(result.success(), "native generation build failed");
  }
  void run(const NativeBuildResult &result, std::string_view expected)
  {
    for (const auto &artifact : result.plan.artifacts)
      if (artifact.target == "app")
      {
        process::Command command; command.argv = {artifact.path.string()};
        const auto executed = process::execute(command);
        require(executed.success() && executed.output == expected, "native artifact does not match generated inputs"); return;
      }
    require(false, "selected native executable was not published");
  }
}
int main()
{
  Root stdoutRoot;
  write(stdoutRoot.path / "value", "41");
  write(stdoutRoot.path / "main.cpp", "#include <iostream>\n#include <value.hpp>\nint main(){std::cout<<stdout_value;}\n");
  NativeBuildRequest stdoutRequest; stdoutRequest.jobs = 2; stdoutRequest.projectRoot = stdoutRoot.path; stdoutRequest.compiler = VIX_ENGINE_TEST_COMPILER;
  n::NativeProject stdoutProject; stdoutProject.format = 2; stdoutProject.name = "stdout-generator";
  n::NativeGenerator stdoutGenerator; stdoutGenerator.name = "header"; stdoutGenerator.executable = VIX_ENGINE_TEST_GENERATOR;
  stdoutGenerator.arguments = {"--stdout-header", "{input:0}"}; stdoutGenerator.inputs = {{"value", {}, {}}};
  stdoutGenerator.outputs = {"include/value.hpp"}; stdoutGenerator.stdoutOutput = stdoutGenerator.outputs.front();
  stdoutProject.generators.push_back(stdoutGenerator);
  n::NativeTarget stdoutTarget; stdoutTarget.name = "app"; stdoutTarget.sources = {"main.cpp"};
  stdoutTarget.generatedIncludes = {{n::UsageVisibility::private_, "header", "include"}};
  stdoutProject.targets.push_back(stdoutTarget); stdoutRequest.sourceProject = stdoutProject;
  const auto stdoutFirst = Engine{}.build(stdoutRequest); check(stdoutFirst); run(stdoutFirst, "41");
  const auto stdoutWarm = Engine{}.build(stdoutRequest); check(stdoutWarm);
  require(stdoutWarm.execution.tasksRun == 0 && stdoutWarm.preparation.execution.tasksRun == 0, "unchanged stdout header repeated generation or compilation");
  write(stdoutRoot.path / "value", "42");
  const auto stdoutChanged = Engine{}.build(stdoutRequest); check(stdoutChanged); run(stdoutChanged, "42");

  Root root;
  NativePreparationRequest invalid;
  invalid.projectRoot = root.path / "missing project"; invalid.stateRoot = root.path / "state";
  const auto rejected = Engine{}.prepare_native_inputs(invalid, Options{});
  require(!rejected.success() && !fs::exists(invalid.projectRoot), "invalid preparation created an input project directory");
#ifdef _WIN32
  const auto executable = "tools/generator.exe";
#else
  const auto executable = "tools/generator";
#endif
  fs::create_directories(root.path / "tools"); fs::copy_file(fs::path{VIX_ENGINE_TEST_GENERATOR}, root.path / executable);
  write(root.path / "input data", "41");
  write(root.path / "main.cpp", "#include <iostream>\n#include \"generated.hpp\"\nint other();int main(){std::cout<<from_generated()+other()-generated_value;}\n");
  write(root.path / "other.cpp", "#include \"generated.hpp\"\nint other(){return generated_value;}\n");
  write(root.path / "vix.toml", std::string{R"(format=2
[project]
name="native-generators"
[[generators]]
name="schema"
tool={executable=")"} + executable + R"("}
arguments=["--generate","{input:0}","{output:0}","{output:1}","literal argument with spaces"]
inputs=["input data"]
outputs=["api/generated.hpp","generated.cpp"]
working-directory="isolated work"
timeout-ms=1000
[[targets]]
name="core"
kind="static"
generated-sources=[{generator="schema",output="generated.cpp"}]
generated-includes=[{generator="schema",path="api",visibility="public"}]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp","other.cpp"]
uses={private=["core"]}
[[targets]]
name="unselected"
kind="executable"
sources=["missing intentionally.cpp"]
default-build=false
)");
  // Source availability is a separate established declaration contract.
  write(root.path / "missing intentionally.cpp", "int main(){return 0;}");
#ifndef _WIN32
  {
    Root outside; fs::create_directory(outside.path / "child"); write(outside.path / "input data", "42");
    fs::create_directory_symlink(outside.path / "child", root.path / "jump");
    auto parsed = native::parse_native_manifest_file(root.path / "vix.toml"); require(parsed.valid(), "cannot parse locator regression fixture");
    parsed.value->generators.front().inputs.front().path = "jump/../input data";
    const auto escaped = native::validate_native_build_paths(*parsed.value, root.path);
    require(std::any_of(escaped.issues.begin(), escaped.issues.end(), [](const auto &issue) {
      return issue.subject == "generators.schema.inputs" && issue.message.find("outside project root") != std::string::npos;
    }), "lexical normalization concealed an escaping generator input locator");
    fs::remove(root.path / "jump");
  }
#endif
  NativeBuildRequest request; request.projectRoot = root.path; request.profile = "release";
  request.compiler = VIX_ENGINE_TEST_COMPILER; request.target = "app"; request.jobs = 2;
  const auto first = Engine{}.build(request); check(first); run(first, "41");
  require(first.preparation.execution.tasksRun == 1 && first.plan.generatedSources.size() == 1,
      "generator was not represented as an Engine task or source provenance was lost");
  require(std::none_of(first.plan.artifacts.begin(), first.plan.artifacts.end(), [](const auto &artifact) { return artifact.target == "unselected"; }),
      "selected generation built an unrelated target");
  auto guarded = native::plan_native_project(first.project, root.path, first.context.backendDir,
      first.plan.compiler, first.plan.compilerIdentity, "release", SanitizerMode::None, "app", {},
      first.context.toolchain.libstdcxxAbi, {}, nullptr, nullptr, nullptr, &first.preparation.inputs);
  require(guarded.valid(), "cannot plan prepared generator consumer");
  const auto unexpected = first.preparation.inputs.outputSets.front()->directory / "api/undeclared.hpp";
  write(unexpected, "#pragma once\n");
  const auto refused = Engine{}.execute_native_plan(guarded, Options{});
  require(!refused.success() && refused.execution.tasksRun == 0 && refused.diagnostic.find("generated output set changed") != std::string::npos,
      "undeclared generated include appeared after planning but the cached artifact was certified");
  fs::remove(unexpected);
  const auto warm = Engine{}.build(request); check(warm); run(warm, "41");
  require(warm.execution.tasksRun == 0 && warm.preparation.execution.tasksSkipped == 1 && warm.plan.tasks.empty(),
      "unchanged native generation scheduled compilation, linkage or generation");
  const auto stamp = fs::last_write_time(root.path / "input data");
  for (const auto *value : {"42", "41", "42", "41"})
  {
    write(root.path / "input data", value); fs::last_write_time(root.path / "input data", stamp);
    const auto changed = Engine{}.build(request); check(changed); run(changed, value);
  }
  write(root.path / "input data", "constant A");
  const auto identical = Engine{}.build(request); check(identical); run(identical, "41");
  require(identical.preparation.execution.tasksRun == 1 && identical.plan.tasks.empty(),
      "identical generated content caused needless compilation, archiving or linkage");
  write(root.path / "input data", "constant B");
  const auto stillIdentical = Engine{}.build(request); check(stillIdentical); run(stillIdentical, "41");
  require(stillIdentical.execution.tasksRun == 1 && stillIdentical.plan.tasks.empty(), "unchanged generated bytes invalidated consumers");
  const auto outputSet = stillIdentical.preparation.inputs.outputSets.front();
  write(outputSet->directory / "api/generated.hpp", "corrupt");
  const auto repaired = Engine{}.build(request); check(repaired); run(repaired, "41");
  require(repaired.preparation.execution.tasksRun == 1 && repaired.plan.tasks.empty(), "repaired identical generated data rebuilt consumers");
  write(root.path / "input data", "fail");
  const auto failed = Engine{}.build(request);
  require(!failed.success() && failed.execution.exitCode == 17 && failed.plan.tasks.empty(),
      "failed partial generation reached compilation or lost its real exit status");
  run(repaired, "41");
  write(root.path / "input data", "41"); const auto recovered = Engine{}.build(request); check(recovered); run(recovered, "41");
  require(recovered.plan.tasks.empty(), "failure recovery lost a previous valid generated/artifact identity");
  request.profile = "debug"; const auto debug = Engine{}.build(request); check(debug); run(debug, "41");
  request.profile = "release"; const auto release = Engine{}.build(request); check(release); run(release, "41");
  require(debug.context.id != release.context.id && release.execution.tasksRun == 0, "profile contexts collided or lost compatible warm reuse");
}
