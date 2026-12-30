#include "AndroidQualificationArguments.hpp"
#include "EnvGuard.hpp"
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/ElfDynamicInfo.hpp>
#include <vix/engine/ContentHash.hpp>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace n = vix::engine::native;
namespace
{
  void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix Android native " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim Android native fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &path, std::string_view bytes)
  { std::ofstream output(path, std::ios::binary); output << bytes; require(output.good(), "cannot write Android fixture"); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.taskId << ": " << task.output << '\n';
    }
    require(result.success(), "Android build failed");
  }
  fs::path artifact(const NativeBuildResult &result, std::string_view name)
  {
    const auto found = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(), [&](const auto &item) { return item.target == name; });
    require(found != result.plan.artifacts.end(), "Android target artifact is missing"); return found->path;
  }
}
int main(int argc, char **argv)
{
  std::vector<std::string> qualificationArguments;
  std::vector<char *> qualificationArgv;
  if (!vix::engine::testing::bind_android_qualification_arguments(
          argc, argv, qualificationArguments, qualificationArgv)) return 77;

  try
  {
    require(argc == 3 || (argc == 4 && std::string_view{argv[3]} == "--ipo"), "provide an installed NDK prebuilt toolchain directory and compiler prefix, optionally --ipo");
    const bool ipo = argc == 4;
    Root root, home;
    tests::EnvGuard selectedHome("HOME"), cpp("CPPFLAGS"), cxx("CXXFLAGS"), c("CFLAGS"), ld("LDFLAGS"), cp("CPATH"), ci("C_INCLUDE_PATH"), cxxi("CPLUS_INCLUDE_PATH"), ar("AR");
    selectedHome.set(home.path.string()); cpp.set(""); cxx.set(""); c.set(""); ld.set(""); cp.set(""); ci.set(""); cxxi.set(""); ar.set((fs::path{argv[1]} / "bin/llvm-ar").string());
    const auto compiler = fs::path{argv[1]} / "bin" / (std::string{argv[2]} + "-clang++");
    const auto cCompiler = fs::path{argv[1]} / "bin" / (std::string{argv[2]} + "-clang");
    process::Command query; query.argv = {compiler.string(), "-dumpmachine"};
    const auto target = process::execute(query); require(target.success(), "NDK target compiler is unavailable");
    std::string triple = target.output; while (!triple.empty() && (triple.back() == '\r' || triple.back() == '\n')) triple.pop_back();
    const auto platform = n::native_source_platform_from_compiler_target(triple);
    require(platform.operatingSystem == n::NativeOperatingSystem::android && platform.architecture,
        "NDK driver does not report a recognized Android target");
    std::string manifest = R"(format=2
[project]
name="android-native"
[[targets]]
name="base"
kind="static"
sources=["base.c"]
[[targets]]
name="middle"
kind="static"
sources=["middle.cpp"]
uses={public=["base"]}
[[targets]]
name="dynamic"
kind="shared"
sources=["shared.cpp"]
uses={private=["middle"]}
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["dynamic"]}
)";
    if (ipo)
      for (std::size_t offset = 0; (offset = manifest.find("kind=\"static\"", offset)) != std::string::npos;)
      {
        const auto position = offset + std::string_view{"kind=\"static\""}.size();
        manifest.insert(position, "\ninterprocedural-optimization=true"); offset = position + 1;
      }
    write(root.path / "vix.toml", manifest);
    write(root.path / "value.h", "#define VALUE 41\n");
    write(root.path / "base.c", "#include \"value.h\"\nint base(void){return VALUE;}\n");
    write(root.path / "middle.cpp", "#include <string>\nextern \"C\" int base(void);int middle(){std::string s=\"x\";return base()+int(s.size());}\n");
    write(root.path / "shared.cpp", "int middle();extern \"C\" int shared_value(){return middle();}\n");
    write(root.path / "main.cpp", "extern \"C\" int shared_value();int main(){return shared_value()-42;}\n");
    NativeBuildRequest request; request.projectRoot = root.path; request.compiler = compiler.string(); request.cCompiler = cCompiler.string();
    request.targetTriple = triple; request.target = "app"; request.profile = "release"; request.jobs = 2;
    const auto initial = Engine{}.build(request); check(initial);
    require(initial.context.toolchain.cxxStandardLibrary == "libc++", "Android standard library facts were not observed");
    for (const auto &item : initial.plan.artifacts)
    {
      process::Command inspect; inspect.argv = {(fs::path{argv[1]} / "bin/llvm-readelf").string(), "-h", item.path.string()};
      const auto headers = process::execute(inspect);
      const auto expectedMachine = platform.architecture == n::NativeArchitecture::aarch64 ? "AArch64" :
          platform.architecture == n::NativeArchitecture::arm32 ? "ARM" :
          platform.architecture == n::NativeArchitecture::x86_32 ? "Intel 80386" : "Advanced Micro Devices X86-64";
      if (!ipo || item.kind != n::TargetKind::static_library)
        require(headers.success() && headers.output.find(expectedMachine) != std::string::npos,
            "independent NDK reader did not observe the declared machine architecture");
      const auto machine = n::inspect_native_artifact(item.path);
      require(machine.valid() && !machine.machines.empty() && n::native_artifact_target_issue(machine, platform, item.kind == n::TargetKind::static_library).empty(),
          "published Android artifact has the wrong machine format or architecture");
      if (ipo && item.kind == n::TargetKind::static_library)
        require(machine.archive && !machine.machineEvidenceComplete && std::all_of(machine.machines.begin(), machine.machines.end(), [](const auto &member) {
          return member.format == n::NativeObjectFormat::llvm_bitcode;
        }), "Android IPO archive did not retain LLVM bitcode members");
    }
    require(initial.plan.artifacts.size() == 4, "transitive Android C/C++ graph was not built");
    if (ipo)
    {
      require(std::count_if(initial.plan.tasks.begin(), initial.plan.tasks.end(), [](const auto &task) {
        return task.kind == BuildTaskKind::Compile && std::find(task.command.begin(), task.command.end(), "-flto") != task.command.end();
      }) == 2, "Android IPO policy was not applied to both C and C++ static producers");
      require(std::any_of(initial.plan.tasks.begin(), initial.plan.tasks.end(), [](const auto &task) {
        return task.id == "link:dynamic" && std::find(task.command.begin(), task.command.end(), "-flto") != task.command.end();
      }), "Android transitive LTO archive requirements were lost at the shared-library link");
      require(std::any_of(initial.plan.toolchainInputs.begin(), initial.plan.toolchainInputs.end(), [](const auto &input) {
        return input.path.filename() == "llvm-ar";
      }), "Android LTO archiver identity was not bound to publication");
    }
    const auto app = artifact(initial, "app"), dynamic = artifact(initial, "dynamic");
    const auto oldApp = sha256_file(app), oldDynamic = sha256_file(dynamic);
    std::string diagnostic; const auto actualDynamic = inspect_elf_dynamic(dynamic, platform, diagnostic);
    const auto actualApp = inspect_elf_dynamic(app, platform, diagnostic);
    require(actualDynamic && actualDynamic->sharedLibrary && actualDynamic->soname == "libdynamic.so" &&
        actualApp && !actualApp->sharedLibrary && actualApp->needs_library("libdynamic.so") &&
        !actualApp->needs_library("libc.so.6") && !actualDynamic->needs_library("libstdc++.so.6"),
        "Android dynamic metadata lost SONAME/dependency facts or linked host runtime names");
    require(std::any_of(initial.plan.toolchainInputs.begin(), initial.plan.toolchainInputs.end(), [](const auto &input) { return input.path.filename() == "crtbegin_dynamic.o"; }) &&
        std::any_of(initial.plan.toolchainInputs.begin(), initial.plan.toolchainInputs.end(), [](const auto &input) { return input.path.filename() == "libc++_shared.so"; }),
        "selected Android CRT and C++ runtime inputs were not bound to publication");
    const auto warm = Engine{}.build(request); check(warm); require(warm.execution.tasksRun == 0, "unchanged Android build repeated compilation, linkage or archivage");
    const auto date = fs::last_write_time(root.path / "value.h");
    write(root.path / "value.h", "#define VALUE 42\n"); fs::last_write_time(root.path / "value.h", date);
    const auto changed = Engine{}.build(request); check(changed);
    require(sha256_file(dynamic) != oldDynamic && sha256_file(app) == oldApp,
        "Android shared-library content did not change or consumer bytes unexpectedly changed");
    write(root.path / "value.h", "#define VALUE 41\n"); fs::last_write_time(root.path / "value.h", date);
    const auto restored = Engine{}.build(request); check(restored);
    require(sha256_file(dynamic) == oldDynamic && std::none_of(restored.plan.tasks.begin(), restored.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }),
        "Android A/B/A object restoration left an obsolete linked library or recompiled cached inputs");
    request.profile = "debug"; const auto debug = Engine{}.build(request); check(debug);
    const auto debugWarm = Engine{}.build(request); check(debugWarm);
    require(debug.context.id != initial.context.id && debugWarm.execution.tasksRun == 0,
        "Android profile contexts collided or did not retain warm reuse");
    request.profile = "release"; const auto releaseAgain = Engine{}.build(request); check(releaseAgain);
    require(releaseAgain.execution.tasksRun == 0, "Android Release context was lost after Debug");
    request.targetTriple = "x86_64-unknown-linux-gnu";
    const auto mismatch = Engine{}.build(request); require(!mismatch.success() && mismatch.execution.tasksRun == 0 &&
        mismatch.diagnostic.find("targetTriple") != std::string::npos, "a mismatched target request became a false success");
    std::cout << triple << (ipo ? " IPO/LTO" : "") << ": real Android executable, static/shared libraries, mixed C/C++, transitive closure, A/B/A and profile reuse passed; target execution NOT RUN\n";
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
