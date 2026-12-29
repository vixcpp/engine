#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/ExecutableLookup.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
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
    const auto mode = read(fs::path{argv[0]}.parent_path() / "mode");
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
    std::cout << "clang version 17.0.0\nTarget: x86_64-unknown-linux-gnu\n"
                 "#define __GLIBCXX__ 20260101\n#define _GLIBCXX_USE_CXX11_ABI 1\n";
    return 0;
  }
  Root tools, project, state;
  const auto compiler = tools.path / "compiler with spaces";
  fs::copy_file(fs::absolute(argv[0]), compiler);
  vix::engine::process::ObservationOptions observation;
  observation.standardInput = "unrelated caller input";
  observation.timeout = std::chrono::seconds{2};
  const auto identity = n::native_toolchain_identity(project.path, compiler.string(), &observation,
      n::NativeLanguage::cxx, nullptr, state.path);
  require(identity.compilerFamily == "clang" && identity.compilerVersion == "17.0.0" &&
      identity.compilerTarget == "x86_64-unknown-linux-gnu" && identity.libstdcxxAbi == "1",
      "complete compiler evidence was not recognized");
  const auto evidence = read(tools.path / "probe-record");
  require(evidence.starts_with(project.path.generic_string() + "\n0\n"),
      "compiler probe inherited caller stdin or the wrong working directory");
  require(evidence.ends_with("-x\nc++\n-\n") && evidence.find("/dev/null") == std::string::npos,
      "compiler probe depended on a host null-device path");
  const auto cached = n::native_toolchain_identity(project.path, compiler.string(), &observation,
      n::NativeLanguage::cxx, nullptr, state.path);
  require(cached.compilerFamily == identity.compilerFamily && read(tools.path / "probe-record") == evidence,
      "compatible compiler identity cache changed its probe contract");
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
  { std::ofstream oversized(cache); oversized << std::string(1024 * 1024, 'x'); }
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
  std::cout << "native toolchain probe tests passed\n";
}
