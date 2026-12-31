#include <vix/engine/Engine.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeBuildLock.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace n = vix::engine::native;
namespace
{
  void write(const fs::path &path, const std::string &text)
  { std::ofstream output(path, std::ios::binary); output << text; assert(output.good()); }
  void succeeded(const NativeBuildResult &result)
  { if (!result.success()) std::cerr << result.diagnostic << '\n'; assert(result.success()); }
  void output(const NativeBuildResult &result, std::string_view expected)
  {
    const auto artifact = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(),
        [](const auto &value) { return value.target == "app"; });
    assert(artifact != result.plan.artifacts.end());
    process::Command command;
    command.argv = {artifact->path.string()};
    const auto ran = process::execute(command);
    assert(ran.success() && ran.output == expected);
  }
}
int main()
{
  n::detail::CompilerToolQueryDirectory temporary;
  assert(!temporary.path.empty());
  const auto root = temporary.path;
  fs::create_directories(root / "include");
  constexpr auto manifest = R"(format=1
[project]
name="independent"
cxx-standard="c++20"
[[targets]]
name="headers"
kind="interface"
includes={interface=["include"]}
[[targets]]
name="core"
kind="static"
sources=["core.cpp"]
uses={private=["headers"]}
[[targets]]
name="shim"
kind="shared"
sources=["shim.cpp"]
uses={private=["core"]}
[[targets]]
name="app"
kind="executable"
sources=["main.cpp","extra.cpp"]
uses={private=["shim"]}
)";
  write(root / "vix.toml", manifest);
  write(root / "include/value.hpp", "inline constexpr int value=41;\n");
  write(root / "core.cpp", "#include \"value.hpp\"\nint core(){return value;}\n");
  write(root / "shim.cpp", "int core(); int shim(){return core();}\n");
  const std::string mainSource = "#warning independent-warning-one\n#warning independent-warning-two\n#include <iostream>\nint shim(); int extra(); int main(){std::cout<<shim()+extra()<<'\\n';}\n";
  write(root / "main.cpp", mainSource);
  write(root / "extra.cpp", "int extra(){return 0;}\n");
  Engine engine;
  NativeBuildRequest request;
  request.projectRoot = root;
  request.compiler = VIX_ENGINE_TEST_COMPILER;
  request.jobs = 2;
  request.target = "app";
  auto first = engine.build(request);
  succeeded(first); output(first, "41\n");
  const auto manifestInput = std::find_if(first.plan.configurationInputs.begin(), first.plan.configurationInputs.end(),
      [&](const auto &input) { return input.path == root / "vix.toml"; });
  assert(manifestInput != first.plan.configurationInputs.end() && manifestInput->sourceRootAtLoad == fs::canonical(root));
  assert(first.execution.diagnosticsComplete);
  assert(std::count_if(first.execution.diagnostics.begin(), first.execution.diagnostics.end(),
      [](const auto &finding) { return finding.severity == vix::diagnostics::Severity::warning &&
          finding.title.find("independent-warning") != std::string::npos; }) == 2);
  auto warm = engine.build(request);
  succeeded(warm); output(warm, "41\n");
  assert(warm.plan.tasks.empty() && warm.execution.tasksRun == 0);
  {
    n::NativeBuildLock lock(root);
    assert(lock.valid());
    const auto planned = n::plan_native_project(warm.project, root, warm.context.backendDir,
        first.plan.compiler, first.plan.compilerIdentity, request.profile, request.diagnosticMode, request.target);
    assert(planned.valid() && planned.tasks.empty());
    InterruptionScope operation(true);
    assert(operation.valid());
    Options options;
    options.forwardInterrupts = true;
    const auto borrowed = engine.execute_native_plan(planned, options, operation);
    assert(borrowed.success() && borrowed.execution.tasksRun == 0);
  }
  auto requiresUsage = first.project;
  requiresUsage.targets.back().sdkRequirements.push_back({n::UsageVisibility::private_, "example"});
  n::NativeSdkUsage badUsage;
  badUsage.prefix = root;
  badUsage.fingerprint = "prepared-usage";
  n::NativeSdkComponent component;
  component.name = "example"; component.kind = "interface";
  component.requiresComponents = {"missing"};
  badUsage.components.emplace("example", component);
  auto badRequirements = n::plan_native_project(requiresUsage, root, first.context.backendDir,
      request.compiler, first.plan.compilerIdentity, request.profile, request.diagnosticMode,
      request.target, root, "", badUsage);
  assert(!badRequirements.valid() && badRequirements.issues.front().find("dependency is missing: missing") != std::string::npos);
  badUsage.components.at("example").requiresComponents.clear();
  auto interfaceUsage = n::plan_native_project(requiresUsage, root, first.context.backendDir,
      request.compiler, first.plan.compilerIdentity, request.profile, request.diagnosticMode,
      request.target, root, "", badUsage);
  assert(interfaceUsage.valid());
  {
    // A separate SDK consumer must not add files to the incremental fixture's
    // include namespace or reuse its caller-owned build context.
    n::detail::CompilerToolQueryDirectory sdkFixture;
    assert(!sdkFixture.path.empty());
    const auto sdkRoot = sdkFixture.path;
    fs::create_directory(sdkRoot / "include");
    const auto sdkArchive = sdkRoot / "library.a";
    for (const auto &artifact : first.plan.artifacts)
      if (artifact.target == "core") fs::copy_file(artifact.path, sdkArchive);
    const auto sdkDigest = sha256_file(sdkArchive); assert(sdkDigest);
    auto declaredSdk = badUsage;
    declaredSdk.prefix = sdkRoot; declaredSdk.fingerprint = *sdkDigest;
    declaredSdk.targetPlatform = n::native_source_platform_from_compiler_target(first.context.toolchain.compilerTarget);
    declaredSdk.compilerTarget = first.context.toolchain.compilerTarget;
    declaredSdk.cxxStandardLibrary = first.context.toolchain.cxxStandardLibrary;
    declaredSdk.libstdcxxAbi = first.context.toolchain.libstdcxxAbi;
    declaredSdk.components.at("example").kind = "static";
    declaredSdk.components.at("example").library = sdkArchive;
    auto sdkConsumer = requiresUsage;
    sdkConsumer.targets = {requiresUsage.targets.back()};
    sdkConsumer.targets.front().uses.clear(); sdkConsumer.targets.front().sources = {"sdk-main.cpp"};
    write(sdkRoot / "sdk-main.cpp", "#include <iostream>\nint core();int main(){std::cout<<core()<<'\\n';}\n");
    n::NativeBuildLock sdkLock(sdkRoot); assert(sdkLock.valid());
    const auto planSdk = [&] {
      return n::plan_native_project(sdkConsumer, sdkRoot, sdkRoot / "build", request.compiler,
          first.plan.compilerIdentity, request.profile, request.diagnosticMode, request.target,
          sdkRoot, first.context.toolchain.libstdcxxAbi, declaredSdk);
    };
    const auto legacySdkPlan = planSdk();
    if (!legacySdkPlan.valid()) for (const auto &issue : legacySdkPlan.issues) std::cerr << issue << '\n';
    assert(legacySdkPlan.valid());
    Options sdkExecution; sdkExecution.jobs = 1;
    const auto legacySdkBuilt = engine.execute_native_plan(legacySdkPlan, sdkExecution);
    if (!legacySdkBuilt.success()) std::cerr << legacySdkBuilt.diagnostic << '\n';
    assert(legacySdkBuilt.success());
    process::Command sdkProgram; sdkProgram.argv = {(sdkRoot / "build/app").string()};
    const auto sdkRan = process::execute(sdkProgram); assert(sdkRan.success() && sdkRan.output == "41\n");
    const auto legacySdkWarm = planSdk(); assert(legacySdkWarm.valid() && legacySdkWarm.tasks.empty());
  }
  const auto oldTime = fs::last_write_time(root / "include/value.hpp");
  write(root / "include/value.hpp", "inline constexpr int value=42;\n");
  fs::last_write_time(root / "include/value.hpp", oldTime);
  auto changed = engine.build(request);
  succeeded(changed); output(changed, "42\n");
  if (std::count_if(changed.plan.tasks.begin(), changed.plan.tasks.end(),
      [](const auto &task) { return task.kind == BuildTaskKind::Compile; }) != 1)
    for (const auto &task : changed.plan.tasks) std::cerr << "unexpected incremental task: " << task.id << '\n';
  assert(std::count_if(changed.plan.tasks.begin(), changed.plan.tasks.end(),
      [](const auto &task) { return task.kind == BuildTaskKind::Compile; }) == 1);
  write(root / "include/value.hpp", "inline constexpr int value=41;\n");
  fs::last_write_time(root / "include/value.hpp", oldTime);
  auto restored = engine.build(request);
  succeeded(restored); output(restored, "41\n");
  assert(!restored.plan.tasks.empty());
  assert(std::none_of(restored.plan.tasks.begin(), restored.plan.tasks.end(),
      [](const auto &task) { return task.kind == BuildTaskKind::Compile; }));
  auto direct = n::plan_native_project(restored.project, root, restored.context.backendDir,
      request.compiler, restored.plan.compilerIdentity, request.profile, request.diagnosticMode, request.target);
  assert(direct.valid() && direct.tasks.empty());
  direct.configurationInputs.push_back({root / "vix.toml", *sha256_file(root / "vix.toml")});
  write(root / "vix.toml", std::string{manifest} + "\n# changed\n");
  Options execution;
  auto rejected = engine.execute_native_plan(direct, execution);
  assert(!rejected.success() && rejected.diagnostic.find("configuration input changed") != std::string::npos);
  write(root / "vix.toml", manifest);
  // Mutation by an external editor while tasks run must retire this plan.
  write(root / "include/value.hpp", "inline constexpr int value=42;\n");
  auto interruptedPlan = n::plan_native_project(restored.project, root, restored.context.backendDir,
      request.compiler, restored.plan.compilerIdentity, request.profile, request.diagnosticMode, request.target);
  interruptedPlan.configurationInputs = {{root / "vix.toml", *sha256_file(root / "vix.toml")}};
  assert(interruptedPlan.valid() && !interruptedPlan.tasks.empty());
  std::once_flag changedManifest;
  execution.onEvent = [&](const Event &event) {
    if (event.kind == EventKind::TaskStarted)
      std::call_once(changedManifest, [&] { write(root / "vix.toml", std::string{manifest} + "\n# editor change\n"); });
  };
  auto invalidated = engine.execute_native_plan(interruptedPlan, execution);
  assert(!invalidated.success() && invalidated.diagnostic.find("configuration input changed") != std::string::npos);
  output(restored, "41\n");
  write(root / "vix.toml", manifest);
  auto retried = engine.build(request);
  succeeded(retried); output(retried, "42\n");
  write(root / "include/value.hpp", "inline constexpr int value=41;\n");
  succeeded(engine.build(request));
  // Dependency providers use the same engine without installing a Registry client.
  request.resolvedManifestIdentity = *sha256_file(root / "vix.toml");
  for (const auto &target : restored.project.targets)
    request.resolvedTargets.push_back({"", target.name, target.name, root,
        restored.project.cxxStandard, target, target.uses});
  auto supplied = engine.build(request);
  succeeded(supplied); output(supplied, "41\n");
  assert(supplied.plan.tasks.empty());
  request.resolvedManifestIdentity = "incorrect";
  const auto wrongDocument = engine.build(request);
  assert(!wrongDocument.success() && wrongDocument.diagnostic.find("root manifest") != std::string::npos);
  request.resolvedTargets.clear(); request.resolvedManifestIdentity.clear();
  request.profile = "release";
  auto release = engine.build(request);
  succeeded(release); output(release, "41\n");
  assert(release.context.id != first.context.id);
  request.profile = "debug";
  auto returned = engine.build(request);
  succeeded(returned); assert(returned.plan.tasks.empty());
  // Returned callbacks may build again: no build lock or signal owner survives.
  write(root / "extra.cpp", "int extra(){return 1;}\n");
  unsigned callbacks = 0;
  request.onEvent = [&](const Event &) {
    if (++callbacks != 1) return;
    auto nested = request; nested.onEvent = {};
    auto result = engine.build(nested);
    succeeded(result); assert(result.plan.tasks.empty());
  };
  auto callbackBuild = engine.build(request);
  succeeded(callbackBuild); output(callbackBuild, "42\n");
  assert(callbacks != 0);
  request.onEvent = {};
  // Independent callers serialize the complete native transaction.
  NativeBuildResult concurrentFirst, concurrentSecond;
  std::thread a([&] { concurrentFirst = engine.build(request); });
  std::thread b([&] { concurrentSecond = engine.build(request); });
  a.join(); b.join();
  succeeded(concurrentFirst); succeeded(concurrentSecond);
  assert(concurrentFirst.plan.tasks.empty() && concurrentSecond.plan.tasks.empty());
  std::atomic<bool> stop{true}; request.stopRequested = &stop;
  const auto cancelled = engine.build(request);
  assert(cancelled.execution.status == ExecutionStatus::Cancelled && !cancelled.success());
  request.stopRequested = nullptr;
  write(root / "main.cpp", "int main( { invalid syntax }\n");
  auto failedCompile = engine.build(request);
  assert(!failedCompile.success());
  assert(std::any_of(failedCompile.execution.diagnostics.begin(), failedCompile.execution.diagnostics.end(),
      [](const auto &finding) { return finding.severity == vix::diagnostics::Severity::error; }));
  output(concurrentFirst, "42\n");
  write(root / "main.cpp", mainSource);
  auto validAgain = engine.build(request);
  succeeded(validAgain); assert(validAgain.plan.tasks.empty());
  std::string manyWarnings;
  for (unsigned index = 0; index < 100; ++index) manyWarnings += "#warning bounded-warning\n";
  write(root / "main.cpp", manyWarnings + mainSource);
  auto boundedWarnings = engine.build(request);
  succeeded(boundedWarnings);
  assert(boundedWarnings.execution.diagnostics.size() == 64 && !boundedWarnings.execution.diagnosticsComplete);
  write(root / "main.cpp", mainSource);
  auto warningRollback = engine.build(request);
  succeeded(warningRollback); output(warningRollback, "42\n");
  write(root / "vix.toml", "format=1\nunknown=true\n");
  auto parseError = engine.build(request);
  assert(!parseError.success() && parseError.execution.diagnostics.front().domainCode == "unknown_field");
  assert(parseError.execution.diagnostics.front().primary &&
      parseError.execution.diagnostics.front().primary->line == 2);
  std::string invalidProject = "format=1\n[project]\nname=\"\"\n";
  for (unsigned index = 0; index < 100; ++index)
    invalidProject += "[[targets]]\nname=\"\"\nkind=\"executable\"\nsources=[]\n";
  write(root / "vix.toml", invalidProject);
  auto constraints = engine.build(request);
  assert(!constraints.success() && constraints.execution.diagnostics.size() == 64 &&
      !constraints.execution.diagnosticsComplete);
  write(root / "vix.toml", manifest);
  const auto quote = [](const std::string &value) {
    std::string result{"'"};
    for (char character : value) result += character == '\'' ? "'\\''" : std::string(1, character);
    return result + "'";
  };
  const auto marker = root / "probe-ready";
  const auto wrapper = root / "compiler-probe";
  write(wrapper, "#!/bin/sh\nif [ \"$1\" = '-v' ]; then\nprintf ready > " +
      quote(marker.string()) + "\nsleep 60\nexit 1\nfi\nexec " + quote(VIX_ENGINE_TEST_COMPILER) + " \"$@\"\n");
  fs::permissions(wrapper, fs::perms::owner_all);
  request.compiler = wrapper.string();
  stop.store(false); request.stopRequested = &stop;
  NativeBuildResult stoppedProbe;
  std::thread probing([&] { stoppedProbe = engine.build(request); });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!fs::exists(marker) && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  const bool probeStarted = fs::exists(marker);
  stop.store(true); probing.join();
  assert(probeStarted && stoppedProbe.execution.status == ExecutionStatus::Cancelled);
  request.stopRequested = nullptr;
  write(wrapper, "#!/bin/sh\nexec " + quote(VIX_ENGINE_TEST_COMPILER) + " \"$@\"\n");
  // Explicit relative compiler paths belong to the project, not the caller cwd.
  request.compiler = (fs::path{"."} / wrapper.filename()).string();
  auto resumedProbe = engine.build(request);
  succeeded(resumedProbe); output(resumedProbe, "42\n");
  assert(resumedProbe.plan.compiler == fs::absolute(wrapper).lexically_normal().string());
  request.compiler = VIX_ENGINE_TEST_COMPILER;
  request.diagnosticMode = SanitizerMode::AddressUndefined;
  auto sanitized = engine.build(request);
  succeeded(sanitized); output(sanitized, "42\n");
  assert(sanitized.context.id != first.context.id);
  for (const auto &task : sanitized.plan.tasks)
    if (task.kind == BuildTaskKind::Compile || task.kind == BuildTaskKind::Link)
      assert(std::find(task.command.begin(), task.command.end(), "-fsanitize=address,undefined") != task.command.end());
  request.diagnosticMode = SanitizerMode::None;
  request.profile = "invalid";
  const auto invalid = engine.build(request);
  assert(!invalid.success() && invalid.diagnostic.find("profile") != std::string::npos);
}
