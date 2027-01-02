#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/ContentHash.hpp>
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
      for (unsigned index = 0; index < 100; ++index)
      {
        const auto next = fs::temp_directory_path() / ("vix compiler content " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(index));
        if (fs::create_directory(next)) { path = fs::canonical(next); return; }
      }
      throw std::runtime_error("cannot claim compiler content fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  void write(const fs::path &path, const char *value)
  { std::ofstream output(path, std::ios::binary); output << value; require(output.good(), "compiler content fixture write failed"); }
  char body(const fs::path &tool)
  { std::ifstream input(tool, std::ios::binary); input.seekg(-1, std::ios::end); char value{}; input.get(value); return value; }
  void replace_body(const fs::path &tool, char value, fs::file_time_type time)
  {
    std::fstream output(tool, std::ios::in | std::ios::out | std::ios::binary);
    output.seekp(-1, std::ios::end); output.put(value); output.close();
    require(output.good(), "compiler body mutation failed"); fs::last_write_time(tool, time);
  }
}
int main(int argc, char **argv)
{
  if (argc > 1)
  {
    process::Command command;
    command.argv = {VIX_ENGINE_TEST_COMPILER, body(argv[0]) == 'B' ? "-DNATIVE_TOOL_BODY_CODE=42" : "-DNATIVE_TOOL_BODY_CODE=41"};
    for (int index = 1; index < argc; ++index) command.argv.emplace_back(argv[index]);
    command.mergeStdErr = false;
    process::ObservationOptions options; options.retainedBytes = 1024 * 1024;
    const auto result = process::observe(command, options);
    const bool complete = result.started && result.evidenceComplete && result.captureComplete && result.inputComplete &&
        !result.interrupted && !result.timedOut;
    const auto tool = fs::absolute(argv[0]);
    const auto interrupt = tool.parent_path() / "replace after compile";
    if (complete && result.exitCode == 0 && fs::exists(interrupt) &&
        std::find(command.argv.begin(), command.argv.end(), "-c") != command.argv.end() &&
        std::find(command.argv.begin(), command.argv.end(), "-###") == command.argv.end())
    {
      const auto pending = tool.parent_path() / "replacement";
      fs::copy_file(tool, pending);
      replace_body(pending, 'B', fs::last_write_time(tool));
      fs::rename(pending, tool); fs::remove(interrupt);
    }
    std::cout << result.stdoutEvidence; std::cerr << result.stderrEvidence;
    return complete ? result.exitCode : 127;
  }
  Root tools, project;
  const auto compiler = tools.path / "compiler with spaces";
  fs::copy_file(fs::absolute(argv[0]), compiler);
  { std::ofstream tail(compiler, std::ios::binary | std::ios::app); tail.put('A'); }
  const auto time = fs::last_write_time(compiler);
  const auto size = fs::file_size(compiler);
  write(project.path / "main.cpp", "int main(){return NATIVE_TOOL_BODY_CODE;}\n");
  write(project.path / "vix.toml", "format=2\n[project]\nname='compiler-content'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\n");
  NativeBuildRequest request; request.jobs = 2; request.projectRoot = project.path; request.compiler = compiler.string();
  request.profile = "release"; request.target = "app";
  Engine engine;
  const auto build = [&](int expected) {
    const auto result = engine.build(request);
    if (!result.success()) std::cerr << result.diagnostic << '\n';
    require(result.success() && result.plan.artifacts.size() == 1, "native compiler content build failed");
    process::Command run; run.argv = {result.plan.artifacts.front().path.string()};
    const auto executed = process::execute(run);
    require(executed.started && executed.exitCode == expected, "native artifact used obsolete compiler bytes with restored size and timestamp");
    return result;
  };
  const auto first = build(41);
  require(build(41).execution.tasksRun == 0, "unchanged compiler repeated build work");
  replace_body(compiler, 'B', time);
  require(fs::file_size(compiler) == size && fs::last_write_time(compiler) == time, "compiler fixture did not preserve size and timestamp");
  const auto changed = build(42);
  require(changed.context.id != first.context.id, "compiler byte identity did not separate build contexts");
  require(build(42).execution.tasksRun == 0, "modified compiler context did not become current");
  replace_body(compiler, 'A', time);
  const auto restored = build(41);
  require(restored.context.id == first.context.id && restored.execution.tasksRun == 0,
      "restoring identical compiler content did not reuse its verified context");
  const auto oldExecutable = restored.plan.artifacts.front().path;
  const auto oldContent = sha256_file(oldExecutable);
  write(tools.path / "replace after compile", "enabled");
  write(project.path / "main.cpp", "int main(){return NATIVE_TOOL_BODY_CODE+0;}\n");
  const auto interrupted = engine.build(request);
  require(!interrupted.success() && interrupted.diagnostic.find("native compiler") != std::string::npos &&
      sha256_file(oldExecutable) == oldContent,
      "compiler replacement during execution certified outputs or replaced a valid artifact");
  build(42);
  require(build(42).execution.tasksRun == 0, "compiler replacement recovery did not become current");
  std::cout << "native compiler content tests passed\n";
}
