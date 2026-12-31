#include <vix/engine/ArtifactPublication.hpp>
#include <vix/engine/ContentHash.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include <fstream>
#include <future>
#include <iostream>
#include <latch>
#include <stdexcept>

namespace fs = std::filesystem;
namespace e = vix::engine;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
  void write(const fs::path &file, std::string_view bytes)
  {
    fs::create_directories(file.parent_path()); std::ofstream output(file, std::ios::binary); output << bytes;
    require(output.good(), "cannot write runtime alias fixture");
  }
  std::string read(const fs::path &file)
  { std::ifstream input(file, std::ios::binary); require(input.good(), "cannot read runtime alias fixture"); return {std::istreambuf_iterator<char>{input}, {}}; }
}
int main() try
{
  e::native::detail::CompilerToolQueryDirectory fixture;
  require(!fixture.path.empty(), "cannot create isolated runtime alias fixture");
  const auto root = fixture.path; const auto source = root / "source/library.data";
  write(source, "verified runtime fixture\n");
  const auto original = e::sha256_file(source); require(original.has_value(), "cannot observe runtime fixture identity");
  e::RuntimeBundle bundle; bundle.fingerprint = e::sha256_hex("runtime alias publication");
  bundle.libraries.emplace("libfixture.so", source); bundle.expectedDigests.emplace("libfixture.so", *original);
  const auto producer = e::sha256_hex("producer runtime layout"); bundle.directoryAliases.insert(producer);
  std::string issue;
  require(e::publish_runtime_bundle(root, bundle, issue), "valid owned runtime alias publication failed");
  const auto directory = root / ".vix-runtime" / bundle.fingerprint;
  const auto alias = directory / ".vix-runtime" / producer;
  require(fs::read_symlink(alias) == fs::path{".."} && fs::canonical(alias) == fs::canonical(directory),
      "published runtime alias resolves outside its verified closure");
  require(e::sha256_file(alias / "libfixture.so") == original, "runtime alias exposes different library bytes");
  const auto stamp = fs::last_write_time(directory / "libfixture.so");
  require(e::publish_runtime_bundle(root, bundle, issue) && fs::last_write_time(directory / "libfixture.so") == stamp,
      "unchanged runtime alias publication rewrote a verified image");
  require(fs::remove(alias), "cannot remove owned runtime alias");
  require(e::publish_runtime_bundle(root, bundle, issue) && fs::read_symlink(alias) == fs::path{".."},
      "missing runtime alias could not be repaired from verified metadata");
  require(fs::remove(alias), "cannot remove repaired alias"); write(alias, "obstruction\n");
  require(!e::publish_runtime_bundle(root, bundle, issue) && issue.find("alias is obstructed") != std::string::npos &&
      read(alias) == "obstruction\n" && e::sha256_file(directory / "libfixture.so") == original,
      "runtime alias publication overwrote an obstruction or admitted an incomplete closure");
  require(fs::remove(alias), "cannot remove owned obstruction fixture");
  const auto outside = root / "outside"; write(outside / "marker", "untouched\n");
  fs::create_directory_symlink(outside, alias);
  require(!e::publish_runtime_bundle(root, bundle, issue) && issue.find("changed outside Vix") != std::string::npos &&
      read(outside / "marker") == "untouched\n", "runtime alias publication followed an external directory");
  require(fs::remove(alias), "cannot remove redirected alias fixture");
  require(e::publish_runtime_bundle(root, bundle, issue), "runtime alias publication could not resume after an obstruction");
  const auto receipt = directory / ".vix-runtime-receipt.json"; const auto metadata = read(receipt);
  auto modified = metadata; const auto offset = modified.find(producer);
  require(offset != std::string::npos, "runtime ownership metadata did not bind its directory alias");
  modified.replace(offset, producer.size(), e::sha256_hex("different producer")); write(receipt, modified);
  require(!e::publish_runtime_bundle(root, bundle, issue) && issue.find("invalid ownership receipt") != std::string::npos,
      "altered directory-alias ownership metadata was accepted");
  write(receipt, metadata);
  require(e::publish_runtime_bundle(root, bundle, issue), "restoring exact ownership metadata did not recover runtime publication");
  for (const auto &invalid : {std::string{"../escape"}, std::string{"/absolute"}, std::string(64, 'A'), std::string(63, 'a'),
        std::string(65, 'a'), std::string{".."}, producer + "/../escape"})
  {
    auto rejected = bundle; rejected.fingerprint = e::sha256_hex(invalid); rejected.directoryAliases = {invalid};
    require(!e::publish_runtime_bundle(root, rejected, issue) && issue.find("alias") != std::string::npos &&
        !fs::exists(root / ".vix-runtime" / rejected.fingerprint), "invalid runtime alias created publication state");
  }
  auto empty = bundle; empty.libraries.clear(); empty.expectedDigests.clear();
  require(!e::publish_runtime_bundle(root, empty, issue) && issue.find("nonempty verified library closure") != std::string::npos,
      "empty runtime closure silently accepted an unproduced alias");
  auto collision = bundle; collision.libraries.emplace(".vix-runtime", source); collision.expectedDigests.emplace(".vix-runtime", *original);
  require(!e::publish_runtime_bundle(root, collision, issue) && issue.find("collide") != std::string::npos,
      "runtime alias directory collided with a published image");
  const auto concurrentRoot = root / "concurrent"; fs::create_directories(concurrentRoot);
  std::latch ready{2};
  const auto publish = [&] {
    ready.count_down(); ready.wait(); std::string diagnostic;
    require(e::publish_runtime_bundle(concurrentRoot, bundle, diagnostic), "concurrent runtime alias publication failed");
  };
  auto first = std::async(std::launch::async, publish); auto second = std::async(std::launch::async, publish);
  first.get(); second.get();
  const auto concurrent = concurrentRoot / ".vix-runtime" / bundle.fingerprint;
  require(e::sha256_file(concurrent / ".vix-runtime" / producer / "libfixture.so") == original,
      "concurrent runtime alias publication exposed unverified contents");
  e::RuntimeBundle flat{e::sha256_hex("legacy flat runtime"), bundle.libraries, bundle.expectedDigests};
  require(e::publish_runtime_bundle(root, flat, issue) && e::publish_runtime_bundle(root, flat, issue),
      "legacy flat runtime publication lost compatibility");
  std::cout << "Runtime directory alias publication: PASS\n";
}
catch (const std::exception &error)
{ std::cerr << error.what() << '\n'; return 1; }
