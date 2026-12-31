#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <vix/diagnostics/CompilerAnalysis.hpp>
#include <vix/diagnostics/RuntimeAnalysis.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace e = vix::engine;

namespace
{
  void require(bool condition, const std::string &message)
  {
    if (!condition)
      throw std::runtime_error(message);
  }

  struct Fixture
  {
    fs::path root;
    explicit Fixture(const fs::path &parent)
    {
      fs::create_directories(parent);
      std::random_device random;
      for (unsigned attempt = 0; attempt != 128; ++attempt)
      {
        const auto candidate = parent / ("consumer-" + std::to_string(random()));
        if (fs::create_directory(candidate))
        {
          root = candidate;
          return;
        }
      }
      throw std::runtime_error("cannot claim isolated consumer fixture");
    }
    ~Fixture()
    {
      std::error_code ignored;
      fs::remove_all(root, ignored);
    }
  };

  void write(const fs::path &path, const std::string &bytes)
  {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << bytes;
    require(file.good(), "cannot write consumer fixture");
  }

  void check_program(const e::NativeBuildResult &built, std::string_view expected)
  {
    require(built.success(), built.diagnostic);
    const auto artifact = std::find_if(built.plan.artifacts.begin(), built.plan.artifacts.end(),
        [](const auto &item) { return item.target == "app"; });
    require(artifact != built.plan.artifacts.end(), "consumer artifact is missing");
    e::process::Command command;
    const auto executable = artifact->path.u8string();
    command.argv = {std::string{executable.begin(), executable.end()}};
    const auto result = e::process::execute(command);
    require(result.success() && result.output == expected, "consumer program has stale or invalid output");
  }
}

static int consumer_main(int argc, char **argv)
try
{
  require(argc == 4, "usage: consumer FIXTURE_PARENT CXX CC");
  const std::string_view parent{argv[1]};
  Fixture fixture(fs::absolute(fs::path{std::u8string{parent.begin(), parent.end()}}));
  write(fixture.root / "vix.toml", R"(format=2
[project]
name="independent-package-consumer"
c-standard="c17"
cxx-standard="c++20"
[[targets]]
name="core"
kind="static"
sources=["value.c"]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["core"]}
)");
  const auto header = fixture.root / "value.h";
  write(header, "#define VALUE 41\n");
  write(fixture.root / "value.c", "#include \"value.h\"\nint value(void) { return VALUE; }\n");
  write(fixture.root / "main.cpp",
      "#include <iostream>\nextern \"C\" int value(void);\nint main(){std::cout << value() << '\\n';}\n");

  e::NativeBuildRequest request;
  request.projectRoot = fixture.root;
  request.target = "app";
  request.compiler = argv[2];
  request.cCompiler = argv[3];
  request.profile = "release";
  request.jobs = 1;
  unsigned events = 0;
  request.onEvent = [&](const e::Event &) { ++events; };
  const e::Engine engine;
  const auto cold = engine.build(request);
  check_program(cold, "41\n");
  require(cold.execution.tasksRun != 0 && events != 0, "independent Engine did not execute the build");
  const auto warm = engine.build(request);
  check_program(warm, "41\n");
  require(warm.execution.tasksRun == 0, "unchanged independent build performed redundant work");

  const auto originalTime = fs::last_write_time(header);
  write(header, "#define VALUE 42\n");
  fs::last_write_time(header, originalTime);
  check_program(engine.build(request), "42\n");
  write(header, "#define VALUE 41\n");
  fs::last_write_time(header, originalTime);
  check_program(engine.build(request), "41\n");
  require(engine.build(request).execution.tasksRun == 0, "restored independent build performed redundant work");

  const auto parsed = vix::diagnostics::analyze_compiler_output(
      "virtual.cpp:4:2: error: missing_name was not declared in this scope\n");
  require(parsed.batch.findings.size() == 1, "transitive Diagnostics analysis failed");
  vix::diagnostics::RuntimeEvidence evidence;
  evidence.exitCode = 0;
  evidence.stderrText = "ERROR: AddressSanitizer: arbitrary user output";
  require(vix::diagnostics::analyze_runtime_evidence(evidence).findings.empty(),
      "arbitrary user output was incorrectly corroborated");
  return 0;
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}

#ifdef _WIN32
int wmain(int argc, wchar_t **argv)
{
  try
  {
    std::vector<std::string> owned;
    for (int index = 0; index < argc; ++index)
    {
      const auto bytes = fs::path{argv[index]}.u8string();
      owned.emplace_back(bytes.begin(), bytes.end());
    }
    std::vector<char *> arguments;
    for (auto &argument : owned)
      arguments.push_back(argument.data());
    arguments.push_back(nullptr);
    return consumer_main(argc, arguments.data());
  }
  catch (const std::exception &error)
  {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
#else
int main(int argc, char **argv) { return consumer_main(argc, argv); }
#endif
