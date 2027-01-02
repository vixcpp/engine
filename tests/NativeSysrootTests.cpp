#include "AndroidQualificationArguments.hpp"
#include "EnvGuard.hpp"
#include "../src/CompilerDriverCommand.hpp"
#include "../src/AndroidSdkLayout.hpp"
#include <vix/engine/Engine.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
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
        const auto candidate = fs::temp_directory_path() / fs::path{u8"vix sysroot é "} /
            (std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        fs::create_directories(candidate.parent_path());
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim sysroot fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &path, std::string_view bytes)
  { fs::create_directories(path.parent_path()); std::ofstream out(path, std::ios::binary); out << bytes; require(out.good(), "cannot write sysroot fixture"); }
  void check(const NativeBuildResult &value)
  {
    if (!value.success())
    {
      std::cerr << value.diagnostic << '\n';
      for (const auto &task : value.execution.taskResults) std::cerr << task.taskId << ": " << task.output << '\n';
    }
    require(value.success(), "sysroot build failed");
  }
  fs::path object(const NativeBuildResult &value)
  {
    for (const auto &artifact : value.emittedArtifacts) if (artifact.category == n::NativeArtifactKind::object) return artifact.path;
    throw std::runtime_error("emitted sysroot object missing");
  }
}
int main(int argc, char **argv)
{
  std::vector<std::string> qualificationArguments;
  std::vector<char *> qualificationArgv;
  if (!vix::engine::testing::bind_android_qualification_arguments(
          argc, argv, qualificationArguments, qualificationArgv)) return 77;

  // A real compiler relay deliberately discards only the requested SDK option.
  if (argc > 1 && std::string_view{argv[1]}.starts_with("-"))
  {
    process::Command command; command.argv = {VIX_ENGINE_TEST_COMPILER};
    for (int i = 1; i < argc; ++i) if (!std::string_view{argv[i]}.starts_with("--sysroot=")) command.argv.emplace_back(argv[i]);
    const std::string input{std::istreambuf_iterator<char>{std::cin}, {}};
    process::ObservationOptions options; options.standardInput = input;
    const auto result = process::observe(command, options);
    std::cout << result.stdoutEvidence; std::cerr << result.stderrEvidence;
    return result.exitCode;
  }
  try
  {
    const auto rootFrom = [](std::string_view text) { return detail::compiler_driver_sysroot(text); };
    require(rootFrom(" clang -cc1 -E -isysroot \"/SDK with spaces\" -x c -\n") == fs::path{"/SDK with spaces"}, "Clang SDK root was not observed");
    require(rootFrom(" /tools/cc1plus -E -isysroot /sdk -\n") == fs::path{"/sdk"}, "GCC SDK root was not observed");
    require(!rootFrom(" /include/cc1\n") && !rootFrom(" clang -cc1 -isysroot /one\n clang -cc1 -isysroot /two\n"), "noncommands or contradictory SDK roots became evidence");
    const auto android = n::detail::android_sdk_layout("armv7a-unknown-linux-android21");
    require(android && android->api == 21 && android->libraryTriple == "arm-linux-androideabi", "Android ABI/API layout was not interpreted");
    for (const auto *invalid : {"x86_64-linux-gnu", "aarch64-linux-android", "aarch64-linux-android0", "aarch64-linux-android99999999999999", "aarch64-linux-android21-extra"})
      require(!n::detail::android_sdk_layout(invalid), "unknown or malformed Android SDK API became a layout");
    const std::vector<std::string> sdkCommand{"ld.lld", "-L/sdk/usr/lib/aarch64-linux-android/21", "-L/sdk/usr/lib/aarch64-linux-android", "-L/sdk/usr/lib", "/sdk/usr/lib/aarch64-linux-android/21/crtbegin_dynamic.o", "/sdk/usr/lib/aarch64-linux-android/21/crtend_android.o"};
    const auto arm64 = n::detail::android_sdk_layout("aarch64-linux-android21");
    require(arm64 && n::detail::android_sdk_root_from_link_command(sdkCommand, *arm64) == fs::path{"/sdk"}, "coherent Android driver SDK tuple was lost");
    auto partialSdk = sdkCommand; partialSdk.pop_back();
    require(!n::detail::android_sdk_root_from_link_command(partialSdk, *arm64), "a partial SDK directory hint became observed SDK provenance");
    Root root, home, sdkOwner;
    tests::EnvGuard selectedHome("HOME"), cpp("CPPFLAGS"), cxx("CXXFLAGS"), c("CFLAGS"), ld("LDFLAGS"), cp("CPATH"), ci("C_INCLUDE_PATH"), cxxi("CPLUS_INCLUDE_PATH");
    selectedHome.set(home.path.string()); cpp.set(""); cxx.set(""); c.set(""); ld.set(""); cp.set(""); ci.set(""); cxxi.set("");
    write(root.path / "vix.toml", "format=2\n[project]\nname=\"sdk\"\n[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\n");
    write(root.path / "main.cpp", "#include <string>\nint main(){return std::string{\"sdk\"}.size()==3?0:1;}\n");
    NativeBuildRequest request; request.jobs = 2; request.projectRoot = root.path; request.compiler = VIX_ENGINE_TEST_COMPILER;
    request.sysroot = "/";
    const auto host = Engine{}.build(request); check(host);
    require(host.context.toolchain.sysroot == "/" && host.context.toolchain.observedSysroot == fs::path{"/"} && host.context.toolchain.resolvedSysroot == fs::path{"/"}, "declared and observed host SDK facts missing");
    require(std::any_of(host.plan.toolchainInputs.begin(), host.plan.toolchainInputs.end(), [](const auto &file) { return file.path.filename() == "libc.so.6"; }),
        "explicit Linux SDK did not bind its selected runtime to artifact publication");
    process::Command run; run.argv = {host.plan.artifacts.front().path.string()}; require(process::execute(run).success(), "host SDK executable failed");
    const auto warm = Engine{}.build(request); check(warm); require(warm.execution.tasksRun == 0, "unchanged explicit SDK repeated work");
    request.sysroot.clear(); const auto implicit = Engine{}.build(request); check(implicit);
    require(implicit.context.id != host.context.id, "explicit SDK selection collided with inherited context");
    request.sysroot = root.path / "missing SDK";
    const auto absent = Engine{}.build(request);
    require(!absent.success() && absent.execution.tasksRun == 0 && absent.diagnostic.find("sysroot") != std::string::npos, "missing SDK became a success");
    request.sysroot = "/"; request.compiler = fs::canonical(argv[0]).string();
    const auto ignored = Engine{}.build(request);
    require(!ignored.success() && ignored.execution.tasksRun == 0 && ignored.diagnostic.find("sysroot") != std::string::npos, "compiler relay ignoring requested SDK was accepted");
    if (argc == 2)
    {
      const fs::path ndk{argv[1]};
      for (const auto *prefix : {"aarch64-linux-android21", "armv7a-linux-androideabi21", "i686-linux-android21", "x86_64-linux-android21"})
      {
        const auto facts = n::native_toolchain_identity(root.path, (ndk / "bin" / (std::string{prefix} + "-clang")).string(), nullptr, n::NativeLanguage::c);
        require(facts.compilerFamily == "clang" && facts.resolvedSysroot == fs::canonical(ndk / "sysroot"), "actual Android ABI driver did not report a coherent installed SDK");
      }

      const auto sdk = sdkOwner.path / "target SDK", other = sdkOwner.path / "other SDK", alias = sdkOwner.path / "SDK alias";
      write(sdk / "usr/include/value.h", "#define VALUE 41\n"); write(other / "usr/include/value.h", "#define VALUE 99\n");
      fs::create_directory_symlink(sdk, alias);
      write(root.path / "vix.toml", R"(format=2
[project]
name="sdk"
[[generators]]
name="generated"
tool={host-target="codegen"}
arguments=["{output:0}"]
outputs=["generated.h"]
[[targets]]
name="codegen"
kind="executable"
host-tool=true
sources=["codegen.cpp"]
[[targets]]
name="library"
kind="static"
sources=["value.c"]
generated-includes=[{generator="generated",visibility="private"}]
)");
      write(root.path / "codegen.cpp", "#include <fstream>\nint main(int argc,char**argv){if(argc!=2)return 1;std::ofstream out(argv[1]);out<<\"#define EXTRA 1\\n\";return out?0:1;}\n");
      write(root.path / "value.c", "#include <value.h>\n#include \"generated.h\"\nint value(void){return VALUE+EXTRA;}\n");
      request.compiler.clear(); request.cCompiler = (ndk / "bin/aarch64-linux-android21-clang").string();
      request.host.compiler = VIX_ENGINE_TEST_COMPILER; request.host.sysroot = "/"; request.target = "library"; request.targetTriple = "aarch64-unknown-linux-android21";
      request.sysroot = alias; request.controls.emit = std::vector<n::NativeArtifactKind>{n::NativeArtifactKind::object};
      const auto first = Engine{}.build(request); check(first); const auto original = sha256_file(object(first));
      require(first.preparation.hostContext && first.preparation.hostContext->toolchain.sysroot == fs::path{"/"} && first.context.toolchain.resolvedSysroot == sdk, "target SDK leaked into host generator or alias was not resolved");
      const auto machine = n::inspect_native_artifact(object(first));
      require(machine.valid() && n::native_artifact_target_issue(machine, n::native_source_platform_from_compiler_target(*request.targetTriple), false).empty(), "SDK fixture produced the wrong architecture");
      const auto targetWarm = Engine{}.build(request); check(targetWarm);
      require(targetWarm.execution.tasksRun == 0 && targetWarm.preparation.execution.tasksRun == 0, "unchanged target SDK rebuilt host tool or target");
      const auto date = fs::last_write_time(sdk / "usr/include/value.h");
      write(sdk / "usr/include/value.h", "#define VALUE 42\n"); fs::last_write_time(sdk / "usr/include/value.h", date);
      const auto changed = Engine{}.build(request); check(changed); require(sha256_file(object(changed)) != original, "same-sized restored-date SDK header did not invalidate object");
      write(sdk / "usr/include/value.h", "#define VALUE 41\n"); fs::last_write_time(sdk / "usr/include/value.h", date);
      const auto restored = Engine{}.build(request); check(restored);
      require(sha256_file(object(restored)) == original && restored.execution.tasksRun == 0, "SDK header A/B/A did not restore cached object");
      fs::remove(alias); fs::create_directory_symlink(other, alias);
      const auto rebound = Engine{}.build(request); check(rebound);
      require(rebound.context.id != first.context.id && sha256_file(object(rebound)) != original, "SDK alias replacement reused stale context or object");
      require(rebound.preparation.hostContext->id == first.preparation.hostContext->id &&
          std::none_of(rebound.preparation.plan.tasks.begin(), rebound.preparation.plan.tasks.end(), [](const auto &task) { return task.id.starts_with("host:"); }), "target SDK change rebuilt independent host generator");
    }
    std::cout << "sysroot evidence, host linkage, admission, ignored override, incremental SDK inputs and host isolation passed\n";
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
