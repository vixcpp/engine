#include "NativeQualificationTools.hpp"
#ifndef VIX_ENGINE_TEST_CROSS_CXX
#define VIX_ENGINE_TEST_CROSS_CXX ""
#endif
#ifndef VIX_ENGINE_TEST_CROSS_C
#define VIX_ENGINE_TEST_CROSS_C ""
#endif
#ifndef VIX_ENGINE_TEST_CROSS_AR
#define VIX_ENGINE_TEST_CROSS_AR ""
#endif
#ifndef VIX_ENGINE_TEST_HOST
#define VIX_ENGINE_TEST_HOST ""
#endif
#include <vix/engine/Engine.hpp>
#include <vix/engine/ElfDynamicInfo.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeBuildControls.hpp>
#include <vix/env/Env.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace n = vix::engine::native;
namespace
{
  const std::string configuredCrossCxx = vix::engine::testing::configured_tool("VIX_ENGINE_TEST_CROSS_CXX", VIX_ENGINE_TEST_CROSS_CXX);
  const std::string configuredCrossC = vix::engine::testing::configured_tool("VIX_ENGINE_TEST_CROSS_C", VIX_ENGINE_TEST_CROSS_C);
  const std::string configuredCrossArchiver = vix::engine::testing::configured_tool("VIX_ENGINE_TEST_CROSS_AR", VIX_ENGINE_TEST_CROSS_AR);
  const std::string configuredHostCompiler = vix::engine::testing::configured_tool("VIX_ENGINE_TEST_HOST", VIX_ENGINE_TEST_HOST);
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned i = 0; i < 100; ++i)
      {
        const auto candidate = fs::temp_directory_path() / ("vix cross target " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(i));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim native cross target fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  struct Environment
  {
    std::string name; std::optional<std::string> old;
    Environment(std::string key, std::string value) : name(std::move(key))
    { if (const auto prior = vix::env::get(name)) old = prior.value(); require(vix::env::set(name, value).ok(), "cannot configure cross environment fixture"); }
    ~Environment() { if (old) (void)vix::env::set(name, *old); else (void)vix::env::unset(name); }
  };
  void write(const fs::path &path, const std::string &bytes)
  { fs::create_directories(path.parent_path()); std::ofstream output(path, std::ios::binary); output << bytes; require(output.good(), "cross target fixture write failed"); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.taskId << ": " << task.output << '\n';
    }
    require(result.success(), "native cross target build failed");
  }
  unsigned machine(const fs::path &path)
  {
    std::ifstream input(path, std::ios::binary); unsigned char header[20]{};
    input.read(reinterpret_cast<char *>(header), sizeof(header));
    require(input.good() && header[0] == 0x7f && header[1] == 'E' && header[2] == 'L' && header[3] == 'F' && header[5] == 1,
        "cross fixture did not produce a little-endian ELF artifact");
    return static_cast<unsigned>(header[18]) | (static_cast<unsigned>(header[19]) << 8);
  }
  void select(NativeBuildRequest &request, std::string_view selection)
  { request.controls.emit = n::parse_native_artifact_selection(selection).kinds; }
  void c_only()
  {
    Root root;
    const std::string source = "#ifndef __aarch64__\n#error wrong architecture\n#endif\n#ifndef ARM_SELECTED\n#error wrong platform requirements\n#endif\nint main(void){return 0;}\n";
    write(root.path / "arm.c", source); write(root.path / "wrong.cpp", "#error a host source was selected for a cross target\n");
    write(root.path / "vix.toml", R"(format=2
[project]
name="cross-c-only"
[[targets]]
name="app"
kind="executable"
[[targets.source-groups]]
sources=["arm.c"]
when={os=["linux"],architecture=["aarch64"]}
[[targets.source-groups]]
sources=["wrong.cpp"]
when={architecture=["x86_64"]}
[[targets.platform-requirements]]
when={architecture=["aarch64"]}
definitions={private=["ARM_SELECTED=1"]}
)");
    Engine engine;
    NativeBuildRequest request; request.projectRoot = root.path; request.target = "app"; request.profile = "release";
    request.compiler = "missing-cxx-driver"; request.cCompiler = configuredCrossC;
    request.targetTriple = "aarch64-linux-gnu"; select(request, "object");
    const auto first = engine.build(request); check(first);
    require(first.emittedArtifacts.size() == 1 && machine(first.emittedArtifacts.front().path) == 183,
        "C-only cross emission selected a host object or required an unused C++ compiler");
    require(std::none_of(first.plan.tasks.begin(), first.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Link || task.kind == BuildTaskKind::Archive; }),
        "object-only cross emission linked unnecessarily");
    const auto warm = engine.build(request); check(warm); require(warm.execution.tasksRun == 0, "unchanged cross object repeated work");
    write(first.emittedArtifacts.front().path, "corrupted");
    const auto repaired = engine.build(request); check(repaired);
    require(repaired.execution.tasksRun == 0 && machine(repaired.emittedArtifacts.front().path) == 183,
        "verified cached ARM object was not restored without compilation");
    const auto time = fs::last_write_time(root.path / "arm.c");
    auto changed = source; changed.replace(changed.find("return 0"), 8, "return 1");
    write(root.path / "arm.c", changed); fs::last_write_time(root.path / "arm.c", time);
    const auto updated = engine.build(request); check(updated);
    require(updated.emittedArtifacts.front().contentIdentity != first.emittedArtifacts.front().contentIdentity,
        "same-size restored-time C mutation did not invalidate the cross object");
    write(root.path / "arm.c", source); fs::last_write_time(root.path / "arm.c", time);
    const auto restored = engine.build(request); check(restored);
    require(restored.execution.tasksRun == 0 && restored.emittedArtifacts.front().contentIdentity == first.emittedArtifacts.front().contentIdentity,
        "return to an earlier cross source did not reuse its verified object");
    select(request, "all");
    const auto all = engine.build(request); check(all);
    require(all.emittedArtifacts.size() == 4, "cross all emission did not produce exactly its four fundamental categories");
    for (const auto &artifact : all.emittedArtifacts)
    {
      require(fs::is_regular_file(artifact.path), "cross emission did not publish a declared file");
      if (artifact.category == n::NativeArtifactKind::object || artifact.category == n::NativeArtifactKind::artifact)
        require(machine(artifact.path) == 183, "cross all emission produced a machine artifact for the host");
    }
    const auto allWarm = engine.build(request); check(allWarm);
    require(allWarm.execution.tasksRun == 0, "unchanged cross all emission repeated work");
    select(request, "object");
    auto native = request; native.targetTriple.reset(); native.compiler = configuredCrossCxx;
    const auto rejected = engine.build(native);
    require(!rejected.success() && rejected.execution.tasksRun == 0 && rejected.diagnostic.find("without it") != std::string::npos,
        "cross compiler was implicitly accepted as a host compiler");
    auto mismatch = request; mismatch.cCompiler = configuredHostCompiler;
    const auto wrong = engine.build(mismatch);
    require(!wrong.success() && wrong.execution.tasksRun == 0 && wrong.diagnostic.find("targetTriple") != std::string::npos,
        "declared cross target silently used a host driver");
    request.profile = "debug"; const auto debug = engine.build(request); check(debug);
    require(debug.context.id != first.context.id && machine(debug.emittedArtifacts.front().path) == 183,
        "cross profiles did not receive distinct compatible contexts");
  }
  void host_generator()
  {
    Root root;
    write(root.path / "data/value.txt", "41\n");
    write(root.path / "tool.cpp", R"(#include <fstream>
#ifndef __x86_64__
#error target architecture leaked into a host tool
#endif
#ifndef NDEBUG
#error target profile leaked into a host tool
#endif
#ifndef __EXCEPTIONS
#error target exception requirements leaked into a host tool
#endif
int main(int argc,char**argv){if(argc!=3)return 1;std::ifstream in(argv[1]);int value=0;in>>value;std::ofstream out(argv[2]);out<<"inline constexpr int generated_value="<<value<<";\n";return in&&out?0:2;}
)");
    write(root.path / "unit.c", "#ifndef __aarch64__\n#error wrong C architecture\n#endif\nint unit(void){return 1;}\n");
    write(root.path / "shared.cpp", "#include <value.hpp>\nextern \"C\" int shared(){return generated_value;}\n");
    write(root.path / "main.cpp", "#include <value.hpp>\n#ifndef __aarch64__\n#error wrong C++ architecture\n#endif\nextern \"C\" int unit();extern \"C\" int shared();int main(){return unit()+shared()+generated_value;}\n");
    write(root.path / "vix.toml", R"(format=2
[project]
name="cross-host-generator"
[[generators]]
name="header"
tool={host-target="codegen"}
arguments=["{input:0}","{output:0}"]
inputs=["data/value.txt"]
outputs=["value.hpp"]
when={architecture=["aarch64"]}
[[targets]]
name="codegen"
kind="executable"
host-tool=true
sources=["tool.cpp"]
[[targets]]
name="base"
kind="static"
sources=["unit.c"]
[[targets]]
name="shared"
kind="shared"
sources=["shared.cpp"]
generated-includes=[{generator="header",visibility="private"}]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["base","shared"]}
compile={private={exceptions=false,rtti=false}}
generated-includes=[{generator="header",visibility="private"}]
)");
    NativeBuildRequest request; request.projectRoot = root.path; request.target = "app";
    request.compiler = configuredCrossCxx; request.cCompiler = configuredCrossC;
    request.host.compiler = configuredHostCompiler; request.targetTriple = "aarch64-linux-gnu"; request.profile = "debug";
    request.jobs = 2; select(request, "artifact,link-map");
    Engine engine; const auto first = engine.build(request); check(first);
    require(first.preparation.hostArtifacts.size() == 1 && machine(first.preparation.hostArtifacts.front().path) == 62,
        "generator executable was not built for the x86-64 host");
    require(first.preparation.hostContext && first.preparation.hostContext->id != first.context.id &&
        first.preparation.hostContext->platform != first.context.platform,
        "host and target contexts were conflated");
    for (const auto &artifact : first.plan.artifacts)
    {
      if (artifact.kind == n::TargetKind::static_library)
      { std::ifstream file(artifact.path, std::ios::binary); char magic[8]{}; file.read(magic, 8); require(std::string(magic, 8) == "!<arch>\n", "cross static target did not produce an archive"); }
      else require(machine(artifact.path) == 183, "cross link produced an executable or library for the host");
    }
    const auto platform = n::native_source_platform_from_compiler_target(*request.targetTriple);
    bool foundShared = false;
    for (const auto &artifact : first.plan.artifacts)
      if (artifact.kind == n::TargetKind::shared_library)
      {
        std::string issue;
        const auto metadata = inspect_elf_dynamic(artifact.path, platform, issue);
        require(metadata && metadata->sharedLibrary && metadata->soname == "libshared.so" && metadata->has_search_path("$ORIGIN"),
            "real cross-linked ARM64 ELF runtime metadata was not inspected for its declared target");
        foundShared = true;
      }
    require(foundShared, "cross ELF metadata test did not observe its shared-library artifact");
    const auto warm = engine.build(request); check(warm);
    require(warm.execution.tasksRun == 0 && warm.preparation.execution.tasksRun == 0, "warm cross graph repeated compilation, generation, archiving or linking");
    const auto time = fs::last_write_time(root.path / "data/value.txt");
    write(root.path / "data/value.txt", "42\n"); fs::last_write_time(root.path / "data/value.txt", time);
    const auto updated = engine.build(request); check(updated);
    const auto oldArtifact = std::find_if(first.emittedArtifacts.begin(), first.emittedArtifacts.end(), [](const auto &item) { return item.category == n::NativeArtifactKind::artifact; });
    const auto newArtifact = std::find_if(updated.emittedArtifacts.begin(), updated.emittedArtifacts.end(), [](const auto &item) { return item.category == n::NativeArtifactKind::artifact; });
    require(oldArtifact != first.emittedArtifacts.end() && newArtifact != updated.emittedArtifacts.end() && oldArtifact->contentIdentity != newArtifact->contentIdentity,
        "changed cross inputs did not publish a new linked artifact");
    require(updated.preparation.execution.tasksRun > 0 &&
        std::none_of(updated.preparation.plan.tasks.begin(), updated.preparation.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }) &&
        std::none_of(updated.plan.tasks.begin(), updated.plan.tasks.end(), [](const auto &task) { return task.id.starts_with("compile:base:"); }),
        "cross generator input change rebuilt its host tool or unrelated C object");
    auto invalidHost = request; invalidHost.host.compiler = configuredCrossCxx;
    const auto rejected = engine.build(invalidHost);
    require(!rejected.success() && rejected.diagnostic.find("host tool compiler") != std::string::npos,
        "target compiler was accepted for an executable host tool");
    auto directHost = request; directHost.target = "codegen";
    const auto invalidRole = engine.build(directHost);
    require(!invalidRole.success() && invalidRole.diagnostic.find("host-tool") != std::string::npos,
        "a host tool was built as a target artifact");
    select(request, "disassembly");
    const auto inspected = engine.build(request);
    if (resolve_executable_on_path("llvm-objdump", root.path))
    {
      check(inspected);
      require(inspected.emittedArtifacts.size() == 1 && inspected.emittedArtifacts.front().producer.find("llvm-objdump") != std::string::npos,
          "cross executable disassembly lost inspector provenance");
      std::ifstream report(inspected.emittedArtifacts.front().path);
      const std::string text{std::istreambuf_iterator<char>{report}, {}};
      require(text.find("Disassembly of section") != std::string::npos && text.find("main") != std::string::npos,
          "cross executable inspection did not contain its target instructions");
      const auto inspectedWarm = engine.build(request); check(inspectedWarm);
      require(inspectedWarm.execution.tasksRun == 0, "unchanged cross executable inspection repeated work");
    }
    else require(!inspected.success() && inspected.diagnostic.find("llvm-objdump") != std::string::npos,
        "unavailable cross inspector was silently substituted");
  }
}
int main()
{
  if (!vix::engine::testing::has_tool_configuration({
      {"VIX_ENGINE_TEST_CROSS_CXX", configuredCrossCxx},
      {"VIX_ENGINE_TEST_CROSS_C", configuredCrossC},
      {"VIX_ENGINE_TEST_CROSS_AR", configuredCrossArchiver},
      {"VIX_ENGINE_TEST_HOST", configuredHostCompiler}})) return 77;

  Environment cp("CPATH", ""), ci("C_INCLUDE_PATH", ""), cpp("CPLUS_INCLUDE_PATH", ""), sdk("VIX_SELECTED_SDK_PREFIX", ""),
      cFlags("CFLAGS", ""), cxxFlags("CXXFLAGS", ""), ppFlags("CPPFLAGS", ""), ldFlags("LDFLAGS", ""),
      ar("AR", configuredCrossArchiver);
  c_only(); host_generator();
  std::cout << "native AArch64 cross builds and x86-64 host generators passed; target execution was not requested\n";
}
