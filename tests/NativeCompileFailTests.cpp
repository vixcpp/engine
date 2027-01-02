#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/Process.hpp>
#include <vix/env/Env.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
namespace fs = std::filesystem;
namespace n = vix::engine::native;
using namespace vix::engine;
namespace
{
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
  const std::string fixture = R"(format=2
[project]
name="compile-checks"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
[[targets]]
name="headers"
kind="interface"
cxx-standard="c++23"
includes={interface=["include"]}
[[targets]]
name="negative"
kind="executable"
default-build=false
sources=["negative.cpp"]
uses={private=["headers"]}
compile={private={exceptions=false,rtti=false}}
[[tests]]
name="reject"
kind="compile-fail"
target="negative"
expected-diagnostic="vix_compile_rejected_marker"
)";
  void model_contract()
  {
    auto parsed = n::parse_native_manifest_text(fixture);
    require(parsed.valid() && n::validate_native_project(*parsed.value).valid(), "compile-fail declaration was rejected");
    require(!parsed.value->targets.back().defaultBuild && parsed.value->tests.front().kind == n::NativeTestKind::compile_fail,
        "compile-fail/default-build semantics were lost");
    auto positive = fixture;
    positive.replace(positive.find("kind=\"compile-fail\""), std::string{"kind=\"compile-fail\""}.size(), "kind=\"compile-pass\"");
    positive.erase(positive.find("expected-diagnostic="));
    const auto accepted = n::parse_native_manifest_text(positive);
    require(accepted.valid() && n::validate_native_project(*accepted.value).valid(), "compile-pass declaration was rejected");
    auto positiveProject = *accepted.value;
    positiveProject.targets.back().kind = n::TargetKind::static_library;
    require(n::validate_native_project(positiveProject).valid(), "no-main positive check requires an executable");
    positiveProject.tests.front().expectedExitCode = 1;
    require(!n::validate_native_project(positiveProject).valid(), "compile-pass accepted a nonzero compiler status");
    positiveProject = *accepted.value; positiveProject.tests.front().runner = {"unchecked-launcher"};
    require(!n::validate_native_project(positiveProject).valid(), "a runner bypassed owned compiler execution");
    positiveProject = *accepted.value; positiveProject.tests.front().arguments = {"-DUNCHECKED"};
    require(!n::validate_native_project(positiveProject).valid(), "positive program arguments became compiler arguments");
    positiveProject = *accepted.value; positiveProject.tests.front().expectedDiagnostic = "ignored";
    require(!n::validate_native_project(positiveProject).valid(), "compile-pass accepted a rejection predicate");
    positiveProject = *accepted.value; positiveProject.targets.back().sources.push_back("second.cpp");
    require(!n::validate_native_project(positiveProject).valid(), "compiler check accepted multiple translation units");
    const auto nonzeroPositive = n::parse_native_manifest_text(positive + "expected-exit-code=1\n");
    require(!nonzeroPositive.valid() && nonzeroPositive.issues.front().fieldPath == "tests[0].expected-exit-code",
        "positive nonzero status lacks its field diagnostic");
    auto project = *parsed.value; project.targets.back().defaultBuild = true;
    require(!n::validate_native_project(project).valid(), "negative source participates in ordinary builds");
    project = *parsed.value; project.tests.front().expectedDiagnostic.clear();
    require(!n::validate_native_project(project).valid(), "negative test lacks a diagnostic predicate");
    project = *parsed.value; project.tests.front().arguments = {"-fplugin=unknown"};
    require(!n::validate_native_project(project).valid(), "program argv was used as unchecked compiler options");
    auto zero = fixture + "expected-exit-code=0\n";
    const auto invalid = n::parse_native_manifest_text(zero);
    require(!invalid.valid() && invalid.issues.front().fieldPath == "tests[0].expected-exit-code", "zero compile-fail exit was accepted");
  }
#ifdef VIX_ENGINE_TEST_COMPILER
  struct TempRoot
  {
    fs::path path;
    TempRoot()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix-compile-check-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = candidate; return; }
      }
      throw std::runtime_error("cannot create isolated compile-fail fixture");
    }
    ~TempRoot() { std::error_code error; fs::remove_all(path, error); }
    TempRoot(const TempRoot &) = delete;
    TempRoot &operator=(const TempRoot &) = delete;
  };
  void write(const fs::path &path, const std::string &text)
  { fs::create_directories(path.parent_path()); std::ofstream out(path, std::ios::binary); out << text; require(out.good(), "fixture write failed"); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    { std::cerr << result.diagnostic << '\n'; for (const auto &task : result.execution.taskResults) std::cerr << task.output; }
    require(result.success(), "native compile-fail operation failed");
  }
  void positive_contract(const fs::path &root, const std::string &self)
  {
    auto manifest = fixture;
    manifest.replace(manifest.find("kind=\"compile-fail\""), std::string{"kind=\"compile-fail\""}.size(), "kind=\"compile-pass\"");
    manifest.erase(manifest.find("expected-diagnostic="));
    manifest.replace(manifest.find("name=\"reject\""), std::string{"name=\"reject\""}.size(), "name=\"accept\"");
    const auto target = manifest.find("name=\"negative\"");
    manifest.replace(manifest.find("kind=\"executable\"", target), std::string{"kind=\"executable\""}.size(), "kind=\"static\"");
    write(root / "vix.toml", manifest);
    write(root / "main.cpp", "int main(){return 0;}\n");
    write(root / "include/requirements.hpp", "#if __cplusplus<=202002L || defined(__EXCEPTIONS) || defined(__GXX_RTTI)\n#error wrong native compile context\n#endif\n");
    const std::string valid = "#include <requirements.hpp>\n#warning vix_positive_warning\nstatic_assert(41==41,\"vix_positive_rejection\");\n";
    write(root / "negative.cpp", valid);
    NativeBuildRequest request; request.jobs = 2; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release";
    Engine engine;
    const auto ordinary = engine.build(request); check(ordinary);
    for (unsigned attempt = 0; attempt < 2; ++attempt)
    {
      const auto checked = engine.check_native_compile_test(request, "accept"); check(checked);
      require(checked.execution.tasksRun == 1 && checked.plan.artifacts.empty() && checked.plan.publications.size() == 1 &&
          checked.plan.cachedObjects.empty(), "positive check was cached, linked or archived");
      const auto &task = checked.execution.taskResults.front();
      require(task.started && task.exitCode == 0 && !task.timedOut && !task.interrupted, "positive check lacks successful compiler execution");
      const auto &arguments = checked.plan.tasks.front().command;
      require(std::find(arguments.begin(), arguments.end(), "-c") != arguments.end() &&
          std::find(arguments.begin(), arguments.end(), "-fsyntax-only") == arguments.end(), "positive check skipped real object compilation");
      for (const auto &publication : checked.plan.publications)
        require(!fs::exists(publication.temporaryPath) && !fs::exists(publication.temporaryDependencyFile) &&
            !fs::exists(publication.finalPath) && !fs::exists(publication.finalDependencyFile),
            "compiler-check object or dependency output was admitted to the build");
      require(std::any_of(checked.execution.diagnostics.begin(), checked.execution.diagnostics.end(), [](const auto &diagnostic) {
        return diagnostic.severity == vix::diagnostics::Severity::warning && diagnostic.title.find("vix_positive_warning") != std::string::npos;
      }), "positive compilation lost its warning or treated it as an error");
    }
    const auto timestamp = fs::last_write_time(root / "negative.cpp");
    auto invalid = valid; invalid.replace(invalid.find("41==41"), 6, "42==41");
    write(root / "negative.cpp", invalid); fs::last_write_time(root / "negative.cpp", timestamp);
    const auto rejected = engine.check_native_compile_test(request, "accept");
    require(!rejected.success() && rejected.execution.taskResults.size() == 1 && rejected.execution.taskResults.front().started && rejected.execution.taskResults.front().exitCode != 0 &&
        std::any_of(rejected.execution.diagnostics.begin(), rejected.execution.diagnostics.end(), [](const auto &diagnostic) {
          return diagnostic.severity == vix::diagnostics::Severity::error && diagnostic.title.find("vix_positive_rejection") != std::string::npos;
        }), "positive check accepted changed same-size, restored-time source");
    write(root / "negative.cpp", valid); fs::last_write_time(root / "negative.cpp", timestamp);
    check(engine.check_native_compile_test(request, "accept"));
    const auto warm = engine.build(request); check(warm); require(warm.plan.tasks.empty(), "positive checks dirtied an ordinary build");
    const auto registration = n::parse_native_manifest_text(manifest);
    require(registration.valid(), "positive compiler-check fixture is invalid");
    const auto hookPlan = n::plan_native_project(*registration.value, root, warm.plan.buildRoot,
        warm.plan.compiler, warm.plan.compilerIdentity, request.profile, SanitizerMode::None,
        "negative", {}, {}, {}, nullptr, nullptr, &registration.value->tests.front());
    require(hookPlan.valid() && hookPlan.publications.size() == 1 &&
        fs::is_directory(hookPlan.publications.front().temporaryPath.parent_path()),
        "compiler-check planning did not create isolated output staging");
    bool invoked = false; Options options;
    options.taskExecutor = [&](const auto &) { invoked = true; return BuildTaskResult{}; };
    const auto forged = engine.execute_native_plan(hookPlan, options);
    require(!forged.execution.success() && !invoked, "compiler check accepted a frontend executor as compiler provenance");
    require(!fs::exists(hookPlan.publications.front().temporaryPath.parent_path()),
        "rejected frontend execution retained compiler-check staging");
    request.compiler = self;
    write(root / "vix.toml", manifest + "environment={VIX_FAKE_COMPILE_PASS=\"1\"}\n");
    const auto noObject = engine.check_native_compile_test(request, "accept");
    require(!noObject.success() && noObject.execution.taskResults.front().exitCode == 0 &&
        noObject.diagnostic.find("publishable artifact") != std::string::npos,
        "zero compiler status without an actual object passed the compiler check");
    write(root / "vix.toml", manifest + "environment={VIX_MUTATE_POSITIVE_SOURCE=\"1\"}\n");
    const auto mutated = engine.check_native_compile_test(request, "accept");
    require(!mutated.success() && mutated.execution.taskResults.front().exitCode == 0 &&
        mutated.diagnostic.find("changed") != std::string::npos, "source mutation during positive compilation was accepted");
    for (const auto &publication : mutated.plan.publications)
      require(!fs::exists(publication.temporaryPath) && !fs::exists(publication.finalPath), "failed positive check retained object output");
    write(root / "negative.cpp", valid); write(root / "vix.toml", manifest);
    request.compiler = VIX_ENGINE_TEST_COMPILER;
    request.profile = "debug"; check(engine.check_native_compile_test(request, "accept"));
    request.target = "negative";
    const auto explicitBuild = engine.build(request); check(explicitBuild);
    require(explicitBuild.plan.artifacts.size() == 1, "ordinary explicit static target did not build");
    const auto archive = explicitBuild.plan.artifacts.front().path;
    const auto archiveTime = fs::last_write_time(archive);
    const auto archiveSize = fs::file_size(archive);
    request.target.reset();
    const auto checkedExisting = engine.check_native_compile_test(request, "accept"); check(checkedExisting);
    require(fs::file_size(archive) == archiveSize && fs::last_write_time(archive) == archiveTime,
        "compiler check replaced an existing ordinary archive");
    require(checkedExisting.plan.publications.size() == 1 &&
        fs::is_regular_file(checkedExisting.plan.publications.front().finalPath) &&
        fs::is_regular_file(checkedExisting.plan.publications.front().finalDependencyFile),
        "compiler check discarded ordinary object or dependency outputs");
    request.target = "negative";
    const auto explicitWarm = engine.build(request); check(explicitWarm);
    require(explicitWarm.plan.tasks.empty(), "compiler check invalidated ordinary cache or archive evidence");
    request.target.reset();
    write(root / "member/vix.toml", manifest);
    write(root / "member/main.cpp", "int main(){return 0;}\n");
    write(root / "member/negative.cpp", valid);
    write(root / "member/include/requirements.hpp", "#if __cplusplus<=202002L\n#error missing member requirement\n#endif\n");
    write(root / "vix.toml", "format=2\n[project]\nname=\"positive-workspace\"\n[[workspace.members]]\nname=\"member\"\npath=\"member\"\n");
    const auto member = engine.check_native_compile_test(request, "member::accept"); check(member);
    require(member.execution.tasksRun == 1 && member.plan.artifacts.empty(), "positive member check lost its independent context");
  }
  void execute_contract(const fs::path &root, const std::string &self)
  {
    write(root / "vix.toml", fixture);
    write(root / "main.cpp", "int main(){return 0;}\n");
    write(root / "include/requirements.hpp", "#if __cplusplus<=202002L || defined(__EXCEPTIONS) || defined(__GXX_RTTI)\n#error wrong native compile context\n#endif\n");
    write(root / "include/reject.hpp", "#include <requirements.hpp>\n"
        "template<class T> void reject(){static_assert(sizeof(T)==0,\"vix_compile_rejected_marker\");}\n");
    const std::string rejected = "#include <requirements.hpp>\nstatic_assert(false,\"vix_compile_rejected_marker\");int main(){return 0;}\n";
    write(root / "negative.cpp", rejected);
    NativeBuildRequest request; request.jobs = 2; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release";
    Engine engine;
    auto built = engine.build(request); check(built);
    require(built.plan.artifacts.size() == 1 && built.plan.artifacts.front().target == "app", "ordinary build included a negative target");
    const auto warm = engine.build(request); check(warm); require(warm.plan.tasks.empty(), "ordinary warm build started work");
    for (unsigned i = 0; i < 2; ++i)
    {
      auto result = engine.check_native_compile_test(request, "reject"); check(result);
      require(result.plan.artifacts.empty() && result.plan.publications.empty() && result.execution.tasksRun == 1 &&
          result.execution.taskResults.front().started && result.execution.taskResults.front().exitCode != 0,
          "negative check was cached or published an artifact");
      const auto &args = result.plan.tasks.front().command;
      require(std::find(args.begin(), args.end(), "-fsyntax-only") != args.end() && std::find(args.begin(), args.end(), "-o") == args.end(),
          "compile-fail used an artifact-producing compiler command");
      require(!result.plan.configurationInputs.empty(), "negative source observation was not bound to execution");
      require(std::any_of(result.execution.diagnostics.begin(), result.execution.diagnostics.end(), [](const auto &diagnostic) {
        return diagnostic.severity == vix::diagnostics::Severity::error;
      }), "expected compiler diagnostic was discarded");
    }
    write(root / "negative.cpp", "#include <reject.hpp>\nint main(){reject<int>();}\n");
    const auto included = engine.check_native_compile_test(request, "reject"); check(included);
    require(std::any_of(included.execution.diagnostics.begin(), included.execution.diagnostics.end(), [](const auto &diagnostic) {
      return diagnostic.category == vix::diagnostics::Category::compiler && diagnostic.primary &&
          diagnostic.title.find("vix_compile_rejected_marker") != std::string::npos &&
          std::any_of(diagnostic.evidence.begin(), diagnostic.evidence.end(), [](const auto &range) {
            return range.complete && range.retainedBytes != 0 && range.source.ends_with(":output");
          });
    }), "header/template rejection lost its original compiler evidence");
    write(root / "negative.cpp", "int main(){return 0;}\n");
    const auto accepted = engine.check_native_compile_test(request, "reject");
    require(!accepted.success() && accepted.diagnostic.find("compiler accepted") != std::string::npos &&
        accepted.execution.taskResults.front().exitCode == 0, "accepted source was reported as a passing negative check");
    require(std::none_of(accepted.execution.diagnostics.begin(), accepted.execution.diagnostics.end(), [](const auto &diagnostic) {
      return diagnostic.code == "C0000";
    }), "successful compiler was classified as a compiler-reported error");
    write(root / "negative.cpp", "int main(){int n=\"vix_compile_rejected_marker\";return n;}\n");
    const auto excerpt = engine.check_native_compile_test(request, "reject");
    require(!excerpt.success() && excerpt.diagnostic.find("expected source diagnostic") != std::string::npos,
        "source excerpt satisfied the diagnostic predicate");
    write(root / "negative.cpp", rejected);
    request.compiler = self;
    const auto startup = engine.check_native_compile_test(request, "reject");
    require(!startup.success() && startup.diagnostic.find("expected source diagnostic") != std::string::npos &&
        std::any_of(startup.execution.taskResults.begin(), startup.execution.taskResults.end(), [](const auto &task) {
          return task.started && task.output.find("from compiler startup") != std::string::npos;
        }),
        "compiler startup text qualified as a source rejection");
    request.compiler = VIX_ENGINE_TEST_COMPILER;
    std::atomic<bool> stop{true}; request.stopRequested = &stop;
    require(engine.check_native_compile_test(request, "reject").execution.status == ExecutionStatus::Cancelled,
        "cancellation qualified as a negative check");
    request.stopRequested = nullptr;
    const auto recovered = engine.check_native_compile_test(request, "reject"); check(recovered);
    const auto finalWarm = engine.build(request); check(finalWarm); require(finalWarm.plan.tasks.empty(), "compile checks dirtied ordinary artifacts");
    auto stale = recovered.plan;
    write(root / "negative.cpp", "int main(){return 0;}\n");
    const auto changed = engine.execute_native_plan(stale, {});
    require(!changed.execution.success() && changed.execution.tasksRun == 0,
        "a modified negative source reused a prior planning observation");
    write(root / "member/vix.toml", fixture);
    write(root / "member/main.cpp", "int main(){return 0;}\n");
    write(root / "member/negative.cpp", rejected);
    write(root / "member/include/requirements.hpp", "#if __cplusplus<=202002L\n#error missing member requirement\n#endif\n");
    write(root / "vix.toml", R"(format=2
[project]
name="compile-workspace"
[[workspace.members]]
name="member"
path="member"
[[targets]]
name="root"
kind="executable"
sources=["main.cpp"]
)");
    const auto workspaceBuild = engine.build(request); check(workspaceBuild);
    require(std::none_of(workspaceBuild.plan.artifacts.begin(), workspaceBuild.plan.artifacts.end(), [](const auto &artifact) {
      return artifact.target.find("negative") != std::string::npos;
    }), "workspace default selection included negative target");
    const auto workspaceCheck = engine.check_native_compile_test(request, "member::reject"); check(workspaceCheck);
    require(workspaceCheck.execution.tasksRun == 1 && workspaceCheck.plan.artifacts.empty(),
        "member test did not use its independent compile context");

  }
#endif
}
int main(int argc, char **argv)
{
#ifdef VIX_ENGINE_TEST_COMPILER
  if (argc > 1)
  {
    const std::vector<std::string> arguments(argv + 1, argv + argc);
    if (std::find(arguments.begin(), arguments.end(), "-fsyntax-only") != arguments.end())
    { std::cerr << "error: vix_compile_rejected_marker from compiler startup\n"; return 2; }
    const bool compiling = std::find(arguments.begin(), arguments.end(), "-c") != arguments.end();
    if (compiling && vix::env::has("VIX_FAKE_COMPILE_PASS")) return 0;
    process::Command command; command.argv = {VIX_ENGINE_TEST_COMPILER};
    command.argv.insert(command.argv.end(), arguments.begin(), arguments.end());
    command.mergeStdErr = false;
    process::ObservationOptions options; options.retainedBytes = 1024 * 1024;
    const auto result = process::observe(command, options);
    const bool complete = result.started && result.evidenceComplete && result.captureComplete && result.inputComplete &&
        !result.interrupted && !result.timedOut;
    if (compiling && complete && result.exitCode == 0 && vix::env::has("VIX_MUTATE_POSITIVE_SOURCE"))
    {
      const auto source = std::find(arguments.begin(), arguments.end(), "-c");
      if (source + 1 != arguments.end()) { std::ofstream output(*(source + 1), std::ios::app); output << "\n// changed during compilation\n"; }
    }
    std::cout << result.stdoutEvidence; std::cerr << result.stderrEvidence;
    return complete ? result.exitCode : 127;
  }
#else
  (void)argc; (void)argv;
#endif
  model_contract();
#ifdef VIX_ENGINE_TEST_COMPILER
  TempRoot root; execute_contract(root.path / "negative", fs::absolute(argv[0]).string());
  positive_contract(root.path / "positive", fs::absolute(argv[0]).string());
#endif
}
