#include <vix/engine/Engine.hpp>
#include <cassert>
#include <chrono>
#include <fstream>
#include <string_view>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace
{
  void write(const fs::path &path, std::string_view text)
  { std::ofstream output(path, std::ios::binary); output << text; assert(output.good()); }
}
int main()
{
  const auto root = fs::temp_directory_path() / ("vix-import-policy-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root);
  write(root / "vix.toml", R"(format=2
[project]
name="archive-policy"
[[targets]]
name="vendor"
kind="static"
artifact="library.a"
language="c"
)");
  NativeBuildRequest request; request.jobs = 2;
  request.projectRoot = root; request.profile = "release"; request.target = "vendor";
  request.compiler = "/missing-unused-cxx"; request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
  Engine engine;
  for (const auto &bytes : {"", "!<arch>", "not an archive\n", "!<thin>\n"})
  {
    write(root / "library.a", bytes);
    const auto rejected = engine.build(request);
    assert(!rejected.success() && rejected.execution.taskResults.empty());
    assert(rejected.diagnostic.find(std::string_view{bytes} == "!<thin>\n" ?
        "thin archive imports require an explicit member input closure" : "self-contained archive") != std::string::npos);
  }
  write(root / "library.a", "!<arch>\n");
  const auto available = engine.build(request);
  assert(available.success() && available.plan.tasks.empty() && available.execution.tasksRun == 0);
  assert(available.plan.artifacts.size() == 1 && available.plan.artifacts.front().imported);
  assert(available.plan.artifacts.front().path == root / "library.a");
  fs::remove_all(root);
}
