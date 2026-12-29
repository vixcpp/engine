#include "../src/NativeLtoTools.hpp"
#include <vix/engine/Engine.hpp>
#include <vix/engine/ExecutableLookup.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/Process.hpp>
#include <vix/env/Env.hpp>
#include <algorithm>
#include <atomic>
#include <future>
#include <thread>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <source_location>
#include <optional>
#include <stdexcept>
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
        const auto next = fs::temp_directory_path() / ("vix-ipo-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(next)) { path = next; return; }
      }
      throw std::runtime_error("cannot create isolated IPO fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  struct Environment
  {
    std::string key;
    std::optional<std::string> previous;
    Environment(std::string name, std::string_view value) : key(std::move(name))
    {
      const auto observed = vix::env::get(key);
      if (observed) previous = observed.value();
      require(vix::env::set(key, value).ok(), "cannot configure IPO fixture environment");
    }
    ~Environment()
    { if (previous) (void)vix::env::set(key, *previous); else (void)vix::env::unset(key); }
    Environment(const Environment &) = delete;
    Environment &operator=(const Environment &) = delete;
  };
  void write(const fs::path &path, std::string_view value)
  { fs::create_directories(path.parent_path()); std::ofstream out(path, std::ios::binary); out << value; require(out.good(), "fixture write failed"); }
  void check(const NativeBuildResult &result, const std::source_location location = std::source_location::current())
  {
    if (!result.success())
    { std::cerr << location.file_name() << ':' << location.line() << ": " << result.diagnostic << '\n'; for (const auto &task : result.execution.taskResults) std::cerr << task.output; }
    require(result.success(), "native interprocedural optimization build failed");
  }
  bool flag(const BuildTask &task, std::string_view value)
  { return std::find(task.command.begin(), task.command.end(), value) != task.command.end(); }
  bool compilation(const NativeBuildResult &result)
  { return std::any_of(result.plan.tasks.begin(), result.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }); }
  bool observed_lto_driver(const NativeBuildResult &result)
  {
    return std::any_of(result.plan.toolchainInputs.begin(), result.plan.toolchainInputs.end(), [&](const auto &input) {
      return input.path == result.context.toolchain.compilerPath;
    });
  }
  fs::path artifact(const NativeBuildResult &result, std::string_view name)
  {
    for (const auto &item : result.plan.artifacts) if (item.target == name) return item.path;
    require(false, "expected IPO consumer artifact was not produced"); return {};
  }
  void run(const fs::path &file, int expected)
  {
    process::Command command; command.argv = {file.string()}; const auto executed = process::execute(command);
    require(executed.started && executed.exitCode == expected, "IPO consumer does not match its current sources");
  }
  const std::string manifest = R"(format=2
[project]
name="ipo-targets"
[[targets]]
name="core"
kind="static"
interprocedural-optimization=true
sources=["core.cpp"]
[[targets]]
name="outer"
kind="static"
sources=["outer.cpp"]
uses={private=["core"]}
[[targets]]
name="wire"
kind="interface"
uses={interface=["outer"]}
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["wire"]}
[[targets]]
name="shared"
kind="shared"
interprocedural-optimization=true
sources=["shared.cpp"]
uses={private=["core"]}
[[targets]]
name="shared-consumer"
kind="executable"
sources=["shared-main.cpp"]
uses={private=["shared"]}
[[targets]]
name="plain"
kind="executable"
sources=["plain.cpp"]
)";
  void profile_scoped_builds(const fs::path &root)
  {
    write(root / "value.cpp", "int value(){return 41;}\n");
    write(root / "main.cpp", "int value();int main(){return value();}\n");
    const std::string source = R"(format=2
[project]
name="profile-optimization"
[[targets]]
name="core"
kind="static"
sources=["value.cpp"]
interprocedural-optimization={debug=false,release=true}
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["core"]}
)";
    write(root / "vix.toml", source);
    NativeBuildRequest request; request.projectRoot = root; request.target = "app";
    request.compiler = VIX_ENGINE_TEST_COMPILER;
    Engine engine;
    request.profile = "debug";
    const auto debug = engine.build(request); check(debug); run(artifact(debug, "app"), 41);
    bool checkedDebug = false;
    for (const auto &task : debug.plan.tasks)
    {
      require(!flag(task, "-flto"), "release-only optimization leaked into Debug");
      if (task.kind == BuildTaskKind::Compile && flag(task, "-fno-lto")) checkedDebug = true;
    }
    require(checkedDebug, "explicit Debug false was lost before compilation");
    const auto warmDebug = engine.build(request); check(warmDebug);
    require(warmDebug.execution.tasksRun == 0, "unchanged profile-scoped Debug repeated work");
    request.profile = "release";
    const auto release = engine.build(request); check(release); run(artifact(release, "app"), 41);
    bool compiledLto = false, linkedLto = false;
    for (const auto &task : release.plan.tasks)
    {
      if (task.kind == BuildTaskKind::Compile && flag(task, "-flto")) compiledLto = true;
      if (task.kind == BuildTaskKind::Link && flag(task, "-flto")) linkedLto = true;
    }
    require(compiledLto && linkedLto, "Release profile did not propagate its static LTO link requirement");
    require(debug.context.id != release.context.id, "profile-scoped optimization merged Debug and Release contexts");
    const auto warmRelease = engine.build(request); check(warmRelease);
    require(warmRelease.execution.tasksRun == 0, "unchanged profile-scoped Release repeated work");
    request.profile = "debug";
    const auto debugAgain = engine.build(request); check(debugAgain); run(artifact(debugAgain, "app"), 41);
    require(debugAgain.execution.tasksRun == 0, "return to an unchanged compatible Debug profile repeated work");
    write(root / "vix.toml", source + "interprocedural-optimization={release=false}\n");
    request.profile = "release";
    const auto incompatible = engine.build(request);
    require(!incompatible.success() && incompatible.execution.tasksRun == 0 &&
        incompatible.diagnostic.find("interprocedural") != std::string::npos,
        "a Release-only consumer opt-out ignored its static dependency's LTO requirement");
    run(artifact(release, "app"), 41);
  }
  void configure(const fs::path &root)
  {
    write(root / "vix.toml", manifest);
    write(root / "core.cpp", "int core_value(){return 41;}\n");
    write(root / "outer.cpp", "int core_value();int outer_value(){return core_value();}\n");
    write(root / "main.cpp", "int outer_value();int main(){return outer_value();}\n");
    write(root / "shared.cpp", "int core_value();int shared_value(){return core_value();}\n");
    write(root / "shared-main.cpp", "int shared_value();int main(){return shared_value();}\n");
    write(root / "plain.cpp", "int main(){return 0;}\n");
  }
  void scoped_builds(const fs::path &root)
  {
    configure(root);
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER;
    request.profile = "release"; request.jobs = 2;
    Engine engine;
    const auto first = engine.build(request); check(first);
    run(artifact(first, "app"), 41); run(artifact(first, "shared-consumer"), 41); run(artifact(first, "plain"), 0);
    for (const auto &task : first.plan.tasks)
    {
      const bool expected = task.id == "compile:core:0" || task.id == "compile:shared:0" || task.id == "link:app" || task.id == "link:shared";
      require(flag(task, "-flto") == expected, "IPO compilation/linkage requirements leaked or were lost");
      if (task.kind == BuildTaskKind::Archive) require(!flag(task, "-flto"), "compiler-only IPO option reached an archiver");
    }
    require(std::any_of(first.plan.toolchainInputs.begin(), first.plan.toolchainInputs.end(), [](const auto &input) {
      return input.resolvedPathAtLoad.has_value();
    }), "IPO backend inputs were not bound to their observed files");
    const auto warm = engine.build(request); check(warm); require(warm.plan.tasks.empty(), "unchanged IPO build started work");
    auto disabled = manifest;
    disabled.replace(disabled.find("interprocedural-optimization=true"), std::string{"interprocedural-optimization=true"}.size(), "interprocedural-optimization=false");
    write(root / "vix.toml", disabled);
    const auto normal = engine.build(request); check(normal); run(artifact(normal, "app"), 41);
    require(std::count_if(normal.plan.tasks.begin(), normal.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }) == 1,
        "IPO change recompiled unrelated translation units");
    for (const auto &task : normal.plan.tasks)
      if (task.id == "compile:core:0") require(flag(task, "-fno-lto") && !flag(task, "-flto"), "explicit IPO disable was ignored");
    write(root / "vix.toml", manifest);
    const auto restored = engine.build(request); check(restored); run(artifact(restored, "app"), 41);
    require(!compilation(restored), "return to a cached IPO configuration recompiled objects");
    auto contradiction = manifest;
    contradiction.insert(contradiction.find("sources=[\"main.cpp\"]"), "interprocedural-optimization=false\n");
    write(root / "vix.toml", contradiction);
    const auto rejected = engine.build(request);
    require(!rejected.success() && rejected.execution.tasksRun == 0 && rejected.diagnostic.find("explicit disable") != std::string::npos,
        "explicit consumer IPO disable silently consumed LTO inputs");
    run(artifact(restored, "app"), 41);
    write(root / "vix.toml", manifest);
    {
      Environment disabledLink("LDFLAGS", "-fno-lto");
      const auto invalid = engine.build(request);
      require(!invalid.success() && invalid.execution.tasksRun == 0 && invalid.diagnostic.find("explicit disable") != std::string::npos,
          "a raw link override bypassed required IPO linkage");
    }
    const auto recovered = engine.build(request); check(recovered); require(recovered.plan.tasks.empty(), "recovery invalidated compatible IPO artifacts");
    request.profile = "debug";
    const auto debug = engine.build(request); check(debug); run(artifact(debug, "app"), 41);
    for (const auto &task : debug.plan.tasks)
      if (task.kind == BuildTaskKind::Compile) require(!flag(task, "-O3"), "IPO forced Release optimization on a Debug build");
  }
  void failed_link_recovery(const fs::path &root, const std::string &self)
  {
    configure(root);
    NativeBuildRequest request; request.projectRoot = root; request.compiler = self; request.profile = "release"; request.jobs = 2;
    Engine engine;
    const auto first = engine.build(request); check(first); run(artifact(first, "app"), 41);
    const auto time = fs::last_write_time(root / "core.cpp");
    write(root / "core.cpp", "int core_value(){return 42;}\n"); fs::last_write_time(root / "core.cpp", time);
    const auto second = engine.build(request); check(second); run(artifact(second, "app"), 42);
    const auto before = sha256_file(artifact(second, "app"));
    write(root / "core.cpp", "int core_value(){return 41;}\n"); fs::last_write_time(root / "core.cpp", time);
    {
      Environment failLink("VIX_LTO_FAIL_LINK", "1");
      const auto failed = engine.build(request);
      require(!failed.success() && !compilation(failed) && sha256_file(artifact(second, "app")) == before &&
          std::any_of(failed.execution.taskResults.begin(), failed.execution.taskResults.end(), [](const auto &task) { return task.started && task.exitCode == 17; }),
          "IPO cache-restore failure did not preserve the prior linked artifact");
      run(artifact(second, "app"), 42);
    }
    const auto retried = engine.build(request); check(retried); run(artifact(retried, "app"), 41);
    require(!compilation(retried) && std::any_of(retried.plan.tasks.begin(), retried.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Link; }),
        "a new operation reused an old binary after a failed IPO linkage");
    const auto warm = engine.build(request); check(warm); require(warm.plan.tasks.empty(), "recovered IPO build is not current");
  }
  void c_and_raw_link_policies(const fs::path &root)
  {
    const std::string declaration = R"(format=2
[project]
name="c-ipo"
[[targets]]
name="core"
kind="static"
c-standard="c11"
interprocedural-optimization=true
sources=["value.c"]
[[targets]]
name="app"
kind="executable"
c-standard="c11"
sources=["main.c"]
uses={private=["core"]}
)";
    write(root / "vix.toml", declaration);
    write(root / "value.c", "#if defined(__cplusplus) || __STDC_VERSION__!=201112L\n#error wrong_c_mode\n#endif\nint value(void){return 41;}\n");
    write(root / "main.c", "int value(void);int main(void){return value();}\n");
    NativeBuildRequest request; request.projectRoot = root; request.compiler = "missing-unused-cxx-compiler";
    request.cCompiler = VIX_ENGINE_TEST_C_COMPILER; request.profile = "release";
    Engine engine;
    const auto built = engine.build(request); check(built); run(artifact(built, "app"), 41);
    require(built.plan.minimumCxxStandards.empty() && built.plan.minimumCStandards.at("core") == n::CStandard::c11,
        "C IPO required a C++ toolchain or changed the language standard");
    const auto warm = engine.build(request); check(warm); require(warm.plan.tasks.empty(), "unchanged C IPO build did work");
    auto ordinary = declaration;
    ordinary.erase(ordinary.find("interprocedural-optimization=true\n"), std::string{"interprocedural-optimization=true\n"}.size());
    write(root / "vix.toml", ordinary);
    const auto normal = engine.build(request); check(normal); run(artifact(normal, "app"), 41);
    require(!observed_lto_driver(normal), "ordinary builds acquired LTO-only driver configuration inputs");
    {
      Environment flags("LDFLAGS", "-flto -fno-use-linker-plugin");
      const auto raw = engine.build(request); check(raw); run(artifact(raw, "app"), 41);
      require(observed_lto_driver(raw), "explicit raw LTO linkage bypassed backend identification");
    }
  }
  void sdk_link_options(const fs::path &root)
  {
    const std::string declaration = "format=2\n[project]\nname=\"sdk-ipo\"\n[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\nsdk={private=[\"Foreign\"]}\n";
    write(root / "main.cpp", "int main(){return 41;}\n");
    n::NativeSdkUsage usage; usage.prefix = root; usage.fingerprint = "fixture-sdk-ipo";
    n::NativeSdkComponent component; component.name = "Foreign"; component.kind = "interface";
    component.linkOptions = {"-flto"}; usage.components.emplace(component.name, component);
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release";
    request.usage = usage;
    write(root / "vix.toml", declaration + "interprocedural-optimization=false\n");
    const auto disabled = Engine{}.build(request);
    require(!disabled.success() && disabled.execution.taskResults.empty() && disabled.diagnostic.find("explicit disable") != std::string::npos,
        "SDK link flags silently overrode an explicit consumer IPO disable");
    write(root / "vix.toml", declaration + "interprocedural-optimization=true\n");
    request.usage->components.at("Foreign").linkOptions = {"-fno-lto"};
    const auto contradicted = Engine{}.build(request);
    require(!contradicted.success() && contradicted.execution.taskResults.empty() && contradicted.diagnostic.find("explicit disable") != std::string::npos,
        "SDK link flags bypassed a required IPO link capability");
    write(root / "vix.toml", declaration);
    request.usage->components.at("Foreign").linkOptions = {"-flto"};
    const auto accepted = Engine{}.build(request); check(accepted); run(artifact(accepted, "app"), 41);
    require(observed_lto_driver(accepted), "SDK-selected LTO linkage bypassed actual tool verification");
    const auto warm = Engine{}.build(request); check(warm); require(warm.plan.tasks.empty(), "unchanged SDK IPO build started work");
    {
      Environment overridden("LDFLAGS", "-fno-lto");
      const auto finalOverride = Engine{}.build(request); check(finalOverride); run(artifact(finalOverride, "app"), 41);
      require(!observed_lto_driver(finalOverride), "a superseded SDK raw LTO flag overrode the final caller options");
      const auto link = std::find_if(finalOverride.plan.tasks.begin(), finalOverride.plan.tasks.end(), [](const auto &task) { return task.id == "link:app"; });
      require(link != finalOverride.plan.tasks.end(), "effective SDK link option override did not produce its required link task");
      std::vector<std::string> effective;
      for (const auto &argument : link->command)
        if (argument == "-flto" || argument.starts_with("-flto=") || argument == "-fno-lto") effective.push_back(argument);
      require(!effective.empty() && effective.back() == "-fno-lto", "caller LTO disable lost its significant argument order");
    }
    const auto selectedLinker = resolve_executable_on_path("ld");
    require(selectedLinker.has_value(), "fixture cannot resolve the actual GNU linker");
    std::string quoted = "'";
    for (const auto byte : selectedLinker->string()) quoted += byte == '\'' ? "'\\''" : std::string(1, byte);
    quoted += "'";
    for (const auto *name : {"Foreign", "Other"})
    {
      const auto directory = root / "tool selections" / name;
      write(directory / "ld", "#!/bin/sh\nexec " + quoted + " \"$@\"\n");
      fs::permissions(directory / "ld", fs::perms::owner_all, fs::perm_options::replace);
      auto tool = component; tool.name = name;
      tool.linkOptions = {"-B", directory.string(), "-flto"};
      request.usage->components.insert_or_assign(tool.name, std::move(tool));
    }
    write(root / "vix.toml", declaration + "[[targets]]\nname=\"second\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\nsdk={private=[\"Other\"]}\n");
    const auto separateTools = Engine{}.build(request); check(separateTools);
    run(artifact(separateTools, "app"), 41); run(artifact(separateTools, "second"), 41);
    for (const auto *name : {"Foreign", "Other"})
    {
      const auto linker = root / "tool selections" / name / "ld";
      require(std::any_of(separateTools.plan.toolchainInputs.begin(), separateTools.plan.toolchainInputs.end(), [&](const auto &input) {
        return input.path == linker && input.resolvedPathAtLoad == fs::canonical(linker);
      }), "different SDK tool-search contexts shared an incompatible LTO observation");
    }
  }

  void link_environment_snapshot(const fs::path &root)
  {
    configure(root);
    const auto document = n::parse_native_manifest_text(manifest);
    require(document.valid(), "IPO environment fixture is invalid");
    const auto compiler = n::native_toolchain_identity(root, VIX_ENGINE_TEST_COMPILER);
    struct State { bool changed{false}; bool failed{false}; } state;
    Environment original("LDFLAGS", "-flto");
    process::ObservationOptions observation;
    observation.stopContext = &state;
    observation.pollStop = [](void *context) noexcept {
      auto &current = *static_cast<State *>(context);
      if (!current.changed)
      {
        current.changed = true;
        try { current.failed = !vix::env::set("LDFLAGS", "-Wl,-T,untracked-script").ok(); }
        catch (...) { current.failed = true; }
      }
      return current.failed;
    };
    const auto plan = n::plan_native_project(*document.value, root, root / "build", compiler.compilerPath,
        "snapshot-fixture", "release", SanitizerMode::None, "app", {}, {}, {}, &observation);
    require(state.changed && !state.failed && plan.valid(), "environment snapshot fixture did not reach owned tool observation");
    const auto linker = std::find_if(plan.tasks.begin(), plan.tasks.end(), [](const auto &task) { return task.id == "link:app"; });
    require(linker != plan.tasks.end() && flag(*linker, "-flto") && !flag(*linker, "-Wl,-T,untracked-script"),
        "link planning reread an environment value after validating a different snapshot");
    require(vix::env::set("LDFLAGS", "-flto").ok(), "cannot restore fixture link flags");
    const auto executed = Engine{}.execute_native_plan(plan, {});
    require(executed.success(), "captured link options did not produce a valid native artifact");
    for (const auto &item : plan.artifacts) if (item.target == "app") run(item.path, 41);
  }

  void tool_observation_limits(const fs::path &root, const std::string &self)
  {
    fs::create_directories(root);
    const auto marker = root / "query-output-path";
    Environment record("VIX_LTO_QUERY_RECORD", marker.string());
    const auto rejected = [&](std::string_view mode, std::string_view issue) {
      fs::remove(marker);
      Environment selected("VIX_LTO_QUERY_MODE", mode);
      const auto observed = n::detail::observe_native_lto_tools(self, n::NativeLanguage::cxx, root, {}, false, nullptr);
      require(!observed.valid() && observed.issue.find(issue) != std::string::npos,
          "incomplete compiler evidence was accepted as an LTO identity");
      std::ifstream input(marker); std::string output; std::getline(input, output);
      require(!output.empty() && !fs::exists(output) && !fs::exists(fs::path{output}.parent_path()) &&
          !fs::exists(root / "a.out") && !fs::exists(root / "a.o"),
          "a compiler query contaminated the project or leaked its operation output");
    };
    rejected("malformed", "incomplete quoting");
    rejected("large", "completely observe");
    rejected("execute", "does not identify");
    fs::remove(marker);
    Environment selected("VIX_LTO_QUERY_MODE", "hang");
    std::atomic<bool> stopped{false};
    process::ObservationOptions observation;
    observation.stopContext = &stopped;
    observation.pollStop = [](void *state) noexcept { return static_cast<std::atomic<bool> *>(state)->load(); };
    const auto start = std::chrono::steady_clock::now();
    auto pending = std::async(std::launch::async, [&] {
      return n::detail::observe_native_lto_tools(self, n::NativeLanguage::cxx, root, {}, false, &observation);
    });
    while (!fs::exists(marker) && std::chrono::steady_clock::now() - start < std::chrono::seconds{3})
    {
      if (pending.wait_for(std::chrono::milliseconds{0}) == std::future_status::ready) break;
      std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    const bool reached = fs::exists(marker);
    stopped.store(true);
    const auto interrupted = pending.get();
    require(reached && !interrupted.valid(), "owned LTO observation did not stop after cancellation");
    std::ifstream input(marker); std::string output; std::getline(input, output);
    require(!output.empty() && !fs::exists(fs::path{output}.parent_path()), "interrupted tool observation leaked temporary output");
  }

  void file_locator_contract(const fs::path &root)
  {
    write(root / "first", "identical bytes\n"); write(root / "second", "identical bytes\n");
    fs::create_symlink(root / "first", root / "selected");
    n::NativeBuildPlan plan; plan.projectRoot = root; plan.buildRoot = root / "build";
    n::NativeConfigurationInput input{root / "selected", sha256_hex("identical bytes\n")};
    input.resolvedPathAtLoad = fs::canonical(root / "selected"); plan.configurationInputs.push_back(input);
    require(Engine{}.execute_native_plan(plan, {}).success(), "stable tool file locator was rejected");
    fs::remove(root / "selected"); fs::create_symlink(root / "second", root / "selected");
    const auto changed = Engine{}.execute_native_plan(plan, {});
    require(!changed.success() && changed.execution.tasksRun == 0 && changed.diagnostic.find("input location changed") != std::string::npos,
        "equal bytes hid replacement of a bound tool locator");
    fs::remove(root / "selected"); fs::create_symlink(root / "first", root / "selected");
    plan.configurationInputs.clear(); plan.toolchainInputs.push_back(input);
    require(Engine{}.execute_native_plan(plan, {}).success(), "stable execution input was rejected at publication");
    fs::remove(root / "selected"); fs::create_symlink(root / "second", root / "selected");
    const auto executionInput = Engine{}.execute_native_plan(plan, {});
    require(!executionInput.success() && executionInput.diagnostic.find("input location changed") != std::string::npos,
        "publication ignored the observed execution-tool locator");
  }
}
int main(int argc, char **argv)
{
  if (argc > 1)
  {
    const std::vector<std::string> arguments(argv + 1, argv + argc);
    if (vix::env::get_or("VIX_LTO_FAIL_LINK") == "1" &&
        std::find(arguments.begin(), arguments.end(), "-o") != arguments.end() &&
        std::find(arguments.begin(), arguments.end(), "-c") == arguments.end() &&
        std::find(arguments.begin(), arguments.end(), "-###") == arguments.end())
    { std::cerr << "injected IPO linkage failure\n"; return 17; }
    auto delegated = arguments;
    const auto trace = std::find(delegated.begin(), delegated.end(), "-###");
    const auto mode = vix::env::get_or("VIX_LTO_QUERY_MODE");
    if (trace != delegated.end() && !mode.empty())
    {
      const auto output = std::find(delegated.begin(), delegated.end(), "-o");
      if (output == delegated.end() || std::next(output) == delegated.end()) return 18;
      const fs::path marker{vix::env::get_or("VIX_LTO_QUERY_RECORD")};
      const auto pendingMarker = fs::path{marker.string() + ".pending"};
      write(pendingMarker, *std::next(output));
      fs::rename(pendingMarker, marker);
      if (mode == "malformed") { std::cerr << " \"unfinished compiler job\n"; return 0; }
      if (mode == "large") { std::cerr << std::string(2 * 1024 * 1024, 'x'); return 0; }
      if (mode == "hang") { std::this_thread::sleep_for(std::chrono::seconds{30}); return 0; }
      if (mode == "execute") delegated.erase(trace);
    }
    process::Command command; command.argv = {VIX_ENGINE_TEST_COMPILER};
    // Preserve the driver's evidence channels. Predefines belong to stdout;
    // verbose include-search/tool evidence must remain on stderr.
    command.mergeStdErr = false;
    command.argv.insert(command.argv.end(), delegated.begin(), delegated.end());
    process::ObservationOptions options; options.retainedBytes = 16 * 1024 * 1024;
    const auto result = process::observe(command, options);
    std::cout << result.stdoutEvidence; std::cerr << result.stderrEvidence;
    const bool complete = result.started && result.evidenceComplete && result.captureComplete && result.inputComplete &&
        !result.interrupted && !result.timedOut && result.errorMessage.empty();
    return complete ? result.exitCode : 127;
  }
  Environment compilerFlags("CXXFLAGS", ""), cFlags("CFLAGS", ""), preprocessorFlags("CPPFLAGS", ""),
      linkerFlags("LDFLAGS", ""), archiver("AR", VIX_ENGINE_TEST_ARCHIVER), failLink("VIX_LTO_FAIL_LINK", "0");
  Root root;
  profile_scoped_builds(root.path / "profiles");
  sdk_link_options(root.path / "sdk");
  scoped_builds(root.path / "scoped");
  failed_link_recovery(root.path / "retry", fs::absolute(argv[0]).string());
  c_and_raw_link_policies(root.path / "c");
  link_environment_snapshot(root.path / "environment");
  file_locator_contract(root.path / "locator");
  tool_observation_limits(root.path / "observation", fs::absolute(argv[0]).string());
}
