#include "EnvGuard.hpp"
#include "../src/NativeLtoTools.hpp"
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/Engine.hpp>
#include <vix/engine/ExecutableLookup.hpp>
#include <chrono>
#include <atomic>
#include <bit>
#include <climits>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
namespace fs = std::filesystem;
namespace n = vix::engine::native;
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
        const auto candidate = fs::temp_directory_path() / ("vix toolchain probe " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot create isolated toolchain probe fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  std::string read(const fs::path &path)
  { std::ifstream in(path, std::ios::binary); return {std::istreambuf_iterator<char>{in}, {}}; }
}
int main(int argc, char **argv)
{
  if (argc > 1)
  {
    for (int index = 1; index < argc; ++index)
      if (std::string_view{argv[index]} == "-###")
      {
        const auto self = fs::absolute(argv[0]);
        if (read(self.parent_path() / "mode") == "driver-failure")
        {
          std::cerr << "fixture driver rejected its SDK\n" << std::string(8192, 'x');
          return 23;
        }
        auto frontend = read(self.parent_path() / "frontend-selection");
        if (frontend.empty()) frontend = self.string();
        const auto configuration = read(self.parent_path() / "configuration-selection");
        if (!configuration.empty()) std::cerr << "Configuration file: " << configuration << '\n';
        const auto quote = [](std::string_view value) {
          std::string result{"\""};
          for (const char byte : value) { if (byte == '\\' || byte == '"') result += '\\'; result += byte; }
          return result + '"';
        };
        std::cerr << " " << quote(frontend) << " \"-cc1\" \"-emit-obj\"\n";
        const auto assembler = read(self.parent_path() / "assembler-selection");
        bool object = false;
        for (int argument = 1; argument < argc; ++argument)
          object = object || std::string_view{argv[argument]} == "-c";
        if (object && !assembler.empty()) std::cerr << " " << quote(assembler) << " \"-o\" \"probe.o\"\n";
        return 0;
      }
    const auto mode = read(fs::path{argv[0]}.parent_path() / "mode");
    if (mode == "cancel-c-probe")
    {
      { std::ofstream entered(fs::absolute(argv[0]).parent_path() / "c-probe-entered"); entered << "entered"; }
      std::this_thread::sleep_for(std::chrono::seconds{3});
    }
    if (mode == "timeout") std::this_thread::sleep_for(std::chrono::seconds{3});
    if (mode == "replace")
    {
      const auto compiler = fs::absolute(argv[0]);
      const auto replacement = compiler.parent_path() / "replacement";
      fs::copy_file(compiler, replacement);
      { std::ofstream tail(replacement, std::ios::binary | std::ios::app); tail.put('x'); }
      fs::last_write_time(replacement, fs::last_write_time(compiler));
      fs::rename(replacement, compiler);
      fs::remove(compiler.parent_path() / "mode");
    }
    std::string arguments;
    for (int index = 1; index < argc; ++index) arguments += std::string{argv[index]} + '\n';
    const std::string input{std::istreambuf_iterator<char>{std::cin}, {}};
    std::ofstream record(fs::path{argv[0]}.parent_path() / "probe-record", std::ios::binary | std::ios::app);
    record << fs::current_path().generic_string() << '\n' << input.size() << '\n' << arguments;
    record.close();
    if (mode == "mutate-input")
    {
      const auto dependency = fs::absolute(argv[0]).parent_path() / "probe-input";
      const auto bytes = read(dependency);
      std::ofstream changed(dependency); changed << bytes << 'x';
    }
    if (mode == "rebind-input")
    {
      const auto parent = fs::absolute(argv[0]).parent_path() / "sdk-view";
      const auto original = fs::read_symlink(parent / "alias");
      fs::remove(parent / "alias"); fs::create_directory_symlink("other", parent / "alias");
      if (read(parent / "alias/headers/probe-input") != "transient") return 19;
      fs::remove(parent / "alias"); fs::create_directory_symlink(original, parent / "alias");
    }
    if (mode == "rebind-working-directory")
    {
      const auto alias = fs::path{read(fs::absolute(argv[0]).parent_path() / "working-alias")};
      const auto original = fs::read_symlink(alias);
      fs::remove(alias); fs::create_directory_symlink("missing-transient-working-directory", alias);
      fs::remove(alias); fs::create_directory_symlink(original, alias);
    }
    for (int index = 1; index + 1 < argc; ++index)
      if (std::string_view{argv[index]} == "-MF" && mode != "missing-report")
      {
        std::ofstream report(argv[index + 1]);
        report << "vix-toolchain-probe: ";
        const auto file = fs::absolute(argv[0]).parent_path() / (mode == "rebind-input" ? "sdk-view/alias/headers/probe-input" : "probe-input");
        for (const auto c : file.generic_string())
        { if (c == '$') report << '$'; else if (c == ' ' || c == '#' || c == ':' || c == '\\') report << '\\'; report << c; }
        report << '\n';
      }
    std::cout << "clang version 17.0.0\nTarget: x86_64-unknown-linux-gnu\n"
                 "#define __GLIBCXX__ 20260101\n#define _GLIBCXX_USE_CXX11_ABI ";
    std::cout << (mode == "platform-environment" && n::native_environment_value(nullptr, "DEVELOPER_DIR") == "sdk-b" ? 0 : 1) << '\n';
    std::cout << "#define __SIZEOF_POINTER__ " << (mode == "layout-mismatch" ? (sizeof(void *) == 8 ? 4 : 8) : sizeof(void *))
              << "\n#define __SIZEOF_LONG__ " << sizeof(long) << "\n#define __CHAR_BIT__ " << CHAR_BIT
              << "\n#define __BYTE_ORDER__ " << (std::endian::native == std::endian::little ? "__ORDER_LITTLE_ENDIAN__" : "__ORDER_BIG_ENDIAN__") << '\n';
    if (mode == "layout-malformed") std::cout << "#define __SIZEOF_POINTER__ 9999999999999999999999999999\n";
    const auto includeRoot = mode == "relative-search" ? fs::path{"."} :
        fs::absolute(argv[0]).parent_path() / (mode == "rebind-input" ? "sdk-view/alias/headers" : ".");
    std::cerr << "#include <...> search starts here:\n " << includeRoot.generic_string()
              << "\nEnd of search list.\n";

    return 0;
  }
  Root tools, project, state;
  std::vector<std::unique_ptr<vix::engine::tests::EnvGuard>> environment;
  for (const auto *name : {"CXXFLAGS", "CFLAGS", "CPPFLAGS", "LDFLAGS", "CPATH", "CPLUS_INCLUDE_PATH", "C_INCLUDE_PATH",
      "LIBRARY_PATH", "COMPILER_PATH", "GCC_EXEC_PREFIX", "AR"})
  {
    auto guard = std::make_unique<vix::engine::tests::EnvGuard>(name); guard->unset(); environment.push_back(std::move(guard));
  }
  vix::engine::tests::EnvGuard home("HOME"); home.set((project.path / "owned home").string());
  const auto compiler = tools.path / "compiler with spaces";
  fs::copy_file(fs::absolute(argv[0]), compiler);
  { std::ofstream input(tools.path / "probe-input"); input << "compiler-owned probe input\n"; }
  fs::create_directories(tools.path / "sdk-view/original/headers");
  fs::create_directories(tools.path / "sdk-view/other/headers");
  { std::ofstream input(tools.path / "sdk-view/original/headers/probe-input"); input << "original"; }
  { std::ofstream input(tools.path / "sdk-view/other/headers/probe-input"); input << "transient"; }
  fs::create_directory_symlink("original", tools.path / "sdk-view/alias");
  vix::engine::process::ObservationOptions observation;
  observation.standardInput = "unrelated caller input";
  std::atomic<unsigned> leaked{0};
  observation.inheritOutput = true;
  observation.sink = {&leaked, [](void *context, vix::engine::process::OutputStream, std::string_view) noexcept {
    static_cast<std::atomic<unsigned> *>(context)->fetch_add(1); return true;
  }};
  observation.timeout = std::chrono::seconds{2};
  const auto identity = n::native_toolchain_identity(project.path, compiler.string(), &observation,
      n::NativeLanguage::cxx, nullptr, state.path);
  require(identity.compilerFamily == "clang" && identity.compilerVersion == "17.0.0" &&
      identity.compilerTarget == "x86_64-unknown-linux-gnu" && identity.libstdcxxAbi == "1",
      "complete compiler evidence was not recognized");
  require(identity.dataLayout.valid() && identity.dataLayout.pointerBytes == sizeof(void *) &&
      identity.dataLayout.longBytes == sizeof(long) && identity.dataLayout.charBits == CHAR_BIT,
      "compiler data layout was not established from the complete macro evidence");
  require(identity.predefinedMacrosIdentity.size() == 64,
      "complete preprocessor evidence did not participate in tool identity");
  require(leaked.load() == 0, "compiler metadata leaked into the caller terminal sink");
  const auto evidence = read(tools.path / "probe-record");
  require(evidence.starts_with(project.path.generic_string() + "\n0\n"),
      "compiler probe inherited caller stdin or the wrong working directory");
  require(evidence.ends_with("-x\nc++\n-\n") && evidence.find("/dev/null") == std::string::npos,
      "compiler probe depended on a host null-device path");
  const auto cached = n::native_toolchain_identity(project.path, compiler.string(), &observation,
      n::NativeLanguage::cxx, nullptr, state.path);
  require(cached.compilerFamily == identity.compilerFamily && read(tools.path / "probe-record") == evidence,
      "compatible compiler identity cache changed its probe contract");
  require(cached.predefinedMacrosIdentity == identity.predefinedMacrosIdentity,
      "persistent tool identity omitted the preprocessing evidence identity");
  {
    Root views, alternate, aliasState;
    const auto alias = views.path / "source alias";
    fs::create_directory_symlink(project.path, alias);
    { std::ofstream mode(tools.path / "mode"); mode << "relative-search"; }
    const auto initial = n::native_toolchain_identity(alias, compiler.string(), &observation,
        n::NativeLanguage::cxx, nullptr, aliasState.path);
    require(initial.compilerFamily == "clang" && initial.probeObservations.contains(project.path) &&
        !initial.probeObservations.contains(views.path) && !initial.probeObservations.contains(alias),
        "implicit probe working directory retained unrelated source-alias parent bindings");
    const auto recorded = read(tools.path / "probe-record");
    { std::ofstream unrelated(views.path / "sibling.txt"); unrelated << "unrelated"; }
    const auto reused = n::native_toolchain_identity(alias, compiler.string(), &observation,
        n::NativeLanguage::cxx, nullptr, aliasState.path);
    require(reused.compilerFamily == "clang" && read(tools.path / "probe-record") == recorded,
        "unrelated siblings of a working-directory alias invalidated compiler facts");
    fs::remove(alias); fs::create_directory_symlink(alternate.path, alias);
    const auto changed = n::native_toolchain_identity(alias, compiler.string(), &observation,
        n::NativeLanguage::cxx, nullptr, aliasState.path);
    require(changed.compilerFamily == "clang" && changed.probeObservations.contains(alternate.path) &&
        read(tools.path / "probe-record").size() > recorded.size(),
        "retargeting a working-directory alias reused facts from another physical directory");
    Root mutatedState;
    { std::ofstream mode(tools.path / "mode"); mode << "rebind-working-directory"; }
    { std::ofstream locator(tools.path / "working-alias"); locator << alias.string(); }
    const auto mutated = n::native_toolchain_identity(alias, compiler.string(), &observation,
        n::NativeLanguage::cxx, nullptr, mutatedState.path);
    require(mutated.compilerFamily == "unknown" && mutated.compilerProgramsIssue.find("working-directory binding changed") != std::string::npos,
        "in-flight working-directory alias replacement and restoration authorized compiler facts");
    fs::remove(tools.path / "working-alias");
    fs::remove(tools.path / "mode");
  }
  {
    Root otherProject;
    const auto before = read(tools.path / "probe-record");
    const auto other = n::native_toolchain_identity(otherProject.path, compiler.string(), &observation,
        n::NativeLanguage::cxx, nullptr, state.path);
    require(other.predefinedMacrosIdentity == identity.predefinedMacrosIdentity &&
        read(tools.path / "probe-record").size() > before.size() &&
        read(tools.path / "probe-record").find(otherProject.path.generic_string() + "\n0\n") != std::string::npos,
        "shared state reused compiler facts from a different working directory");
    const auto restored = n::native_toolchain_identity(project.path, compiler.string(), &observation,
        n::NativeLanguage::cxx, nullptr, state.path);
    require(restored.predefinedMacrosIdentity == identity.predefinedMacrosIdentity,
        "restoring the probe working directory lost compatible compiler facts");
  }
  if (n::native_host_source_platform().architecture == n::NativeArchitecture::x86_64)
  {
    Root actualState;
    const auto wrapper = actualState.path / "32 bit compiler";
    std::string quoted{"'"};
    for (const char byte : std::string{VIX_ENGINE_TEST_COMPILER}) quoted += byte == '\'' ? "'\"'\"'" : std::string{byte};
    quoted += '\'';
    { std::ofstream script(wrapper); script << "#!/bin/sh\nexec " << quoted << " -m32 \"$@\"\n"; }
    fs::permissions(wrapper, fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec);
    const auto actual = n::native_toolchain_identity(project.path, wrapper.string(), &observation,
        n::NativeLanguage::c, nullptr, actualState.path, nullptr, n::NativeToolchainProbeMode::compiler_only);
    require(actual.dataLayout.valid() && actual.dataLayout.pointerBytes == 4 && actual.dataLayout.longBytes == 4 &&
        !n::native_linux_host_toolchain_compatible(actual),
        "real 32-bit compiler evidence was replaced by host-width assumptions");
    if (n::native_source_platform_from_compiler_target(actual.compilerTarget).architecture == n::NativeArchitecture::x86_64)
    {
      Root mismatched;
      { std::ofstream manifest(mismatched.path / "vix.toml");
        manifest << "format=2\n[project]\nname='wrong-machine-width'\n[[targets]]\nname='core'\nkind='static'\nsources=['unit.c']\n"; }
      { std::ofstream source(mismatched.path / "unit.c"); source << "int value(void){return 41;}\n"; }
      vix::engine::NativeBuildRequest request; request.jobs = 2;
      request.projectRoot = mismatched.path; request.cCompiler = wrapper.string(); request.targetTriple = actual.compilerTarget;
      request.controls.emit = n::parse_native_artifact_selection("object").kinds;
      const auto rejected = vix::engine::Engine{}.build(request);
      require(!rejected.success() && rejected.execution.tasksRun == 0 && rejected.emittedArtifacts.empty() &&
          rejected.diagnostic.find("observed data layout") != std::string::npos,
          "the build API certified a 32-bit object as the declared 64-bit target");
    }
  }
  const auto layoutCache = n::native_toolchain_identity_cache_path(state.path);
  for (const auto &invalid : {std::string{""}, std::string(64, 'z')})
  {
    auto record = read(layoutCache);
    const std::string key{"\"predefined_macros_identity\": \""};
    const auto position = record.find(key);
    require(position != std::string::npos, "tool identity cache omitted the predefines record");
    record.replace(position + key.size(), 64, invalid);
    { std::ofstream output(layoutCache, std::ios::binary); output << record; }
    const auto before = read(tools.path / "probe-record");
    const auto repaired = n::native_toolchain_identity(project.path, compiler.string(), &observation,
        n::NativeLanguage::cxx, nullptr, state.path);
    require(repaired.predefinedMacrosIdentity == identity.predefinedMacrosIdentity &&
        read(tools.path / "probe-record").size() > before.size(),
        "incomplete predefines metadata authorized persistent tool reuse");
  }
  auto corrupted = read(layoutCache);
  const auto widthKey = corrupted.find("\"pointer_bytes\": ");
  require(widthKey != std::string::npos, "cached compiler identity omitted the layout record");
  const auto widthBegin = widthKey + std::string{"\"pointer_bytes\": "}.size();
  corrupted.replace(widthBegin, corrupted.find_first_of(",}\r\n", widthBegin) - widthBegin, "-4294967288");
  { std::ofstream output(layoutCache, std::ios::binary); output << corrupted; }
  const auto repaired = n::native_toolchain_identity(project.path, compiler.string(), &observation,
      n::NativeLanguage::cxx, nullptr, state.path);
  require(repaired.dataLayout == identity.dataLayout && read(tools.path / "probe-record").size() > evidence.size(),
      "invalid cached layout widths were trusted instead of establishing fresh compiler facts");
  for (const auto *modeName : {"layout-mismatch", "layout-malformed"})
  {
    { std::ofstream mode(tools.path / "mode"); mode << modeName; }
    Root layoutState;
    const auto different = n::native_toolchain_identity(project.path, compiler.string(), &observation,
        n::NativeLanguage::cxx, nullptr, layoutState.path);
    require(different.compilerTarget == identity.compilerTarget && !n::native_linux_host_toolchain_compatible(different),
        "an unchanged target triple hid an incompatible or malformed compiler data layout");
    require(n::native_toolchain_identity_material(different) != n::native_toolchain_identity_material(identity),
        "distinct compiler data layouts shared the native toolchain identity");
    fs::remove(tools.path / "mode");
  }
  if (n::native_host_source_platform().architecture == n::NativeArchitecture::x86_64)
  {
    Root mixed;
    { std::ofstream manifest(mixed.path / "vix.toml");
      manifest << "format=2\n[project]\nname='incompatible-layout'\n[[targets]]\nname='core'\nkind='static'\nsources=['unit.c','unit.cpp']\n"; }
    { std::ofstream source(mixed.path / "unit.c"); source << "int c_value(void){return 41;}\n"; }
    { std::ofstream source(mixed.path / "unit.cpp"); source << "int cpp_value(){return 42;}\n"; }
    { std::ofstream mode(tools.path / "mode"); mode << "layout-mismatch"; }
    vix::engine::NativeBuildRequest request; request.jobs = 2;
    request.projectRoot = mixed.path; request.compiler = VIX_ENGINE_TEST_COMPILER; request.cCompiler = compiler.string();
    request.controls.emit = n::parse_native_artifact_selection("object").kinds;
    const auto rejected = vix::engine::Engine{}.build(request);
    require(!rejected.success() && rejected.execution.tasksRun == 0 && rejected.emittedArtifacts.empty() &&
        rejected.diagnostic.find("data layouts") != std::string::npos,
        "the independent build API executed tasks with incompatible C/C++ data layouts");
    fs::remove(tools.path / "mode");
  }
  {
    Root mixed;
    { std::ofstream manifest(mixed.path / "vix.toml");
      manifest << "format=2\n[project]\nname='cancel-c-probe'\n[[targets]]\nname='core'\nkind='static'\nsources=['unit.c','unit.cpp']\n"; }
    { std::ofstream source(mixed.path / "unit.c"); source << "int c_value(void){return 41;}\n"; }
    { std::ofstream source(mixed.path / "unit.cpp"); source << "int cpp_value(){return 42;}\n"; }
    { std::ofstream mode(tools.path / "mode"); mode << "cancel-c-probe"; }
    std::atomic<bool> stop{false};
    vix::engine::NativeBuildRequest request; request.jobs = 2; request.projectRoot = mixed.path;
    request.compiler = VIX_ENGINE_TEST_COMPILER; request.cCompiler = compiler.string(); request.stopRequested = &stop;
    request.controls.emit = n::parse_native_artifact_selection("object").kinds;
    auto future = std::async(std::launch::async, [&] { return vix::engine::Engine{}.build(request); });
    const auto entered = tools.path / "c-probe-entered";
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
    while (!fs::exists(entered) && future.wait_for(std::chrono::milliseconds{0}) != std::future_status::ready &&
        std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds{5});
    const bool reached = fs::exists(entered); stop.store(true);
    const auto interrupted = future.get();
    fs::remove(tools.path / "mode"); fs::remove(entered);
    require(reached && interrupted.execution.status == vix::engine::ExecutionStatus::Cancelled &&
        interrupted.execution.exitCode == 130 && interrupted.execution.tasksRun == 0 && interrupted.emittedArtifacts.empty(),
        "interrupted secondary C compiler probe became an unavailable-facts or ABI-mismatch failure");
  }
  const auto compilerOnly = n::native_toolchain_identity(project.path, compiler.string(), &observation,
      n::NativeLanguage::cxx, nullptr, state.path, nullptr, n::NativeToolchainProbeMode::compiler_only);
  require(compilerOnly.dataLayout == identity.dataLayout && compilerOnly.cxxStandardLibrary == "unknown" &&
      compilerOnly.libstdcxxAbi == "unknown", "compiler-only probing confused data-layout facts with standard-library ABI");
  for (const auto *modeName : {"missing-report", "mutate-input", "rebind-input"})
  {
    Root inputState;
    { std::ofstream mode(tools.path / "mode"); mode << modeName; }
    const auto invalidInputs = n::native_toolchain_identity(project.path, compiler.string(), nullptr,
        n::NativeLanguage::cxx, nullptr, inputState.path);
    require(invalidInputs.compilerFamily == "unknown" && !fs::exists(n::native_toolchain_identity_cache_path(inputState.path)),
        "missing or changing probe dependencies became a certified compiler identity");
    fs::remove(tools.path / "mode");
  }
  Root cState;
  const auto c = n::native_toolchain_identity(project.path, compiler.string(), nullptr,
      n::NativeLanguage::c, nullptr, cState.path);
  require(c.compilerFamily == "clang" && read(tools.path / "probe-record").ends_with("-x\nc\n-\n"),
      "C compiler probe did not use an explicit empty C input");
  Root shortState;
  auto limited = observation; limited.retainedBytes = 8;
  const auto truncated = n::native_toolchain_identity(project.path, compiler.string(), &limited,
      n::NativeLanguage::cxx, nullptr, shortState.path);
  require(truncated.compilerFamily == "unknown" && !fs::exists(n::native_toolchain_identity_cache_path(shortState.path)),
      "truncated probe evidence became a cached compiler identity");
  { std::ofstream mode(tools.path / "mode"); mode << "timeout"; }
  Root timeoutState;
  auto timed = observation; timed.timeout = std::chrono::milliseconds{50};
  const auto begin = std::chrono::steady_clock::now();
  const auto timeout = n::native_toolchain_identity(project.path, compiler.string(), &timed,
      n::NativeLanguage::cxx, nullptr, timeoutState.path);
  require(timeout.compilerFamily == "unknown" && !fs::exists(n::native_toolchain_identity_cache_path(timeoutState.path)) &&
      std::chrono::steady_clock::now() - begin < std::chrono::seconds{2},
      "timed-out compiler process was not retired without certifying its identity");
  fs::remove(tools.path / "mode");
  Root changedState;
  { std::ofstream mode(tools.path / "mode"); mode << "replace"; }
  const auto changedDuringProbe = n::native_toolchain_identity(project.path, compiler.string(), nullptr,
      n::NativeLanguage::cxx, nullptr, changedState.path);
  require(changedDuringProbe.compilerFamily == "unknown" && changedDuringProbe.executableContentIdentity.empty() &&
      !fs::exists(n::native_toolchain_identity_cache_path(changedState.path)),
      "compiler replacement during probing certified mismatched facts and bytes");
  const auto retried = n::native_toolchain_identity(project.path, compiler.string(), nullptr,
      n::NativeLanguage::cxx, nullptr, changedState.path);
  require(retried.compilerFamily == "clang" && !retried.executableContentIdentity.empty(),
      "a stable compiler could not recover after an interrupted identity observation");
  Root invalidState;
  const auto cache = n::native_toolchain_identity_cache_path(invalidState.path);
  fs::create_directories(cache.parent_path());
  { std::ofstream oversized(cache); oversized << std::string(1024 * 1024 + 1, 'x'); }
  const auto recovered = n::native_toolchain_identity(project.path, compiler.string(), nullptr,
      n::NativeLanguage::cxx, nullptr, invalidState.path);
  require(recovered.compilerFamily == "clang" && fs::file_size(cache) < 16 * 1024,
      "oversized identity metadata did not recover through a bounded fresh probe");
  Root concurrentState;
  const auto observe = [&] {
    return n::native_toolchain_identity(project.path, compiler.string(), nullptr,
        n::NativeLanguage::cxx, nullptr, concurrentState.path);
  };
  auto left = std::async(std::launch::async, observe);
  auto right = std::async(std::launch::async, observe);
  const auto leftIdentity = left.get(), rightIdentity = right.get();
  require(leftIdentity.compilerFamily == "clang" && rightIdentity.compilerFamily == "clang" &&
      leftIdentity.executableContentIdentity == rightIdentity.executableContentIdentity,
      "concurrent probes did not preserve complete compiler identity facts");
  const auto concurrentCache = n::native_toolchain_identity_cache_path(concurrentState.path);
  require(fs::file_size(concurrentCache) < 16 * 1024 && observe().compilerFamily == "clang",
      "concurrent identity publication left invalid persistent metadata");
  for (const auto &entry : fs::directory_iterator(concurrentCache.parent_path()))
    require(!entry.path().filename().string().starts_with(".vix-toolchain-identity-"),
        "compiler identity publication leaked an owned staging directory");
  Root unrelated;
  const auto external = unrelated.path / "maintainer data";
  { std::ofstream original(external); original << "preserved"; }
  fs::remove(cache); fs::create_symlink(external, cache);
  const auto aliasedCache = n::native_toolchain_identity(project.path, compiler.string(), nullptr,
      n::NativeLanguage::cxx, nullptr, invalidState.path);
  require(aliasedCache.compilerFamily == "clang" && read(external) == "preserved" && fs::is_symlink(cache),
      "compiler cache writing followed an unrelated metadata symlink");
  vix::engine::ExecutableSearchEnvironment search;
  search.path = tools.path.string();
  require(vix::engine::resolve_executable_on_path(compiler.filename(), project.path, search) == compiler,
      "explicit executable environment selected the wrong tool");
  search.path = "";
  require(vix::engine::resolve_executable_on_path(compiler.filename(), tools.path, search) == compiler,
      "explicit empty PATH did not select the child working directory");
  require(!vix::engine::resolve_executable_on_path(compiler.filename(), project.path, search),
      "explicit empty PATH searched outside the child working directory");
  search.path.reset();
  require(!vix::engine::resolve_executable_on_path(compiler.filename(), tools.path, search),
      "absent PATH was confused with an explicit current-directory search");
  search.path = "../" + tools.path.filename().string();
  const auto relative = vix::engine::resolve_executable_on_path(compiler.filename(), project.path, search);
  require(relative && fs::equivalent(*relative, compiler), "relative PATH entry ignored the child working directory");
  require(!vix::engine::resolve_executable_on_path({}, project.path, search), "empty executable name was accepted");
  search.path = std::string{"invalid\0path", 12};
  require(!vix::engine::resolve_executable_on_path(compiler, project.path, search),
      "embedded NUL in executable search environment was accepted");
  search.path = tools.path.string(); search.pathExtensions = std::string{".EXE\0.CMD", 9};
  require(!vix::engine::resolve_executable_on_path(compiler, project.path, search),
      "embedded NUL in executable extension environment was accepted");
  search.pathExtensions.reset();
  const auto malformedRoot = fs::path{project.path.string() + std::string{"\0suffix", 7}};
  require(!vix::engine::resolve_executable_on_path(compiler, malformedRoot, search),
      "embedded NUL in executable working directory was accepted");
  Root realState;
  const auto real = n::native_toolchain_identity(project.path, VIX_ENGINE_TEST_COMPILER, nullptr,
      n::NativeLanguage::cxx, nullptr, realState.path);
  require((real.compilerFamily == "gcc" || real.compilerFamily == "clang") && real.compilerVersion != "unknown",
      "real compiler identity probe failed with an empty piped input");
  {
    Root selectedHeaders, replacementHeaders, abiState;
    const auto writeAbi = [](const fs::path &root, char abi) {
      std::ofstream header(root / "string");
      header << "#define __GLIBCXX__ 20260101\n#define _GLIBCXX_USE_CXX11_ABI " << abi << '\n';
    };
    writeAbi(selectedHeaders.path, '1'); writeAbi(replacementHeaders.path, '0');
    vix::engine::tests::EnvGuard searchHeaders("CPLUS_INCLUDE_PATH"); searchHeaders.set(selectedHeaders.path.string());
    const auto initialAbi = n::native_toolchain_identity(project.path, VIX_ENGINE_TEST_COMPILER, nullptr,
        n::NativeLanguage::cxx, nullptr, abiState.path);
    require(initialAbi.libstdcxxAbi == "1", "real probe did not use the selected standard-library header fixture");
    searchHeaders.set(replacementHeaders.path.string());
    const auto replacedAbi = n::native_toolchain_identity(project.path, VIX_ENGINE_TEST_COMPILER, nullptr,
        n::NativeLanguage::cxx, nullptr, abiState.path);
    require(replacedAbi.libstdcxxAbi == "0", "persistent compiler identity ignored an inherited include-environment change");
    const auto stamp = fs::last_write_time(replacementHeaders.path / "string");
    writeAbi(replacementHeaders.path, '1'); fs::last_write_time(replacementHeaders.path / "string", stamp);
    const auto mutatedAbi = n::native_toolchain_identity(project.path, VIX_ENGINE_TEST_COMPILER, nullptr,
        n::NativeLanguage::cxx, nullptr, abiState.path);
    require(mutatedAbi.libstdcxxAbi == "1", "persistent compiler identity ignored changed SDK bytes with restored size and time");
    fs::create_directory(replacementHeaders.path / "bits");
    { std::ofstream header(replacementHeaders.path / "string");
      header << "#include <bits/abi_fixture.h>\n#define __GLIBCXX__ 20260101\n"; }
    { std::ofstream header(replacementHeaders.path / "bits/abi_fixture.h"); header << "#define _GLIBCXX_USE_CXX11_ABI 1\n"; }
    fs::remove(selectedHeaders.path / "string");
    searchHeaders.set(selectedHeaders.path.string() + ":" + replacementHeaders.path.string());
    const auto beforeShadow = n::native_toolchain_identity(project.path, VIX_ENGINE_TEST_COMPILER, nullptr,
        n::NativeLanguage::cxx, nullptr, abiState.path);
    require(beforeShadow.libstdcxxAbi == "1", "nested SDK include fixture did not establish its original ABI");
    fs::create_directory(selectedHeaders.path / "bits");
    { std::ofstream header(selectedHeaders.path / "bits/abi_fixture.h"); header << "#define _GLIBCXX_USE_CXX11_ABI 0\n"; }
    const auto afterShadow = n::native_toolchain_identity(project.path, VIX_ENGINE_TEST_COMPILER, nullptr,
        n::NativeLanguage::cxx, nullptr, abiState.path);
    require(afterShadow.libstdcxxAbi == "0", "a new higher-priority nested SDK header did not invalidate cached compiler facts");
    Root logicalSdk, logicalState;
    fs::create_directories(logicalSdk.path / "real/child");
    fs::create_directories(logicalSdk.path / "real/headers");
    fs::create_directories(logicalSdk.path / "headers");
    fs::create_directory_symlink("real/child", logicalSdk.path / "alias");
    writeAbi(logicalSdk.path / "real/headers", '1'); writeAbi(logicalSdk.path / "headers", '1');
    searchHeaders.set((logicalSdk.path / "alias/../headers").string());
    const auto logicalBefore = n::native_toolchain_identity(project.path, VIX_ENGINE_TEST_COMPILER, nullptr,
        n::NativeLanguage::cxx, nullptr, logicalState.path);
    require(logicalBefore.libstdcxxAbi == "1", "logical SDK probe did not use its selected header");
    const auto logicalStamp = fs::last_write_time(logicalSdk.path / "real/headers/string");
    writeAbi(logicalSdk.path / "real/headers", '0');
    fs::last_write_time(logicalSdk.path / "real/headers/string", logicalStamp);
    const auto logicalAfter = n::native_toolchain_identity(project.path, VIX_ENGINE_TEST_COMPILER, nullptr,
        n::NativeLanguage::cxx, nullptr, logicalState.path);
    require(logicalAfter.libstdcxxAbi == "0", "SDK probe cached a lexical sibling instead of its compiler-observed input");
  }
  {
    Root selectedState;
    vix::engine::tests::EnvGuard developer("DEVELOPER_DIR");
    { std::ofstream mode(tools.path / "mode"); mode << "platform-environment"; }
    developer.set("sdk-a");
    const auto first = n::native_toolchain_identity(project.path, compiler.string(), nullptr,
        n::NativeLanguage::cxx, nullptr, selectedState.path);
    require(first.libstdcxxAbi == "1", "selected compiler environment fixture did not establish its original facts");
    const auto platformEvidence = read(tools.path / "probe-record");
    const auto warm = n::native_toolchain_identity(project.path, compiler.string(), nullptr,
        n::NativeLanguage::cxx, nullptr, selectedState.path);
    require(warm.libstdcxxAbi == "1" && read(tools.path / "probe-record") == platformEvidence,
        "unchanged platform environment did not reuse verified compiler facts");
    developer.set("sdk-b");
    const auto changed = n::native_toolchain_identity(project.path, compiler.string(), nullptr,
        n::NativeLanguage::cxx, nullptr, selectedState.path);
    require(changed.libstdcxxAbi == "0" && changed.predefinedMacrosIdentity != first.predefinedMacrosIdentity,
        "compiler facts ignored a changed developer-toolchain selector");
    fs::remove(tools.path / "mode");
  }
  {
    Root selectedState;
    const auto frontend = tools.path / "selected frontend";
    fs::copy_file(compiler, frontend);
    { std::ofstream selection(tools.path / "frontend-selection"); selection << frontend.string(); }
    const auto initial = n::native_toolchain_identity(project.path, compiler.string(), nullptr,
        n::NativeLanguage::cxx, nullptr, selectedState.path);
    require(initial.compilerFamily == "clang" && !initial.compilerProgramsIdentity.empty(),
        "driver-reported compiler programs were not bound to metadata");
    const auto originalTime = fs::last_write_time(frontend);
    char original = 0;
    { std::fstream binary(frontend, std::ios::binary | std::ios::in | std::ios::out);
      binary.seekg(-1, std::ios::end); binary.get(original);
      binary.seekp(-1, std::ios::end); binary.put(static_cast<char>(static_cast<unsigned char>(original) ^ 1u));
      require(binary.good(), "cannot mutate the owned frontend image fixture"); }
    fs::last_write_time(frontend, originalTime);
    const auto changed = n::native_toolchain_identity(project.path, compiler.string(), nullptr,
        n::NativeLanguage::cxx, nullptr, selectedState.path);
    require(changed.compilerFamily == "clang" && changed.compilerProgramsIdentity != initial.compilerProgramsIdentity &&
        changed.predefinedMacrosIdentity == initial.predefinedMacrosIdentity &&
        n::native_toolchain_identity_material(changed) != n::native_toolchain_identity_material(initial),
        "same-size frontend replacement with restored time retained the old compiler identity");
    const auto initialContext = n::make_native_build_state_context(project.path, "release", "fixture", initial,
        "native-engine", vix::engine::SanitizerMode::None);
    require(n::make_native_build_state_context(project.path, "release", "fixture", changed, "native-engine", vix::engine::SanitizerMode::None).id != initialContext.id &&
        n::native_build_context_metadata(initialContext, "").find(initial.compilerProgramsIdentity) != std::string::npos,
        "compiler program identity was omitted from persistent context identity or metadata");
    n::NativeBuildPlan observedPlan;
    observedPlan.compilerObservations = std::make_shared<const std::map<fs::path, std::string>>(initial.probeObservations);
    std::string changedDiagnostic;
    require(!n::native_plan_configuration_matches(observedPlan, changedDiagnostic),
        "a compiler program changed after observation passed the publication configuration gate");
    { std::fstream binary(frontend, std::ios::binary | std::ios::in | std::ios::out);
      binary.seekp(-1, std::ios::end); binary.put(original); require(binary.good(), "cannot restore frontend fixture"); }
    fs::last_write_time(frontend, originalTime);
    const auto restored = n::native_toolchain_identity(project.path, compiler.string(), nullptr,
        n::NativeLanguage::cxx, nullptr, selectedState.path);
    require(restored.compilerProgramsIdentity == initial.compilerProgramsIdentity,
        "restoring compiler program contents lost a compatible identity");
    fs::remove(tools.path / "frontend-selection");
    const auto assembler = tools.path / "selected assembler";
    { std::ofstream selection(tools.path / "assembler-selection"); selection << assembler.string(); }
    const auto stage = [&](n::NativeArtifactKind emission) {
      return n::detail::observe_native_driver_tools(compiler.string(), n::NativeLanguage::cxx,
          project.path, {}, false, false, "clang", "x86_64-unknown-linux-gnu", nullptr,
          nullptr, nullptr, {}, emission);
    };
    const auto preprocessed = stage(n::NativeArtifactKind::preprocessed);
    require(preprocessed.valid() && stage(n::NativeArtifactKind::assembly).valid() &&
        !stage(n::NativeArtifactKind::object).valid(),
        "compiler stage observation required an assembler for preprocessing or accepted a missing object-stage tool");
    { std::ofstream mode(tools.path / "mode"); mode << "driver-failure"; }
    const auto failedStage = stage(n::NativeArtifactKind::object);
    require(!failedStage.valid() && failedStage.issue.find("exit=23") != std::string::npos &&
        failedStage.issue.find("fixture driver rejected its SDK") != std::string::npos && failedStage.issue.size() < 6144,
        "failed driver observation lost its observed status/evidence or exceeded its diagnostic bound");
    fs::remove(tools.path / "mode");
    const auto withoutAssembler = n::native_toolchain_identity(project.path, compiler.string(), nullptr,
        n::NativeLanguage::cxx, nullptr, selectedState.path);
    require(withoutAssembler.compilerFamily == "clang",
        "compiler metadata unnecessarily required the object-stage assembler");
    fs::copy_file(compiler, assembler);
    const auto objectStage = stage(n::NativeArtifactKind::object);
    require(objectStage.valid(), "object-stage assembler fixture was not admitted");
    const auto assemblerTime = fs::last_write_time(assembler);
    { std::fstream binary(assembler, std::ios::binary | std::ios::in | std::ios::out);
      binary.seekg(-1, std::ios::end); char byte = 0; binary.get(byte);
      binary.seekp(-1, std::ios::end); binary.put(static_cast<char>(static_cast<unsigned char>(byte) ^ 1u));
      require(binary.good(), "cannot mutate the owned assembler image fixture"); }
    fs::last_write_time(assembler, assemblerTime);
    const auto changedObjectStage = stage(n::NativeArtifactKind::object);
    require(changedObjectStage.valid() && changedObjectStage.identity != objectStage.identity &&
        stage(n::NativeArtifactKind::preprocessed).identity == preprocessed.identity,
        "assembler replacement failed to invalidate its stage or invalidated preprocessing");
    fs::remove(tools.path / "assembler-selection");
    const auto configuration = tools.path / "compiler settings.cfg";
    { std::ofstream content(configuration); content << "-DVALUE=1\n"; }
    { std::ofstream selection(tools.path / "configuration-selection"); selection << configuration.string(); }
    const auto configured = n::native_toolchain_identity(project.path, compiler.string(), nullptr,
        n::NativeLanguage::cxx, nullptr, selectedState.path);
    const auto configurationTime = fs::last_write_time(configuration);
    { std::ofstream content(configuration); content << "-DVALUE=2\n"; }
    fs::last_write_time(configuration, configurationTime);
    const auto configuredAgain = n::native_toolchain_identity(project.path, compiler.string(), nullptr,
        n::NativeLanguage::cxx, nullptr, selectedState.path);
    require(configured.compilerFamily == "clang" && configuredAgain.compilerFamily == "clang" &&
        configured.compilerProgramsIdentity != configuredAgain.compilerProgramsIdentity,
        "compiler-reported configuration changes with restored time retained old facts");
    { std::ofstream content(configuration); content << std::string(4 * 1024 * 1024 + 1, ' '); }
    const auto oversized = n::native_toolchain_identity(project.path, compiler.string(), nullptr,
        n::NativeLanguage::cxx, nullptr, selectedState.path);
    require(oversized.compilerFamily == "unknown", "oversized compiler configuration was silently admitted");
    fs::remove(tools.path / "configuration-selection");
  }
  std::cout << "native toolchain probe tests passed\n";
}
