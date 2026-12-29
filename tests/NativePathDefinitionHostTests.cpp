#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/ContentHash.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdint>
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
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto next = fs::temp_directory_path() / ("vix host artifact paths " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(next)) { path = fs::canonical(next); return; }
      }
      throw std::runtime_error("cannot claim host path fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &path, std::string_view bytes)
  { std::ofstream out(path, std::ios::binary); out << bytes; require(out.good(), "host fixture write failed"); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.preparation.execution.taskResults) std::cerr << task.taskId << ": " << task.output;
      for (const auto &task : result.execution.taskResults) std::cerr << task.output;
    }
    require(result.success(), "host artifact path build failed");
  }
  constexpr auto hashSource = R"(#include <fstream>
#include <cstdint>
std::uint64_t bytes(const char*name){std::ifstream f(name,std::ios::binary);if(!f)throw 1;std::uint64_t h=14695981039346656037ULL;char c;while(f.get(c)){h^=static_cast<unsigned char>(c);h*=1099511628211ULL;}if(!f.eof())throw 2;return h;}
)";
  std::string expected(const fs::path &file)
  {
    std::ifstream input(file, std::ios::binary); std::uint64_t hash = 14695981039346656037ULL; char byte;
    while (input.get(byte)) { hash ^= static_cast<unsigned char>(byte); hash *= 1099511628211ULL; }
    require(input.eof(), "host helper bytes unreadable"); return std::to_string(hash);
  }
}
int main()
{
  Root root;
  write(root.path / "vix.toml", R"(format=2
[project]
name="host-paths"
[[generators]]
name="header"
tool={host-target="codegen"}
arguments=["{output:0}"]
outputs=["value.hpp"]
[[targets]]
name="helper"
kind="executable"
host-tool=true
sources=["helper.cpp"]
[[targets]]
name="codegen"
kind="executable"
host-tool=true
sources=["generator.cpp"]
path-definitions=[{name="HELPER_PATH",target="helper",visibility="private"}]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
generated-includes=[{generator="header",visibility="private"}]
)");
  write(root.path / "generator.cpp", std::string{hashSource} + R"(int main(int argc,char**argv){if(argc!=2)return 2;try{std::ofstream f(argv[1]);f<<"#pragma once\ninline constexpr unsigned long long value="<<bytes(HELPER_PATH)<<"ULL;\n";return f?0:3;}catch(...){return 4;}})");
  write(root.path / "main.cpp", "#include <iostream>\n#include \"value.hpp\"\nint main(){std::cout<<value;}\n");
  NativeBuildRequest request; request.projectRoot = root.path; request.target = "app"; request.jobs = 2;
  request.compiler = VIX_ENGINE_TEST_COMPILER; request.host.compiler = VIX_ENGINE_TEST_COMPILER;
  Engine engine; std::optional<std::string> previousHelper, previousGenerator;
  for (const auto value : {41, 42, 41})
  {
    write(root.path / "helper.cpp", "int main(){return " + std::to_string(value) + ";}\n");
    const auto result = engine.build(request); check(result);
    const auto helper = std::find_if(result.preparation.hostArtifacts.begin(), result.preparation.hostArtifacts.end(), [](const auto &item) { return item.target == "helper"; });
    const auto generator = std::find_if(result.preparation.hostArtifacts.begin(), result.preparation.hostArtifacts.end(), [](const auto &item) { return item.target == "codegen"; });
    require(helper != result.preparation.hostArtifacts.end() && generator != result.preparation.hostArtifacts.end(), "host artifact availability closure was incomplete");
    const auto helperHash = sha256_file(helper->path), generatorHash = sha256_file(generator->path);
    require(helperHash && generatorHash, "host artifact fingerprint missing");
    if (previousHelper)
      require(helperHash != previousHelper && generatorHash == previousGenerator, "producer bytes were not separated from path-valued consumer metadata");
    previousHelper = helperHash; previousGenerator = generatorHash;
    require(result.plan.artifacts.size() == 1, "host path producer leaked into target artifacts");
    process::Command command; command.argv = {result.plan.artifacts.front().path.string()};
    const auto executed = process::execute(command);
    require(executed.success() && executed.output == expected(helper->path), "generation cache did not bind actual referenced host artifact contents");
    const auto warm = engine.build(request); check(warm);
    require(warm.execution.tasksRun == 0 && warm.preparation.execution.tasksRun == 0, "warm host path generation repeated work");
  }
  std::cout << "native host path definition tests passed\n";
}
