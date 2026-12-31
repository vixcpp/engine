#include <vix/engine/ArtifactCache.hpp>
#include <vix/env/GetNative.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
namespace fs = std::filesystem;
namespace e = vix::engine;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
  struct Environment
  {
    std::vector<std::pair<std::string, std::optional<fs::path::string_type>>> old;
    explicit Environment(std::initializer_list<const char *> names)
    {
      for (const auto *name : names)
      {
        const auto value = vix::env::get_native(name);
        old.emplace_back(name, value ? std::optional{value.value()} : std::nullopt);
      }
    }
    static bool set(const std::string &name, const std::optional<fs::path::string_type> &value)
    {
#ifdef _WIN32
      const std::wstring key{name.begin(), name.end()};
      return SetEnvironmentVariableW(key.c_str(), value ? value->c_str() : nullptr) != 0 ||
          (!value && GetLastError() == ERROR_ENVVAR_NOT_FOUND);
#else
      return value ? setenv(name.c_str(), value->c_str(), 1) == 0 : unsetenv(name.c_str()) == 0;
#endif
    }
    ~Environment() { for (const auto &[name, value] : old) if (!set(name, value)) std::abort(); }
  };
}
int main() try
{
  e::native::detail::CompilerToolQueryDirectory fixture;
  require(!fixture.path.empty(), "cannot create isolated cache-path fixture");
  const auto selected = fixture.path / fs::path{u8"native home \u03a9 \u00e9"};
#ifdef _WIN32
  Environment variables{"USERPROFILE", "HOMEDRIVE", "HOMEPATH"};
  require(Environment::set("USERPROFILE", selected.native()), "cannot set native profile fixture");
#else
  Environment variables{"HOME"};
  require(Environment::set("HOME", selected.native()), "cannot set native home fixture");
#endif
  require(e::ArtifactCache::cache_root() == selected / ".vix/cache/build", "compiled cache path lost its native user encoding");
  require(!fs::exists(selected), "cache location lookup created unexpected storage");
#ifdef _WIN32
  require(Environment::set("USERPROFILE", {}), "cannot clear profile fixture");
  require(Environment::set("HOMEDRIVE", std::wstring{L"X:"}) &&
      Environment::set("HOMEPATH", std::wstring{L"\\native \u03a9 \u00e9"}), "cannot select native drive fallback");
  require(e::ArtifactCache::cache_root() == fs::path{L"X:\\native \u03a9 \u00e9"} / ".vix/cache/build",
      "compiled cache fallback lost Windows drive or Unicode path data");
#endif
  std::cout << "Native cache user paths: PASS\n";
}
catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
