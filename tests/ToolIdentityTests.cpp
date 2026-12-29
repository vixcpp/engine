#include <vix/engine/Engine.hpp>
#include <vix/engine/ToolIdentity.hpp>
#include <vix/env/Env.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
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
      require(linker_file_identity(self.string(), "", {}, &options, root.path) == executable_file_identity(tool.string()),
          "linker query did not own empty input or preserve its working directory");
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
#if defined(VIX_ENGINE_TEST_ID_CXX) && defined(VIX_ENGINE_TEST_ID_LD)
  void integration(const fs::path &self)
  {
    Root project, tools; copy_tool(self, tools.path / "ld");
    Environment search("COMPILER_PATH", tools.path.string()), cp("CPATH", ""), ci("C_INCLUDE_PATH", ""), cxx("CPLUS_INCLUDE_PATH", ""),
        cFlags("CFLAGS", ""), cxxFlags("CXXFLAGS", ""), ppFlags("CPPFLAGS", ""), ldFlags("LDFLAGS", ""), sdk("VIX_SELECTED_SDK_PREFIX", "");
    write(project.path / "main.cpp", "int main(){return 41;}\n");
    write(project.path / "vix.toml", "format=2\n[project]\nname='tool-identity'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\n");
    NativeBuildRequest request; request.projectRoot = project.path; request.compiler = VIX_ENGINE_TEST_ID_CXX;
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
#if defined(VIX_ENGINE_TEST_ID_CXX) && defined(VIX_ENGINE_TEST_ID_AR)
  void archive_integration(const fs::path &self)
  {
    Root project, tools; const auto archiver = tools.path / "ar"; copy_tool(self, archiver);
    Environment ar("AR", archiver.string()), cp("CPATH", ""), ci("C_INCLUDE_PATH", ""), cxx("CPLUS_INCLUDE_PATH", ""),
        cFlags("CFLAGS", ""), cxxFlags("CXXFLAGS", ""), ppFlags("CPPFLAGS", ""), ldFlags("LDFLAGS", ""), sdk("VIX_SELECTED_SDK_PREFIX", "");
    write(project.path / "library.cpp", "int value(){return 41;}\n");
    write(project.path / "main.cpp", "int value(); int main(){return value();}\n");
    write(project.path / "vix.toml", "format=2\n[project]\nname='archive-identity'\n[[targets]]\nname='core'\nkind='static'\nsources=['library.cpp']\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\nuses={private=['core']}\n");
    NativeBuildRequest request; request.projectRoot = project.path; request.compiler = VIX_ENGINE_TEST_ID_CXX;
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
  const bool integrationOnly = argc == 2 && std::string_view{argv[1]} == "--integration";
  if (!integrationOnly) { primitive(fs::absolute(argv[0])); queries(fs::absolute(argv[0])); }
#if defined(VIX_ENGINE_TEST_ID_CXX) && defined(VIX_ENGINE_TEST_ID_LD)
  integration(fs::absolute(argv[0]));
#endif
#if defined(VIX_ENGINE_TEST_ID_CXX) && defined(VIX_ENGINE_TEST_ID_AR)
  if (!integrationOnly) archive_integration(fs::absolute(argv[0]));
#endif
  std::cout << "tool identity tests passed\n";
}
