#include "AndroidQualificationArguments.hpp"
#include "EnvGuard.hpp"
#include "../src/NativeImportedRuntime.hpp"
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
  std::vector<std::string> qualificationArguments;
  std::vector<char *> qualificationArgv;
  if (!vix::engine::testing::bind_android_qualification_arguments(
          argc, argv, qualificationArguments, qualificationArgv)) return 77;

  try
  {
    require(argc == 2, "provide an installed Android NDK prebuilt toolchain");
    Root producer, consumer, home;
    tests::EnvGuard selectedHome("HOME"), cpp("CPPFLAGS"), cxx("CXXFLAGS"), c("CFLAGS"), ld("LDFLAGS"), cp("CPATH"), ci("C_INCLUDE_PATH"), cxxi("CPLUS_INCLUDE_PATH"), ar("AR");
    selectedHome.set(home.path.string()); cpp.set(""); cxx.set(""); c.set(""); ld.set(""); cp.set(""); ci.set(""); cxxi.set(""); ar.set((fs::path{argv[1]} / "bin/llvm-ar").string());
    write(producer.path / "vix.toml", "format=2\n[project]\nname='vendor'\n[[targets]]\nname='vendor'\nkind='shared'\nsources=['vendor.cpp']\n");
    write(producer.path / "vendor.cpp", "#include <string>\nvolatile unsigned count=128;extern \"C\" int vendor(){std::string s(count,'x');return int(s.size())-87;}\n");
    NativeBuildRequest request; request.jobs = 2; request.projectRoot = producer.path;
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
    // A real third-party DSO depends on an Android OS library outside the
    // former hard-coded list. It is not a package or deployable runtime.
    Root osConsumer, mockSdk;
    write(osConsumer.path / "vendor.c", "extern const char* eglQueryString(void*,int);int sdk_vendor(void){return eglQueryString((void*)0,0)!=0;}\n");
    process::Command makeVendor; makeVendor.argv = {request.cCompiler, "-shared", "-fPIC", "-Wl,-soname,libsdkvendor.so",
        (osConsumer.path / "vendor.c").string(), "-lEGL", "-o", (osConsumer.path / "platform.payload").string()};
    require(process::execute(makeVendor).success(), "cannot produce an actual Android EGL-dependent import");
    const std::string osContract = R"(format=2
[project]
name="os-consumer"
[[targets]]
name="vendor"
kind="shared"
artifact="platform.payload"
runtime={name="libsdkvendor.so",system=["libc.so","libm.so","libdl.so","libEGL.so"]}
[[targets]]
name="app"
kind="executable"
sources=["main.c"]
uses={private=["vendor"]}
)";
    write(osConsumer.path / "vix.toml", osContract);
    write(osConsumer.path / "main.c", "int sdk_vendor(void);int main(void){return sdk_vendor();}\n");
    request.projectRoot = osConsumer.path;
    const auto osBuild = Engine{}.build(request); check(osBuild);
    require(osBuild.context.toolchain.observedSysroot && osBuild.context.toolchain.resolvedSysroot,
        "implicit NDK SDK was not observed from the actual driver");
    const auto egl = std::find_if(osBuild.plan.configurationInputs.begin(), osBuild.plan.configurationInputs.end(), [](const auto &input) { return input.path.filename() == "libEGL.so"; });
    require(egl != osBuild.plan.configurationInputs.end() && egl->path.parent_path().filename() == "21" &&
        osBuild.plan.runtimeRequirements.size() == 1 && osBuild.plan.runtimeRequirements.front().names == std::vector<std::string>{"libsdkvendor.so"},
        "Android OS library was not bound to API 21 or was copied as a third-party runtime");
    const auto osWarm = Engine{}.build(request); check(osWarm);
    require(osWarm.execution.tasksRun == 0, "SDK-aware Android OS import lost warm reuse");
    auto archiveContract = osContract; const auto executableKind = archiveContract.find("kind=\"executable\"");
    archiveContract.replace(executableKind, std::string{"kind=\"executable\""}.size(), "kind=\"static\"");
    write(osConsumer.path / "vix.toml", archiveContract);
    const auto archiveOnly = Engine{}.build(request); check(archiveOnly);
    require(archiveOnly.plan.runtimeRequirements.empty() && std::any_of(archiveOnly.plan.artifacts.begin(), archiveOnly.plan.artifacts.end(),
        [](const auto &artifact) { return artifact.target == "app" && artifact.kind == n::TargetKind::static_library; }),
        "archive-only Android consumer required runtime materialization or lost its artifact");
    auto future = osContract; const auto insertion = future.find("\"libEGL.so\"");
    future.insert(insertion, "\"libnativewindow.so\","); write(osConsumer.path / "vix.toml", future);
    const auto unavailable = Engine{}.build(request);
    require(!unavailable.success() && unavailable.execution.tasksRun == 0 && unavailable.diagnostic.find("libnativewindow.so") != std::string::npos &&
        unavailable.diagnostic.find("selected Android SDK/API") != std::string::npos,
        "a library from a later Android API was accepted or failed for an unrelated reason");

    // Exercise admission and publication witnesses against a disposable SDK,
    // without ever mutating the installed NDK or certifying it as a full SDK.
    const auto apiRoot = mockSdk.path / "usr/lib/aarch64-linux-android/21";
    fs::create_directories(apiRoot);
    for (const char *name : {"libc.so", "libm.so", "libdl.so", "libEGL.so"})
      fs::copy_file(egl->path.parent_path() / name, apiRoot / name);
    auto facts = osBuild.context.toolchain; facts.observedSysroot = mockSdk.path; facts.resolvedSysroot = mockSdk.path;
    n::NativeTarget imported; imported.name = "vendor"; imported.kind = n::TargetKind::shared_library; imported.artifact = "platform.payload";
    imported.runtime = n::NativeImportedRuntime{"libsdkvendor.so", {"libc.so", "libm.so", "libdl.so", "libEGL.so"}};
    const std::map<std::string, const n::NativeTarget *> declarations{{"vendor", &imported}};
    const auto platform = n::NativeSourcePlatform{n::NativeOperatingSystem::android, n::NativeArchitecture::aarch64};
    const auto admit = [&](n::NativeBuildPlan &plan) {
      plan.projectRoot = osConsumer.path;
      InputFingerprintSession inputs; auto witnesses = std::make_shared<std::map<fs::path, std::string>>(); plan.compilerObservations = witnesses;
      return n::detail::inspect_imported_runtimes(plan, declarations, {"vendor"}, n::NativeBuildRole::target, inputs, platform, &facts, *witnesses);
    };
    n::NativeBuildPlan accepted;
    require(!admit(accepted).empty() && accepted.valid(), "a compatible explicit SDK stub was rejected");
    fs::copy_file(fs::path{argv[1]} / "sysroot/usr/lib/x86_64-linux-android/21/libEGL.so", apiRoot / "libEGL.so", fs::copy_options::overwrite_existing);
    n::NativeBuildPlan wrongSdk;
    require(admit(wrongSdk).empty() && !wrongSdk.valid() && wrongSdk.issues.front().find("incompatible metadata") != std::string::npos,
        "an x86-64 OS stub was accepted for an ARM64 import");
    std::string sdkDiagnostic;
    require(!n::native_plan_configuration_matches(accepted, sdkDiagnostic), "a mutated SDK stub passed publication observations");
    fs::remove(apiRoot / "libEGL.so"); n::NativeBuildPlan missingSdk;
    require(admit(missingSdk).empty() && !missingSdk.valid() && missingSdk.issues.front().find("selected Android SDK/API") != std::string::npos,
        "missing declared SDK library was not distinguished from an imported runtime");
    std::cout << "Android shared imports: C/C++ consumer, transitive explicit runtime, actual target, warm reuse, provider conflict, recovery and missing closure passed; target execution NOT RUN\n";
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
