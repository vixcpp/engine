#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/Process.hpp>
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
  void execute_contract(const fs::path &root, const std::string &self)
  {
    write(root / "vix.toml", fixture);
    write(root / "main.cpp", "int main(){return 0;}\n");
    write(root / "include/requirements.hpp", "#if __cplusplus<=202002L || defined(__EXCEPTIONS) || defined(__GXX_RTTI)\n#error wrong native compile context\n#endif\n");
    const std::string rejected = "#include <requirements.hpp>\nstatic_assert(false,\"vix_compile_rejected_marker\");int main(){return 0;}\n";
    write(root / "negative.cpp", rejected);
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release";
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
    require(!startup.success() && startup.diagnostic.find("expected source diagnostic") != std::string::npos,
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
    process::Command command; command.argv = {VIX_ENGINE_TEST_COMPILER};
    command.argv.insert(command.argv.end(), arguments.begin(), arguments.end());
    const auto result = process::execute(command);
    std::cout << result.output; return result.exitCode;
  }
#else
  (void)argc; (void)argv;
#endif
  model_contract();
#ifdef VIX_ENGINE_TEST_COMPILER
  TempRoot root; execute_contract(root.path, fs::absolute(argv[0]).string());
#endif
}
