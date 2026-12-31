#include <vix/engine/ObjectCache.hpp>
#include <vix/engine/detail/NativeObservationIdentity.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>

namespace fs = std::filesystem;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
  struct Fixture
  {
    fs::path root;
    Fixture()
    {
      std::random_device random;
      for (unsigned attempt = 0; attempt < 128; ++attempt)
      {
        auto candidate = fs::temp_directory_path() / ("vix-file-binding-" + std::to_string(random()));
        if (fs::create_directory(candidate)) { root = std::move(candidate); return; }
      }
      throw std::runtime_error("cannot claim isolated file-binding fixture");
    }
    ~Fixture() { std::error_code ignored; fs::remove_all(root, ignored); }
  };
}

int main()
try
{
  require(vix::engine::detail::is_native_file_binding_identity("native-file-binding-v1:legacy") &&
      vix::engine::detail::is_native_file_binding_identity("native-file-binding-v2:current") &&
      !vix::engine::detail::is_native_file_binding_identity("native-file-binding-v3:unknown") &&
      !vix::engine::detail::is_native_file_binding_identity("native-file-observation-v1:followed"),
      "native witness mode accepted an unknown profile or lost legacy dispatch");
  Fixture fixture;
  vix::engine::InputFingerprintSession session;
  require(session.file_observation_identity(fixture.root, false).has_value(), "directory binding could not be observed");
  const auto regular = fixture.root / "file";
  std::ofstream(regular, std::ios::binary) << "41";
  const auto before = session.file_observation_identity(regular, false);
  require(before.has_value(), "regular leaf binding could not be observed");
  require(session.file_observation_identity(regular, false) == before, "unchanged regular binding was unstable");
#ifndef _WIN32
  const auto loop = fixture.root / "loop";
  fs::create_symlink("loop", loop);
  require(session.file_observation_identity(loop, false).has_value(),
      "leaf binding unexpectedly followed a cyclic symlink target");
  require(!session.file_observation_identity(loop, true), "cyclic content observation was considered complete");
  const auto link = fixture.root / "link", target = fixture.root / "target";
  fs::create_symlink("target", link);
  const auto dangling = session.file_observation_identity(link, false);
  require(dangling.has_value(), "dangling leaf binding could not be observed");
  std::ofstream(target, std::ios::binary) << "41";
  require(session.file_observation_identity(link, false) == dangling,
      "target creation changed a witness explicitly restricted to the leaf binding");
  const auto followed = session.file_observation_identity(link, true);
  require(followed.has_value(), "ordinary following observation could not read a valid target");
  std::ofstream(target, std::ios::binary | std::ios::trunc) << "42";
  require(session.file_observation_identity(link, false) == dangling,
      "target content changed a witness explicitly restricted to the leaf binding");
  require(session.file_observation_identity(link, true) != followed, "following observation lost target change evidence");
  fs::remove(link); fs::create_symlink("file", link);
  require(session.file_observation_identity(link, false) != dangling, "replaced leaf binding reused an obsolete witness");
#endif
  return 0;
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
