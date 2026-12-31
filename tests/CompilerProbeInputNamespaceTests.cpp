#include "../src/CompilerProbeInputs.hpp"
#include "../src/NativeObservationMerge.hpp"
#include "../src/CompilerToolQueryDirectory.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
namespace e = vix::engine;
namespace d = e::native::detail;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
  void write(const fs::path &file, std::string_view bytes)
  {
    fs::create_directories(file.parent_path()); std::ofstream output(file, std::ios::binary); output << bytes;
    require(output.good(), "cannot write probe namespace fixture");
  }
}
int main() try
{
  d::CompilerToolQueryDirectory fixture; require(!fixture.path.empty(), "cannot create probe namespace fixture");
  const auto working = fixture.path / "project", earlier = fixture.path / "earlier", sdk = fixture.path / "SDK";
  fs::create_directories(working); fs::create_directories(earlier);
  write(sdk / "usr/include/config.hpp", "#define PROBE_VALUE 41\n");
  fs::create_directory_symlink(sdk / "usr", working / "SDK alias");
  const auto directory = working / "SDK alias" / ".." / "usr/include";
  const auto header = directory / "config.hpp";
  const std::vector<fs::path> roots{working, earlier, directory};
  const auto capture = [&] {
    d::CompilerProbeInputs result; e::InputFingerprintSession session;
    require(result.capture_dependencies({header}, roots, working, session), "valid aliased SDK metadata could not be captured");
    return result;
  };
  const auto matches = [](const d::CompilerProbeInputs &inputs) { e::InputFingerprintSession current; return inputs.matches(current); };
  e::InputFingerprintSession identities;
  const auto alias = working / "SDK alias";
  const auto binding = identities.file_observation_identity(alias, false);
  const auto followed = identities.file_observation_identity(alias, true);
  require(binding && followed && *binding != *followed, "fixture lacks distinct path observation modes");
  std::map<fs::path, std::string> combined{{alias, *binding}};
  require(d::merge_native_path_observation(combined, alias, *followed, identities) && combined.at(alias) == *followed,
      "valid followed observation did not strengthen its binding witness");
  require(d::merge_native_path_observation(combined, alias, *binding, identities) && combined.at(alias) == *followed,
      "binding witness replaced its stronger followed observation");
  const auto initial = capture(); require(matches(initial), "unchanged SDK namespace does not match");
  fs::create_directory(earlier / "SDK alias");
  require(!matches(initial), "creation of a missing traversal component did not invalidate metadata");
  const auto component = capture();
  write(earlier / "usr/include/config.hpp", "#define PROBE_VALUE 42\n");
  require(!matches(component), "a newly available compound shadow path did not invalidate metadata");
  const auto compound = capture();
  write(earlier / "config.hpp", "#define PROBE_VALUE 43\n");
  require(!matches(compound), "a new earlier include candidate did not invalidate metadata");
  const auto selected = capture();
  const auto other = fixture.path / "other SDK";
  write(other / "usr/include/config.hpp", "#define PROBE_VALUE 41\n");
  require(fs::remove(working / "SDK alias"), "cannot replace owned SDK alias");
  fs::create_directory_symlink(other / "usr", working / "SDK alias");
  require(!matches(selected), "redirected SDK alias with identical header bytes passed metadata validation");
  const auto redirected = identities.file_observation_identity(alias, false);
  require(redirected && !d::merge_native_path_observation(combined, alias, *redirected, identities),
      "redirected alias was accepted when merging incompatible witnesses");
  require(matches(capture()), "valid SDK alias replacement cannot be observed independently");
  std::cout << "Compiler probe input namespaces: PASS\n";
}
catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
