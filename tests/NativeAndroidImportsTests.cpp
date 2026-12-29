#include "EnvGuard.hpp"
#include <vix/engine/Engine.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/ElfDynamicInfo.hpp>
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
        const auto candidate = fs::temp_directory_path() / ("vix Android imports " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim Android import fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &path, std::string_view bytes)
  { std::ofstream output(path, std::ios::binary); output << bytes; require(output.good(), "cannot write Android import fixture"); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.output;
    }
    require(result.success(), "Android shared import build failed");
  }
}
int main(int argc, char **argv)
{
  try
  {
    require(argc == 2, "provide an installed Android NDK prebuilt toolchain");
    Root producer, consumer, home;
    tests::EnvGuard selectedHome("HOME"), cpp("CPPFLAGS"), cxx("CXXFLAGS"), c("CFLAGS"), ld("LDFLAGS"), cp("CPATH"), ci("C_INCLUDE_PATH"), cxxi("CPLUS_INCLUDE_PATH"), ar("AR");
    selectedHome.set(home.path.string()); cpp.set(""); cxx.set(""); c.set(""); ld.set(""); cp.set(""); ci.set(""); cxxi.set(""); ar.set((fs::path{argv[1]} / "bin/llvm-ar").string());
    write(producer.path / "vix.toml", "format=2\n[project]\nname='vendor'\n[[targets]]\nname='vendor'\nkind='shared'\nsources=['vendor.cpp']\n");
    write(producer.path / "vendor.cpp", "#include <string>\nvolatile unsigned count=128;extern \"C\" int vendor(){std::string s(count,'x');return int(s.size())-87;}\n");
    NativeBuildRequest request; request.projectRoot = producer.path;
    request.compiler = (fs::path{argv[1]} / "bin/aarch64-linux-android21-clang++").string();
    request.cCompiler = (fs::path{argv[1]} / "bin/aarch64-linux-android21-clang").string();
    request.targetTriple = "aarch64-unknown-linux-android21"; request.profile = "release";
    const auto built = Engine{}.build(request); check(built);
    require(built.plan.artifacts.size() == 1, "NDK producer did not publish its shared library");
    const auto vendor = consumer.path / "vendor.payload", runtime = consumer.path / "runtime.payload";
    fs::copy_file(built.plan.artifacts.front().path, vendor);
    const auto standard = std::find_if(built.plan.toolchainInputs.begin(), built.plan.toolchainInputs.end(), [](const auto &input) { return input.path.filename() == "libc++_shared.so"; });
    require(standard != built.plan.toolchainInputs.end(), "producer lost its selected NDK C++ runtime");
    fs::copy_file(standard->path, runtime);
    const auto vendorHash = sha256_file(vendor), runtimeHash = sha256_file(runtime);
    const std::string contract = R"(format=2
[project]
name="import-consumer"
[[targets]]
name="cpp-runtime"
kind="shared"
artifact="runtime.payload"
runtime={name="libc++_shared.so",system=["libc.so","libm.so","libdl.so"]}
[[targets]]
name="vendor"
kind="shared"
artifact="vendor.payload"
runtime={name="libvendor.so",system=["libc.so","libm.so","libdl.so"]}
uses={public=["cpp-runtime"]}
[[targets]]
name="app"
kind="executable"
sources=["main.c"]
uses={private=["vendor"]}
)";
    write(consumer.path / "vix.toml", contract); write(consumer.path / "main.c", "int vendor(void);int main(void){return vendor()-41;}\n");
    request.projectRoot = consumer.path; request.target = "app";
    const auto first = Engine{}.build(request); check(first);
    const auto app = std::find_if(first.plan.artifacts.begin(), first.plan.artifacts.end(), [](const auto &value) { return value.target == "app"; });
    require(app != first.plan.artifacts.end() && first.plan.runtimeRequirements.size() == 1,
        "Android imported closure lost its consumer or runtime requirement");
    const auto appHash = sha256_file(app->path);
    const auto &closure = first.plan.runtimeRequirements.front();
    require(closure.machinePlatform.operatingSystem == n::NativeOperatingSystem::android &&
        sha256_file(closure.directory / "libvendor.so") == vendorHash && sha256_file(closure.directory / "libc++_shared.so") == runtimeHash,
        "Android runtime publication lost target facts or verified provider bytes");
    const auto warm = Engine{}.build(request); check(warm); require(warm.execution.tasksRun == 0,
        "unchanged Android imports repeated compiler or linker work");
    { std::ofstream append(runtime, std::ios::binary | std::ios::app); append.put('\0'); }
    const auto conflict = Engine{}.build(request);
    require(!conflict.success() && conflict.execution.tasksRun == 0 && conflict.diagnostic.find("conflicts with the selected target toolchain") != std::string::npos &&
        sha256_file(app->path) == appHash, "a competing C++ runtime replaced the target driver's library or the old qualified artifact");
    request.controls.emit = n::parse_native_artifact_selection("object").kinds;
    const auto intermediates = Engine{}.build(request); check(intermediates);
    require(intermediates.plan.runtimeRequirements.empty() && intermediates.emittedArtifacts.size() == 1 &&
        !fs::exists(intermediates.context.backendDir / ".vix-runtime") &&
        std::none_of(intermediates.plan.tasks.begin(), intermediates.plan.tasks.end(), [](const auto &task) {
          return task.kind == BuildTaskKind::Link || task.kind == BuildTaskKind::Archive;
        }), "compiler-only emission inspected or materialized an unused runtime closure");
    request.controls = {};
    fs::copy_file(standard->path, runtime, fs::copy_options::overwrite_existing);
    const auto recovered = Engine{}.build(request); check(recovered); require(recovered.execution.tasksRun == 0, "restored provider contents lost verified reuse");
    auto missing = contract; const auto edge = missing.find("uses={public=[\"cpp-runtime\"]}\n");
    require(edge != std::string::npos, "runtime edge fixture missing"); missing.erase(edge, std::string{"uses={public=[\"cpp-runtime\"]}\n"}.size());
    write(consumer.path / "vix.toml", missing);
    const auto undeclared = Engine{}.build(request);
    require(!undeclared.success() && undeclared.execution.tasksRun == 0 && undeclared.diagnostic.find("absent from the declared runtime closure") != std::string::npos,
        "an imported C++ library hid its runtime dependency");
    write(consumer.path / "vix.toml", contract);
    write(consumer.path / "wrong.c", "int vendor(void){return 41;}\n");
    process::Command incompatible; incompatible.argv = {(fs::path{argv[1]} / "bin/x86_64-linux-android21-clang").string(), "-shared", "-fPIC",
        "-Wl,-soname,libvendor.so", (consumer.path / "wrong.c").string(), "-o", vendor.string()};
    require(process::execute(incompatible).success(), "cannot produce real contradictory Android machine fixture");
    const auto rejected = Engine{}.build(request);
    require(!rejected.success() && rejected.execution.tasksRun == 0 && rejected.diagnostic.find("runtime") != std::string::npos && sha256_file(app->path) == appHash,
        "an x86-64 shared provider was admitted to the Android ARM64 context");
    std::cout << "Android shared imports: C/C++ consumer, transitive explicit runtime, actual target, warm reuse, provider conflict, recovery and missing closure passed; target execution NOT RUN\n";
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
