#include <vix/engine/ArtifactCache.hpp>
#include <vix/engine/ObjectCache.hpp>
#include "EnvGuard.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) { std::cerr << message << '\n'; std::exit(1); } }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto next = fs::temp_directory_path() / ("vix cache environment " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(next)) { path = fs::canonical(next); return; }
      }
      throw std::runtime_error("cannot create isolated cache environment fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
}
int main()
{
  Root root;
#ifdef _WIN32
  tests::EnvGuard home("USERPROFILE"), drive("HOMEDRIVE"), homePath("HOMEPATH");
  drive.unset(); homePath.unset();
#else
  tests::EnvGuard home("HOME");
#endif
  const auto selectedHome = root.path / "home with spaces";
  home.set(selectedHome.string());
  require(ObjectCache(root.path / "build").root() == selectedHome / ".vix/cache/objects", "object cache lost the selected home directory");
  require(ArtifactCache::cache_root() == selectedHome / ".vix/cache/build", "artifact cache lost the selected home directory");
  require(!fs::exists(selectedHome), "reading a cache location unexpectedly created its storage");
  const auto explicitRoot = root.path / "explicit objects";
  require(ObjectCache(root.path / "build", explicitRoot).root() == explicitRoot, "home selection overrode an explicit object cache root");
  home.set("");
  require(ObjectCache(root.path).root() == fs::current_path() / ".vix/cache/objects", "empty home changed the object cache fallback");
  require(ArtifactCache::cache_root() == fs::temp_directory_path() / "vix/cache/build", "empty home changed the artifact cache fallback");
  home.unset();
  require(ObjectCache(root.path).root() == fs::current_path() / ".vix/cache/objects", "absent home changed the object cache fallback");
  require(ArtifactCache::cache_root() == fs::temp_directory_path() / "vix/cache/build", "absent home changed the artifact cache fallback");
#ifdef _WIN32
  drive.set("X:"); homePath.set("\\home with spaces");
  require(ArtifactCache::cache_root() == fs::path{"X:\\home with spaces"} / ".vix/cache/build", "Windows home fallback lost a separately owned environment value");
  home.set(selectedHome.string());
  require(ArtifactCache::cache_root() == selectedHome / ".vix/cache/build", "USERPROFILE did not take precedence over the Windows drive fallback");
#endif
}
