#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
namespace e = vix::engine;
namespace n = e::native;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
  void write(const fs::path &file, std::string_view bytes)
  {
    fs::create_directories(file.parent_path()); std::ofstream stream(file, std::ios::binary); stream << bytes;
    require(stream.good(), "cannot write prepared usage fixture");
  }
  void check(const e::NativeBuildResult &result)
  {
    if (!result.success())
    { std::cerr << result.diagnostic << '\n'; for (const auto &task : result.execution.taskResults) std::cerr << task.output; }
    require(result.success(), "prepared usage build failed");
  }
  void usage(const fs::path &root, bool conditional)
  {
    const auto source = root / "producer"; const auto consumer = root / "consumer";
    auto declaration = std::string{R"(format=2
[project]
name="prepared-usage"
[[targets]]
name="core"
kind="static"
sources=["core.cpp"]
path-definitions=[{name="HELPER_PATH",target="helper",visibility="public"},{name="PRODUCER_SOURCE",source=".",visibility="private"}]
)"};
    if (conditional) declaration += R"([[targets.platform-requirements]]
when={os=["linux","windows","macos"]}
definitions={private=["PRODUCER_ONLY=1"],public=["PLATFORM_PUBLIC=42"]}
compile={private={exceptions=false}}
)";
    declaration += R"([[targets]]
name="helper"
kind="executable"
default-build=false
sources=["helper.cpp"]
)";
    write(source / "vix.toml", declaration);
    write(source / "helper.cpp", "int main(){return 0;}\n");
    write(source / "core.cpp", std::string{conditional ? "#ifndef PRODUCER_ONLY\n#error producer requirement missing\n#endif\n" : ""} +
        "#ifndef PRODUCER_SOURCE\n#error private path definition missing\n#endif\nextern \"C\" const char* published_path(){return HELPER_PATH;}\n");
    e::NativeBuildRequest producer; producer.projectRoot = source; producer.target = "core"; producer.jobs = 1;
    producer.profile = "release"; producer.compiler = VIX_ENGINE_TEST_COMPILER; producer.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
    producer.stateDirectory = root / "shared state";
    e::Engine engine; const auto built = engine.build_native_library(producer); check(built);
    require(built.library != nullptr, "producer returned no verified library");
    auto invalid = producer; invalid.target = "helper"; invalid.compiler = "unavailable-compiler-for-invalid-library";
    const auto rejected = engine.build_native_library(invalid);
    require(!rejected.success() && !rejected.library && rejected.execution.tasksRun == 0 &&
        rejected.diagnostic.find("selected static/shared target") != std::string::npos,
        "non-library preparation probed or executed a compiler before rejecting the selected target");
    write(consumer / "vix.toml", R"(format=2
[project]
name="usage-consumer"
[[packages]]
alias="fixture"
source="registry"
registry="vix"
publisher="fixture"
name="prepared-usage"
requirement={exact="1.0.0"}
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
[[targets.package-uses]]
package="fixture"
target="core"
visibility="private"
)");
    write(consumer / "main.cpp", std::string{conditional ? "#if PLATFORM_PUBLIC != 42\n#error public platform requirement lost\n#endif\n" : ""} + R"(#include <cstring>
#include <cstdio>
#if defined(PRODUCER_ONLY) || defined(PRODUCER_SOURCE)
#error private producer requirements leaked
#endif
extern "C" const char* published_path();
int main(){if(std::strcmp(published_path(),HELPER_PATH))return 17;auto*f=std::fopen(HELPER_PATH,"rb");if(!f)return 18;std::fclose(f);}
)");
    const auto document = n::read_native_project(consumer); require(document.valid(), "consumer manifest invalid");
    const auto library = n::read_native_project(source); require(library.valid(), "producer manifest invalid");
    e::NativeBuildRequest request; request.projectRoot = consumer; request.target = "app"; request.jobs = 1;
    request.profile = "release"; request.compiler = producer.compiler; request.cCompiler = producer.cCompiler;
    request.resolvedManifestIdentity = document.value->manifestIdentity;
    n::ResolvedNativeTarget app; app.localName = app.buildName = "app"; app.sourceRoot = consumer; app.projectFormat = 2;
    app.target = document.value->project.targets.front(); app.resolvedUses = {{n::UsageVisibility::private_, "cached-core"}};
    request.resolvedTargets.push_back(app);
    for (const auto &target : library.value->project.targets)
    {
      n::ResolvedNativeTarget entry; entry.packageNodeId = "verified-usage-provider";
      entry.localName = target.name; entry.buildName = "cached-" + target.name; entry.sourceRoot = source;
      entry.projectFormat = 2; entry.target = target;
      if (target.name == "core") { entry.preparedLibrary = built.library; entry.resolvedArtifactTargets = {"cached-helper"}; }
      request.resolvedTargets.push_back(std::move(entry));
    }
    const auto result = engine.build(request); check(result);
    require(result.plan.tasks.size() == 2 && std::none_of(result.plan.tasks.begin(), result.plan.tasks.end(),
        [](const auto &task) { return task.kind == e::BuildTaskKind::Archive || task.id.find("cached-") != std::string::npos; }),
        "prepared path definitions rebuilt a producer or its private artifact dependencies");
    const auto artifact = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(),
        [](const auto &item) { return item.target == "app"; });
    require(artifact != result.plan.artifacts.end(), "consumer artifact missing");
    const auto path = artifact->path.generic_u8string(); e::process::Command command; command.argv = {std::string{path.begin(), path.end()}};
    require(e::process::execute(command).success(), "consumer path definition differs from the published producer value");
    const auto warm = engine.build(request); check(warm); require(warm.plan.tasks.empty(), "unchanged prepared usage performed new work");
  }
}
int main() try
{
  n::detail::CompilerToolQueryDirectory fixture;
  require(!fixture.path.empty(), "cannot create isolated prepared usage fixture");
  usage(fixture.path / "paths", false); usage(fixture.path / "platform", true);
  std::cout << "Native prepared usage: PASS\n";
}
catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
