#include <vix/engine/Engine.hpp>
#include <vix/engine/ToolIdentity.hpp>
#include <vix/engine/CompileCommands.hpp>
#include <vix/env/Env.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <sstream>
#include <thread>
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
      for (unsigned index = 0; index < 100; ++index)
      {
        const auto candidate = fs::temp_directory_path() / ("vix tool file identity " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(index));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot create isolated tool identity fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  struct Environment
  {
    std::string name; std::optional<std::string> old;
    Environment(std::string key, std::string value) : name(std::move(key))
    { if (const auto previous = vix::env::get(name)) old = previous.value(); require(vix::env::set(name, value).ok(), "cannot configure tool identity environment"); }
    ~Environment() { if (old) (void)vix::env::set(name, *old); else (void)vix::env::unset(name); }
  };
  void write(const fs::path &path, const std::string &bytes)
  { std::ofstream output(path, std::ios::binary); output << bytes; require(output.good(), "tool identity fixture write failed"); }
  char marker(const fs::path &tool)
  { std::ifstream input(tool, std::ios::binary); input.seekg(-1, std::ios::end); char value{}; input.get(value); return value; }
  void change(const fs::path &tool, char value, fs::file_time_type time)
  { std::fstream output(tool, std::ios::binary | std::ios::in | std::ios::out); output.seekp(-1, std::ios::end); output.put(value); output.close(); require(output.good(), "tool mutation failed"); fs::last_write_time(tool, time); }
  void copy_tool(const fs::path &self, const fs::path &tool)
  { fs::copy_file(self, tool); std::ofstream tail(tool, std::ios::binary | std::ios::app); tail.put('A'); }
  void primitive(const fs::path &self)
  {
    Root root; const auto tool = root.path / "selected tool"; copy_tool(self, tool);
    const auto time = fs::last_write_time(tool); const auto size = fs::file_size(tool);
    const auto before = executable_file_identity(tool.string());
    change(tool, 'B', time);
    require(fs::file_size(tool) == size, "tool fixture changed its size");
    require(executable_file_identity(tool.string()) != before, "same-size restored-time tool mutation did not change its identity");
    change(tool, 'A', time);
    require(executable_file_identity(tool.string()) == before, "return to identical tool bytes did not restore identity");
    InputFingerprintSession inputs;
    std::map<fs::path, std::string> observations;
    require(executable_file_identity(tool.string(), {}, nullptr, &inputs, &observations) == before,
        "scoped observations changed a stable tool identity");
    require(!observations.empty(), "tool byte identity omitted its publication witnesses");
    change(tool, 'B', time);
    require(executable_file_identity(tool.string(), {}, nullptr, &inputs, &observations) != before,
        "a planning session reused an obsolete tool observation");
    const auto alias = root.path / "tool alias"; fs::create_symlink(tool.filename(), alias);
    const auto aliasBefore = executable_file_identity(alias.string());
    const auto alternate = root.path / "other tool"; copy_tool(self, alternate);
    fs::remove(alias); fs::create_symlink(alternate.filename(), alias);
    require(executable_file_identity(alias.string()) != aliasBefore, "tool symlink replacement retained the old identity");
  }
  void queries(const fs::path &self)
  {
    Root root; const auto tool = root.path / "query result"; copy_tool(self, tool);
    Environment queryTool("VIX_TOOL_IDENTITY_QUERY_TOOL", "./" + tool.filename().string());
    {
      Environment mode("VIX_TOOL_IDENTITY_QUERY_MODE", "input");
      process::ObservationOptions options; options.standardInput = "caller input must not enter a tool query";
      std::atomic<unsigned> leaked{0};
      options.inheritOutput = true;
      options.sink = {&leaked, [](void *context, process::OutputStream, std::string_view) noexcept {
        static_cast<std::atomic<unsigned> *>(context)->fetch_add(1); return true;
      }};
      require(linker_file_identity(self.string(), "", {}, &options, root.path) == executable_file_identity(tool.string()),
          "linker query did not own empty input or preserve its working directory");
      require(leaked.load() == 0, "linker metadata leaked into the caller's terminal sink");
    }
    {
      Environment mode("VIX_TOOL_IDENTITY_QUERY_MODE", "timeout");
      process::ObservationOptions options; options.timeout = std::chrono::milliseconds{50};
      require(linker_file_identity(self.string(), "", {}, &options, root.path).starts_with("unresolved-compiler-linker:"),
          "a timed-out linker query supplied accepted tool facts");
    }
    {
      Environment mode("VIX_TOOL_IDENTITY_QUERY_MODE", "oversize");
      process::ObservationOptions options; options.retainedBytes = 64;
      require(linker_file_identity(self.string(), "", {}, &options, root.path).starts_with("unresolved-compiler-linker:"),
          "a truncated linker query supplied accepted tool facts");
    }
  }
#if defined(VIX_ENGINE_TEST_FOREIGN_CLANG)
  void foreign_linker_queries(const fs::path &self)
  {
    Root root;
    const auto previousPath = vix::env::get("PATH");
    Environment searchPath("PATH", root.path.string() + ":" + (previousPath ? previousPath.value() : std::string{}));
    for (const auto *name : {"ld", "ld.lld", "ld64.lld", "lld-link", "link.exe", "wasm-ld"})
      fs::create_symlink(self, root.path / name);
    for (const auto *triple : {"x86_64-unknown-linux-gnu", "arm64-apple-darwin", "x86_64-pc-windows-msvc", "wasm32-unknown-wasi", "aarch64-unknown-linux-android24"})
    {
      const auto compiler = root.path / (std::string{triple} + "-clang++");
      fs::create_symlink(VIX_ENGINE_TEST_FOREIGN_CLANG, compiler);
      for (const auto *selection : {"", "lld"})
      {
        process::Command command; command.argv = {compiler.string(), "-###", "-nostdlib"};
        if (*selection) command.argv.push_back("-fuse-ld=" + std::string{selection});
        const auto output = root.path / "owned probe.exe";
        command.argv.insert(command.argv.end(), {"-x", "c++", "-", "-o", output.string()});
        command.workingDirectory = root.path;
        command.environment = {{"LC_ALL", "C"}};
        process::ObservationOptions options; options.standardInput = std::string_view{};
        options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
        options.timeout = std::chrono::seconds{5}; options.retainedBytes = 1024 * 1024;
        const auto observed = process::observe(command, options);
        require(observed.started && observed.exitCode == 0 && observed.evidenceComplete && observed.captureComplete,
            "real Clang linker-selection evidence was unavailable");
        std::istringstream lines(observed.stdoutEvidence + observed.stderrEvidence);
        std::string line, selected;
        while (std::getline(lines, line))
        {
          if (line.empty() || (line.front() != ' ' && line.front() != '\t')) continue;
          const auto arguments = parse_compile_command_arguments(line);
          if (!arguments || arguments->empty() || std::find(arguments->begin(), arguments->end(), "-cc1") != arguments->end()) continue;
          if (std::find(arguments->begin(), arguments->end(), output.string()) != arguments->end() ||
              std::find(arguments->begin(), arguments->end(), "-out:" + output.string()) != arguments->end())
            selected = arguments->front();
        }
        require(!selected.empty(), "real driver did not report a link command with the owned output");
        if (!resolve_executable_on_path(selected, root.path))
        {
          const fs::path name{selected};
          require(!name.empty() && !name.has_parent_path() && name != "." && name != "..",
              "driver selected an unavailable absolute tool; the fixture cannot substitute it");
          fs::create_symlink(self, root.path / name);
          // Some distributions select a versioned wasm-ld. Make that explicit
          // fixture available and reobserve its selection through the real driver.
        }
        const auto expected = executable_file_identity(selected, root.path);
        require(!expected.starts_with("unresolved:") && !expected.starts_with("unreadable:") &&
            !expected.starts_with("unstable-or-unreadable-tool:"), "foreign linker fixture has no verified tool bytes");
        const auto identity = linker_file_identity(compiler.string(), selection, {}, &options, root.path, nullptr, nullptr, nullptr, false, triple);
        if (identity != expected) std::cerr << triple << " selection=" << selection << " actual=" << identity << " expected=" << expected << '\n';
        require(identity == expected, "tool identity did not bind the program actually selected by the foreign driver");
        require(!fs::exists(output), "linker metadata executed a build or contaminated the source fixture");
      }
    }
    require(linker_executable_name("lld", "arm64-apple-darwin") == "ld64.lld" &&
        linker_executable_name("lld", "x86_64-pc-windows-msvc") == "lld-link" &&
        linker_executable_name("", "wasm32-unknown-wasi") == "wasm-ld" &&
        linker_executable_name("lld", "unknown").empty(), "nominal linker naming lost its explicit target contract");
  }
#endif
#if defined(VIX_ENGINE_TEST_ID_CXX) && defined(VIX_ENGINE_TEST_ID_LD)
  void integration(const fs::path &self)
  {
    Root project, tools; copy_tool(self, tools.path / "ld");
    Environment search("COMPILER_PATH", tools.path.string()), cp("CPATH", ""), ci("C_INCLUDE_PATH", ""), cxx("CPLUS_INCLUDE_PATH", ""),
        cFlags("CFLAGS", ""), cxxFlags("CXXFLAGS", ""), ppFlags("CPPFLAGS", ""), ldFlags("LDFLAGS", ""), sdk("VIX_SELECTED_SDK_PREFIX", "");
    write(project.path / "main.cpp", "int main(){return 41;}\n");
    write(project.path / "vix.toml", "format=2\n[project]\nname='tool-identity'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\n");
    NativeBuildRequest request; request.jobs = 1; request.projectRoot = project.path; request.compiler = VIX_ENGINE_TEST_ID_CXX;
    request.target = "app"; request.profile = "release"; request.controls.emit = native::parse_native_artifact_selection("artifact").kinds;
    Engine engine;
    const auto build = [&](int expected = 41) {
      const auto result = engine.build(request);
      if (!result.success()) std::cerr << result.diagnostic << '\n';
      require(result.success() && result.emittedArtifacts.size() == 1, "tool identity native integration build failed");
      process::Command run; run.argv = {result.emittedArtifacts.front().path.string()}; const auto executed = process::execute(run);
      require(executed.started && executed.exitCode == expected, "linker identity transition changed the source program behavior");
      return result;
    };
    const auto first = build();
    require(build().execution.tasksRun == 0, "unchanged linker repeated work");
    const auto time = fs::last_write_time(tools.path / "ld");
    change(tools.path / "ld", 'B', time);
    const auto second = build();
    require(second.emittedArtifacts.front().contentIdentity != first.emittedArtifacts.front().contentIdentity,
        "native artifact retained an obsolete linker build ID after a same-size restored-time tool change");
    require(build().execution.tasksRun == 0, "changed linker context did not become current");
    change(tools.path / "ld", 'A', time);
    const auto restored = build();
    require(restored.emittedArtifacts.front().contentIdentity == first.emittedArtifacts.front().contentIdentity && restored.execution.tasksRun == 0,
        "restored linker did not reuse its correctly published native artifact");
    // Replacement after the real linker exits must not certify the candidate.
    const auto trigger = tools.path / "replace once";
    write(trigger, "replace");
    write(project.path / "main.cpp", "int main(){return 42;}\n");
    {
      Environment replacement("VIX_TEST_LINKER_REPLACE_ONCE", trigger.string());
      const auto failed = engine.build(request);
      require(!failed.success() && failed.diagnostic.find("changed after observation") != std::string::npos,
          "linker replacement during execution was not rejected before publication");
    }
    process::Command old; old.argv = {restored.emittedArtifacts.front().path.string()};
    require(process::execute(old).exitCode == 41, "failed tool observation replaced the old published executable");
    (void)build(42);
    require(build(42).execution.tasksRun == 0, "retry after tool replacement was not reusable");
  }
#endif
#if defined(VIX_ENGINE_TEST_ID_CXX) && defined(VIX_ENGINE_TEST_ID_LD)
  void selection_integration(const fs::path &self)
  {
    Root project, first, second; copy_tool(self, second.path / "ld");
    Environment search("COMPILER_PATH", first.path.string() + ":" + second.path.string()),
        cp("CPATH", ""), ci("C_INCLUDE_PATH", ""), cxx("CPLUS_INCLUDE_PATH", ""),
        cFlags("CFLAGS", ""), cxxFlags("CXXFLAGS", ""), ppFlags("CPPFLAGS", ""), ldFlags("LDFLAGS", ""), sdk("VIX_SELECTED_SDK_PREFIX", "");
    write(project.path / "main.cpp", "int main(){return 41;}\n");
    write(project.path / "vix.toml", "format=2\n[project]\nname='tool-selection'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\n");
    NativeBuildRequest request; request.jobs = 1; request.projectRoot = project.path; request.compiler = VIX_ENGINE_TEST_ID_CXX;
    request.target = "app"; request.profile = "release";
    request.controls.emit = native::parse_native_artifact_selection("artifact").kinds;
    Engine engine; const auto built = engine.build(request);
    require(built.success(), "linker selection initial build failed");
    const auto warm = engine.build(request);
    require(warm.success() && warm.plan.tasks.empty(), "linker selection fixture was not up to date");
    copy_tool(self, first.path / "ld"); change(first.path / "ld", 'B', fs::last_write_time(first.path / "ld"));
    std::string snapshotDiagnostic;
    require(!native::native_input_snapshot_matches(warm.plan.inputSnapshot, snapshotDiagnostic) &&
        snapshotDiagnostic.find("linker selection changed") != std::string::npos,
        "an independently validated input snapshot lost its linker-selection contract");
    const auto stale = engine.execute_native_plan(warm.plan, {});
    require(!stale.success() && stale.diagnostic.find("linker selection changed") != std::string::npos,
        "a higher-priority linker appeared without invalidating the already observed native plan");
    const auto next = engine.build(request);
    require(next.success() && next.emittedArtifacts.front().contentIdentity != built.emittedArtifacts.front().contentIdentity,
        "replanning did not use the newly selected linker");
    fs::remove(first.path / "ld"); const auto restored = engine.build(request);
    require(restored.success() && restored.execution.tasksRun == 0 &&
        restored.emittedArtifacts.front().contentIdentity == built.emittedArtifacts.front().contentIdentity,
        "restoring linker search selection did not reuse the correct artifact");
  }
  void selection_during_compilation(const fs::path &self)
  {
    Root project, first, second, compiler;
    copy_tool(self, second.path / "ld"); copy_tool(self, compiler.path / "compiler");
    Environment search("COMPILER_PATH", first.path.string() + ":" + second.path.string()),
        cp("CPATH", ""), ci("C_INCLUDE_PATH", ""), cxx("CPLUS_INCLUDE_PATH", ""),
        cFlags("CFLAGS", ""), cxxFlags("CXXFLAGS", ""), ppFlags("CPPFLAGS", ""), ldFlags("LDFLAGS", ""), sdk("VIX_SELECTED_SDK_PREFIX", "");
    write(project.path / "main.cpp", "int main(){return 41;}\n");
    write(project.path / "vix.toml", "format=2\n[project]\nname='selection-during-compilation'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\n");
    NativeBuildRequest request; request.jobs = 1; request.projectRoot = project.path; request.compiler = (compiler.path / "compiler").string();
    request.target = "app"; request.profile = "release";
    request.controls.emit = native::parse_native_artifact_selection("artifact").kinds;
    Engine engine; const auto firstBuild = engine.build(request);
    if (!firstBuild.success()) std::cerr << firstBuild.diagnostic << '\n';
    require(firstBuild.success(), "compiler/linker-selection fixture initial build failed");
    write(project.path / "main.cpp", "int main(){return 42;}\n");
    {
      Environment insertion("VIX_TEST_INSERT_LINKER_AFTER_COMPILE", (first.path / "ld").string());
      const auto failed = engine.build(request);
      if (failed.success() || failed.diagnostic.find("linker selection changed") == std::string::npos)
        std::cerr << "delayed linker insertion result: success=" << failed.success() << " diagnostic=" << failed.diagnostic << '\n';
      require(!failed.success() && failed.diagnostic.find("linker selection changed") != std::string::npos,
          "a linker selected after compilation certified an artifact under the previous selection");
    }
    process::Command run; run.argv = {firstBuild.emittedArtifacts.front().path.string()};
    require(process::execute(run).exitCode == 41, "failed linker-selection validation replaced the old executable");
    const auto retry = engine.build(request);
    require(retry.success(), "changed linker selection could not recover after failed publication");
    run.argv = {retry.emittedArtifacts.front().path.string()};
    require(process::execute(run).exitCode == 42, "retry executed an artifact from the previous sources");
    fs::remove(first.path / "ld"); write(project.path / "main.cpp", "int main(){return 41;}\n");
    const auto restored = engine.build(request);
    require(restored.success() && restored.execution.tasksRun == 0 &&
        restored.emittedArtifacts.front().contentIdentity == firstBuild.emittedArtifacts.front().contentIdentity,
        "a failed operation contaminated the old linker-selection context");
    write(compiler.path / "delay linker query", "delay");
    std::atomic<bool> cancel{false}, completed{false};
    std::thread cancellation([&] {
      while (!completed.load() && !fs::exists(compiler.path / "query started"))
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
      if (!completed.load()) cancel.store(true);
    });
    Options options; options.stopRequested = &cancel;
    const auto cancelled = engine.execute_native_plan(restored.plan, options);
    completed.store(true); cancellation.join();
    require(fs::exists(compiler.path / "query started") && !fs::exists(compiler.path / "query completed"),
        "cancellation did not retire the actual linker metadata process");
    require(cancelled.execution.status == ExecutionStatus::Cancelled && cancelled.execution.exitCode == 130,
        "cancelled linker observation lost its cancellation result");
    run.argv = {restored.emittedArtifacts.front().path.string()};
    require(process::execute(run).exitCode == 41, "cancelled metadata query modified the published executable");
  }
#endif
#if defined(VIX_ENGINE_TEST_ID_CXX) && defined(VIX_ENGINE_TEST_ID_AR)
  void archive_integration(const fs::path &self)
  {
    Root project, tools; const auto archiver = tools.path / "ar"; copy_tool(self, archiver);
    Environment ar("AR", archiver.string()), cp("CPATH", ""), ci("C_INCLUDE_PATH", ""), cxx("CPLUS_INCLUDE_PATH", ""),
        cFlags("CFLAGS", ""), cxxFlags("CXXFLAGS", ""), ppFlags("CPPFLAGS", ""), ldFlags("LDFLAGS", ""), sdk("VIX_SELECTED_SDK_PREFIX", "");
    write(project.path / "library.cpp", "int value(){return 41;}\n");
    write(project.path / "main.cpp", "int value(); int main(){return value();}\n");
    write(project.path / "vix.toml", "format=2\n[project]\nname='archive-identity'\n[[targets]]\nname='core'\nkind='static'\nsources=['library.cpp']\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\nuses={private=['core']}\n");
    NativeBuildRequest request; request.jobs = 1; request.projectRoot = project.path; request.compiler = VIX_ENGINE_TEST_ID_CXX;
    request.target = "app"; request.profile = "release";
    request.controls.emit = native::parse_native_artifact_selection("artifact").kinds;
    Engine engine;
    const auto build = [&] {
      const auto result = engine.build(request);
      if (!result.success()) std::cerr << result.diagnostic << '\n';
      require(result.success() && result.emittedArtifacts.size() == 1, "archiver identity native build failed");
      process::Command run; run.argv = {result.emittedArtifacts.front().path.string()};
      require(process::execute(run).exitCode == 41, "archive consumer does not match current sources");
      return result;
    };
    const auto first = build(); require(build().execution.tasksRun == 0, "unchanged archiver repeated work");
    const auto time = fs::last_write_time(archiver); change(archiver, 'B', time);
    const auto second = build();
    require(second.context.id != first.context.id, "changed archiver bytes reused an obsolete build context");
    require(build().execution.tasksRun == 0, "changed archiver context did not become current");
    change(archiver, 'A', time); const auto restored = build();
    require(restored.context.id == first.context.id && restored.execution.tasksRun == 0,
        "return to identical archiver bytes did not reuse the published context");
  }
#endif
}
int main(int argc, char **argv)
{
#if defined(VIX_ENGINE_TEST_ID_CXX)
  if (fs::path{argv[0]}.filename() == "compiler")
  {
    process::Command command; command.argv = {VIX_ENGINE_TEST_ID_CXX};
    for (int i = 1; i < argc; ++i) command.argv.emplace_back(argv[i]);
    const auto controls = fs::path{argv[0]}.parent_path();
    if (fs::exists(controls / "delay linker query") &&
        std::find(command.argv.begin(), command.argv.end(), "-print-prog-name=ld") != command.argv.end())
    {
      write(controls / "query started", "started");
      std::this_thread::sleep_for(std::chrono::seconds{2});
      write(controls / "query completed", "completed");
    }
    command.mergeStdErr = false;
    process::ObservationOptions forwarding;
    forwarding.retainedBytes = 1024 * 1024;
    const auto result = process::observe(command, forwarding);
    const bool complete = result.started && result.evidenceComplete && result.captureComplete && result.inputComplete &&
        !result.timedOut && !result.interrupted && result.errorMessage.empty();
    if (const auto destination = vix::env::get("VIX_TEST_INSERT_LINKER_AFTER_COMPILE"); destination && complete && result.exitCode == 0 &&
        std::find(command.argv.begin(), command.argv.end(), "-c") != command.argv.end() &&
        std::find(command.argv.begin(), command.argv.end(), "-###") == command.argv.end() && !fs::exists(destination.value()))
    {
      copy_tool(argv[0], destination.value());
      change(destination.value(), 'B', fs::last_write_time(destination.value()));
    }
    // A transparent compiler relay must preserve evidence channels. Merging
    // verbose include provenance into stdout prevents verified SDK probing.
    std::cout << result.stdoutEvidence; std::cerr << result.stderrEvidence;
    return complete ? result.exitCode : 127;
  }
#endif
  if (argc == 2 && std::string_view{argv[1]} == "-print-prog-name=ld")
  {
    const auto mode = vix::env::get("VIX_TOOL_IDENTITY_QUERY_MODE");
    const auto tool = vix::env::get("VIX_TOOL_IDENTITY_QUERY_TOOL");
    if (!mode || !tool) return 8;
    if (mode.value() == "timeout") std::this_thread::sleep_for(std::chrono::seconds{2});
    if (mode.value() == "oversize") std::cout << std::string(4096, 'x');
    if (mode.value() == "input" && std::cin.get() != std::char_traits<char>::eof()) return 9;
    std::cout << tool.value() << '\n'; return 0;
  }
#if defined(VIX_ENGINE_TEST_ID_LD)
  if (fs::path{argv[0]}.filename() == "ld")
  {
    process::Command command; command.argv = {VIX_ENGINE_TEST_ID_LD};
    for (int i = 1; i < argc; ++i) command.argv.emplace_back(argv[i]);
    command.argv.push_back(marker(argv[0]) == 'B' ? "--build-id=0x42" : "--build-id=0x41");
    const auto result = process::execute(command);
    if (const auto trigger = vix::env::get("VIX_TEST_LINKER_REPLACE_ONCE"); trigger && fs::exists(trigger.value()))
    {
      fs::remove(trigger.value());
      const auto time = fs::last_write_time(argv[0]);
      const auto replacement = fs::path{argv[0]}.string() + ".replacement";
      fs::copy_file(argv[0], replacement); change(replacement, 'B', time); fs::rename(replacement, argv[0]);
    }
    std::cout << result.output; return result.started ? result.exitCode : 127;
  }
#endif
#if defined(VIX_ENGINE_TEST_ID_AR)
  if (fs::path{argv[0]}.filename() == "ar")
  {
    process::Command command; command.argv = {VIX_ENGINE_TEST_ID_AR};
    for (int i = 1; i < argc; ++i) command.argv.emplace_back(argv[i]);
    const auto result = process::execute(command); std::cout << result.output;
    return result.started ? result.exitCode : 127;
  }
#endif
#if defined(VIX_ENGINE_TEST_ID_CXX) && defined(VIX_ENGINE_TEST_ID_LD)
  if (argc == 2 && std::string_view{argv[1]} == "--selection")
  { selection_integration(fs::absolute(argv[0])); return 0; }
#endif
  const bool integrationOnly = argc == 2 && std::string_view{argv[1]} == "--integration";
#if defined(VIX_ENGINE_TEST_FOREIGN_CLANG)
  if (!integrationOnly) foreign_linker_queries(fs::absolute(argv[0]));
#endif
  if (!integrationOnly) { primitive(fs::absolute(argv[0])); queries(fs::absolute(argv[0])); }
#if defined(VIX_ENGINE_TEST_ID_CXX) && defined(VIX_ENGINE_TEST_ID_LD)
  integration(fs::absolute(argv[0]));
  selection_integration(fs::absolute(argv[0]));
  selection_during_compilation(fs::absolute(argv[0]));
#endif
#if defined(VIX_ENGINE_TEST_ID_CXX) && defined(VIX_ENGINE_TEST_ID_AR)
  if (!integrationOnly) archive_integration(fs::absolute(argv[0]));
#endif
  std::cout << "tool identity tests passed\n";
}
