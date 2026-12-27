#include <vix/engine/NativeManifest.hpp>
#include <cassert>
#include <chrono>
#include <fstream>
#include <thread>
namespace n = vix::engine::native;
constexpr auto manifest = R"(format=1
[project]
name="independent"
cxx-standard="c++20"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
[[packages]]
alias="example"
source="git"
repository="https://example.invalid/project.git"
revision={commit="0123456789012345678901234567890123456789"}
)";
int main()
{
  n::NativeProject localOnly{1, "local", std::nullopt, {}, {}};
  assert(localOnly.packages.empty());
  auto value = n::parse_native_manifest_text(manifest, "virtual-cell-1");
  assert(value.valid() && value.value->targets.size() == 1 && value.value->packages.size() == 1);
  auto bad = n::parse_native_manifest_text("format=2\n", "virtual-cell-2");
  assert(!bad.valid() && bad.issues[0].code == n::ParseErrorCode::unsupported_format);
  assert(bad.issues[0].location && bad.issues[0].location->source == "virtual-cell-2");
  assert(bad.issues[0].location->line == 1);
  assert(!n::parse_native_manifest_text("format=1\nunknown=true\n").valid());
  assert(!n::parse_native_manifest_text("format=\"").valid());
  auto analyze = [] { for (unsigned i = 0; i != 100; ++i) assert(n::parse_native_manifest_text(manifest).valid()); };
  std::thread first(analyze), second(analyze);
  first.join(); second.join();
  namespace fs = std::filesystem;
  const auto root = fs::temp_directory_path() / ("vix-manifest-reader-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root / "directory.toml");
  auto file = n::parse_native_manifest_file(root / "missing.toml");
  assert(!file.valid() && file.issues[0].code == n::ParseErrorCode::io_error);
  file = n::parse_native_manifest_file(root / "directory.toml");
  assert(!file.valid() && file.issues[0].code == n::ParseErrorCode::io_error);
  std::ofstream(root / "vix.toml") << manifest;
  file = n::parse_native_manifest_file(root / "vix.toml");
  assert(file.valid() && file.value->name == "independent");
  fs::remove_all(root);
}
