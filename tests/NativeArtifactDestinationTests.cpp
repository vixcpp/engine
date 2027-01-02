#include <vix/engine/Engine.hpp>
#include <cassert>
#include <chrono>
#include <fstream>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace
{
  void write(const fs::path &path, std::string_view text)
  { std::ofstream output(path, std::ios::binary); output << text; assert(output.good()); }
}
int main()
{
  const auto base = fs::temp_directory_path() / ("vix-artifact-destinations-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  for (const auto &kind : {std::string{"static"}, std::string{"shared"}})
  {
    const auto root = base / kind;
    fs::create_directories(root);
    const auto name = kind == "static" ? "libcore.a" : "libcore.so";
    write(root / "vix.toml", "format=1\n[project]\nname=\"artifact-destinations\"\n"
      "[[targets]]\nname=\"core\"\nkind=\"" + kind + "\"\nsources=[\"core.cpp\"]\n"
      "[[targets]]\nname=\"" + name + "\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\n");
    write(root / "core.cpp", "int value(){return 41;}\n");
    write(root / "main.cpp", "int main(){return 0;}\n");
    NativeBuildRequest request; request.jobs = 2;
    request.projectRoot = root; request.profile = "release"; request.compiler = VIX_ENGINE_TEST_COMPILER;
    Engine engine;
    const auto rejected = engine.build(request);
    assert(!rejected.success());
    assert(rejected.diagnostic.find("conflicting artifact output paths") != std::string::npos);
    assert(rejected.execution.taskResults.empty());
    assert(!fs::exists(rejected.context.backendDir / name));
    request.target = "core";
    const auto selected = engine.build(request);
    assert(selected.success() && selected.plan.artifacts.size() == 1);
    const auto stillConflicting = [&] { request.target.reset(); return engine.build(request); }();
    assert(!stillConflicting.success() && stillConflicting.execution.taskResults.empty());
    assert(stillConflicting.diagnostic.find("conflicting artifact output paths") != std::string::npos);
    assert(fs::is_regular_file(selected.plan.artifacts.front().path));
  }
  for (const auto &name : {std::string{"app.vix-signature"}, std::string{"objects"}, std::string{".vix-runtime"}, std::string{".vix-staging"}})
  {
    const auto root = base / ("reserved-" + name);
    fs::create_directories(root);
    write(root / "vix.toml", "format=1\n[project]\nname=\"reserved-output\"\n"
      "[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\n"
      "[[targets]]\nname=\"" + name + "\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\n");
    write(root / "main.cpp", "int main(){return 0;}\n");
    NativeBuildRequest request; request.jobs = 2;request.projectRoot=root;request.profile="release";
    request.compiler=VIX_ENGINE_TEST_COMPILER;
    const auto rejected=Engine{}.build(request);
    assert(!rejected.success() && rejected.execution.taskResults.empty());
    assert(rejected.diagnostic.find("conflicting artifact output paths")!=std::string::npos);
  }
  fs::remove_all(base);
}
