#include <vix/engine/ExecutableLookup.hpp>
#include <vix/env/GetNative.hpp>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
namespace fs = std::filesystem;
namespace
{
  void require(bool condition, const char *message) { if (!condition) throw std::runtime_error(message); }
  std::string bytes(const fs::path &path) { const auto text = path.u8string(); return {text.begin(), text.end()}; }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt != 100; ++attempt)
      {
        const auto next = fs::temp_directory_path() / ("vix native environment " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(next)) { path = fs::canonical(next); return; }
      }
      throw std::runtime_error("cannot create native environment fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  void set(const char *name, const vix::env::NativeEnvironmentString *value)
  {
#ifdef _WIN32
    const std::wstring key(name, name + std::char_traits<char>::length(name));
    require(SetEnvironmentVariableW(key.c_str(), value ? value->c_str() : nullptr) != 0, "cannot set native test environment");
#else
    require((value ? ::setenv(name, value->c_str(), 1) : ::unsetenv(name)) == 0, "cannot set native test environment");
#endif
  }
  struct Restore
  {
    const char *name;
    vix::env::EnvNativeStringResult previous;
    explicit Restore(const char *key) : name(key), previous(vix::env::get_native(key)) {}
    ~Restore() { try { set(name, previous ? &previous.value() : nullptr); } catch (...) {} }
  };
}
int main(int argc, char **argv)
{
  try
  {
    require(argc >= 1, "fixture executable path is missing");
    Root root;
    const auto tools = root.path / fs::path{u8"SDK tools \u03bb \u4e2d"};
    fs::create_directory(tools);
#ifdef _WIN32
    const auto name = fs::path{"selected.EXE"};
    const auto command = fs::path{"selected"};
#else
    const auto name = fs::path{"selected"};
    const auto command = name;
#endif
    fs::copy_file(fs::absolute(argv[0]), tools / name);
    Restore path("PATH"), extensions("PATHEXT");
    const auto nativePath = tools.native(); set("PATH", &nativePath);
#ifdef _WIN32
    const std::wstring nativeExtensions = L".EXE;.COM"; set("PATHEXT", &nativeExtensions);
#endif
#ifndef _WIN32
    const std::string ignoredExtensions(1024 * 1024 + 1, 'x'); set("PATHEXT", &ignoredExtensions);
#endif
    const auto inherited = vix::engine::resolve_executable_on_path(command, root.path);
    require(inherited && fs::equivalent(*inherited, tools / name), "inherited Unicode OS PATH did not select the real executable");
    const vix::engine::ExecutableSearchEnvironment closed{bytes(tools), ".EXE;.COM"};
    const auto explicitTool = vix::engine::resolve_executable_on_path(command, root.path, closed);
    require(explicitTool && fs::equivalent(*explicitTool, tools / name), "explicit Unicode PATH did not retain its native code units");
    auto malformed = closed; malformed.path = std::string{"bad\0path", 8};
    require(!vix::engine::resolve_executable_on_path(command, root.path, malformed), "NUL-bearing tool search path was accepted");
    std::puts("inherited and explicit Unicode executable environment lookup passed");
  }
  catch (const std::exception &error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
