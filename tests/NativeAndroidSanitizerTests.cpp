#include "AndroidQualificationArguments.hpp"
#include "EnvGuard.hpp"
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/ElfDynamicInfo.hpp>
#include <vix/engine/ContentHash.hpp>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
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
        const auto candidate = fs::temp_directory_path() / ("vix Android sanitizer " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim isolated Android sanitizer fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  void write(const fs::path &path, std::string_view text)
  { std::ofstream output(path, std::ios::binary); output << text; require(output.good(), "cannot write Android sanitizer fixture"); }
  std::string read(const fs::path &path)
  { std::ifstream input(path, std::ios::binary); require(input.good(), "cannot read Android sanitizer fixture"); return {std::istreambuf_iterator<char>{input}, {}}; }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.taskId << ": " << task.output << '\n';
    }
    require(result.success(), "native Android sanitizer build failed");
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
    const auto self = fs::absolute(argv[0]);
    if (self.filename() == "selected-cxx" || self.filename() == "selected-cc")
    {
      const auto directory = self.parent_path();
      process::Command command; command.argv = {read(directory / (self.filename() == "selected-cc" ? "cc" : "cxx")),
          "-resource-dir=" + (directory / "resource").string()};
      for (int index = 1; index < argc; ++index) command.argv.emplace_back(argv[index]);
      command.mergeStdErr = false;
      process::ObservationOptions options; options.standardInput = std::string_view{}; options.retainedBytes = 1024 * 1024;
      options.timeout = std::chrono::seconds{20}; options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
      const auto result = process::observe(command, options);
      std::cout << result.stdoutEvidence; std::cerr << result.stderrEvidence;
      return result.started && result.captureComplete && result.evidenceComplete && result.inputComplete &&
          !result.interrupted && !result.timedOut && result.errorMessage.empty() ? result.exitCode : 127;
    }
    require(argc == 4 || (argc == 5 && std::string_view{argv[4]} == "--expect-unsupported"),
        "provide an installed NDK toolchain, compiler prefix and sanitizer mode, optionally --expect-unsupported");
    const bool expectUnsupported = argc == 5;
    const auto mode = parse_sanitizer_mode(argv[3]); require(mode && *mode != SanitizerMode::None, "provide a supported sanitizer mode");
    const auto ndk = fs::canonical(argv[1]); const std::string prefix{argv[2]};
    Root root, tools, home;
    tests::EnvGuard selectedHome("HOME"), cpp("CPPFLAGS"), cxx("CXXFLAGS"), c("CFLAGS"), ld("LDFLAGS"),
        cp("CPATH"), ci("C_INCLUDE_PATH"), cxxi("CPLUS_INCLUDE_PATH"), ar("AR");
    selectedHome.set(home.path.string()); cpp.set(""); cxx.set(""); c.set(""); ld.set(""); cp.set(""); ci.set(""); cxxi.set("");
    ar.set((ndk / "bin/llvm-ar").string());
    process::Command query; query.argv = {(ndk / "bin" / (prefix + "-clang++")).string(), "-print-resource-dir"};
    const auto resource = process::execute(query); require(resource.success(), "cannot observe installed NDK resource directory");
    auto resourceName = resource.output; while (!resourceName.empty() && (resourceName.back() == '\n' || resourceName.back() == '\r')) resourceName.pop_back();
    const auto originalResource = fs::canonical(resourceName), ownedResource = tools.path / "resource";
    fs::create_directory(ownedResource);
    fs::create_directory_symlink(originalResource / "include", ownedResource / "include");
    fs::create_directories(ownedResource / "lib/linux");
    // Only runtime files for this ABI are copied into an operation-owned
    // resource directory. Never mutate an installed NDK or its symlink targets.
    const auto architecture = prefix.starts_with("aarch64-") ? "aarch64" : prefix.starts_with("armv7a-") ? "arm" :
        prefix.starts_with("x86_64-") ? "x86_64" : prefix.starts_with("i686-") ? "i686" : "unknown";
    require(std::string_view{architecture} != "unknown", "unsupported Android fixture ABI");
    const auto runtimeFamily = *mode == SanitizerMode::Thread ? "tsan" : *mode == SanitizerMode::Undefined ? "ubsan_standalone" : "asan";
    const auto runtimeName = std::string{"libclang_rt."} + runtimeFamily + "-" + architecture + "-android.so";
    for (const auto &entry : fs::directory_iterator(originalResource / "lib/linux"))
      if (entry.is_directory())
        fs::create_directory_symlink(entry.path(), ownedResource / "lib/linux" / entry.path().filename());
      else if (entry.is_regular_file() && entry.path().filename().string().find(std::string{"-"} + architecture + "-android.") != std::string::npos)
      {
        const auto destination = ownedResource / "lib/linux" / entry.path().filename();
        if (entry.path().filename() == runtimeName) fs::copy_file(entry.path(), destination);
        else fs::create_symlink(entry.path(), destination);
      }
    for (const auto *name : {"selected-cxx", "selected-cc"}) fs::copy_file(self, tools.path / name);
    write(tools.path / "cxx", (ndk / "bin" / (prefix + "-clang++")).string());
    write(tools.path / "cc", (ndk / "bin" / (prefix + "-clang")).string());
    write(root.path / "vix.toml", "format=2\n[project]\nname=\"android-instrumented\"\n"
        "[[targets]]\nname=\"core\"\nkind=\"static\"\nsources=[\"core.c\"]\n"
        "[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\nuses={private=[\"core\"]}\n");
    write(root.path / "value.h", "#define VALUE 41\n");
    write(root.path / "core.c", "#include \"value.h\"\nint value(void){return VALUE;}\n");
    write(root.path / "main.cpp", "#include <string>\nextern \"C\" int value(void);int main(){std::string s=\"x\";return value()+int(s.size());}\n");
    query.argv = {(ndk / "bin" / (prefix + "-clang++")).string(), "-dumpmachine"};
    const auto target = process::execute(query); require(target.success(), "cannot observe NDK target");
    auto triple = target.output; while (!triple.empty() && (triple.back() == '\r' || triple.back() == '\n')) triple.pop_back();
    NativeBuildRequest request; request.projectRoot = root.path; request.compiler = (tools.path / "selected-cxx").string();
    request.cCompiler = (tools.path / "selected-cc").string(); request.targetTriple = triple;
    request.target = "app"; request.profile = "release"; request.diagnosticMode = *mode; request.jobs = 2;
    const auto initial = Engine{}.build(request);
    if (expectUnsupported)
    {
      require(*mode == SanitizerMode::Thread && !initial.success() && initial.execution.tasksRun == 0 &&
          initial.diagnostic.find("ThreadSanitizer") != std::string::npos &&
          (initial.diagnostic.find("API 24") != std::string::npos || initial.diagnostic.find("AArch64 or x86-64") != std::string::npos),
          "unsupported Android TSan did not fail before native execution for the expected architecture/API reason");
      std::cout << "PASS explicit Android TSan architecture/API rejection: " << triple << '\n';
      return 0;
    }
    check(initial);
    const auto artifact = std::find_if(initial.plan.artifacts.begin(), initial.plan.artifacts.end(), [](const auto &file) { return file.target == "app"; });
    require(artifact != initial.plan.artifacts.end(), "instrumented executable was not published");
    const auto binary = artifact->path; const auto original = sha256_file(binary);
    const auto platform = n::native_source_platform_from_compiler_target(triple);
    require(n::native_artifact_target_issue(n::inspect_native_artifact(binary), platform).empty(), "sanitizer executable has the wrong target architecture");
    const auto runtime = ownedResource / "lib/linux" / runtimeName;
    require(std::any_of(initial.plan.toolchainInputs.begin(), initial.plan.toolchainInputs.end(), [&](const auto &input) { return input.path == runtime; }),
        "actual selected sanitizer runtime was absent from the verified toolchain inputs");
    std::string issue; const auto dynamic = inspect_elf_dynamic(binary, platform, issue);
    require(dynamic && std::find(dynamic->needed.begin(), dynamic->needed.end(), runtime.filename().string()) != dynamic->needed.end(),
        "instrumented ELF did not reference the selected Android sanitizer runtime");
    const auto warm = Engine{}.build(request); check(warm); require(warm.execution.tasksRun == 0, "unchanged sanitizer build repeated native work");
    const auto timestamp = fs::last_write_time(root.path / "value.h");
    write(root.path / "value.h", "#define VALUE 42\n"); fs::last_write_time(root.path / "value.h", timestamp);
    const auto changed = Engine{}.build(request); check(changed); require(sha256_file(binary) != original, "instrumented header mutation did not relink");
    write(root.path / "value.h", "#define VALUE 41\n"); fs::last_write_time(root.path / "value.h", timestamp);
    const auto restored = Engine{}.build(request); check(restored); require(sha256_file(binary) == original, "instrumented cached A-B-A inputs left a stale executable");
    const auto runtimeBytes = read(runtime); const auto runtimeTime = fs::last_write_time(runtime);
    auto incompatible = runtimeBytes; require(incompatible.size() > 19, "sanitizer runtime ELF header is missing"); incompatible[18] ^= 0x40;
    write(runtime, incompatible); fs::last_write_time(runtime, runtimeTime);
    const auto rejected = Engine{}.build(request);
    require(!rejected.success() && rejected.execution.tasksRun == 0 && rejected.diagnostic.find("incompatible") != std::string::npos && sha256_file(binary) == original,
        "incompatible runtime bytes were certified or damaged the previous executable");
    write(runtime, runtimeBytes); fs::last_write_time(runtime, runtimeTime);
    const auto recovered = Engine{}.build(request); check(recovered); require(sha256_file(binary) == original, "runtime restoration did not recover safely");
    std::cout << "PASS Android " << triple << ' ' << sanitizer_mode_name(*mode) << "; actual ELF/runtime inputs verified; target execution NOT RUN\n";
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
