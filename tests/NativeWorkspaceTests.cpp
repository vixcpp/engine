#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/ContentHash.hpp>
#include <cassert>
#include <atomic>
#include <chrono>
#include <fstream>
#include <iostream>
namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace
{
  void write(const fs::path &path, std::string_view text)
  { std::ofstream output(path, std::ios::binary); output << text; assert(output.good()); }
  void rejected(const fs::path &root, std::string_view reason)
  {
    const auto result = n::load_native_workspace(root);
    assert(!result.valid() && !result.cancelled && !result.issues.empty());
    if (result.issues.front().message.find(reason) == std::string::npos)
      std::cerr << "Expected: " << reason << "; received: " << result.issues.front().message << '\n';
    assert(result.issues.front().message.find(reason) != std::string::npos);
    assert(result.issues.front().location && !result.issues.front().location->source.empty());
  }
}
int main()
{
  const auto base = fs::temp_directory_path() / ("vix-workspace-model-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto root = base / "root";
  fs::create_directories(root / "headers/include");
  fs::create_directories(root / "library");
  constexpr auto workspace = R"(format=2
[project]
name="workspace"
[[workspace.members]]
name="headers"
path="headers"
[[workspace.members]]
name="library"
path="library"
)";
  constexpr auto headers = R"(format=2
[project]
name="headers"
[[targets]]
name="headers"
kind="interface"
includes={interface=["include"]}
)";
  constexpr auto library = R"(format=2
[project]
name="library"
[[targets]]
name="core"
kind="static"
sources=["core.cpp"]
[[targets.local-uses]]
member="headers"
target="headers"
visibility="public"
)";
  write(root / "vix.toml", workspace);
  write(root / "headers/vix.toml", headers);
  write(root / "library/vix.toml", library);
  write(root / "library/core.cpp", "int value(){return 41;}\n");
  const auto loaded = n::load_native_workspace(root);
  assert(loaded.valid() && loaded.value->projects.size() == 3 && loaded.value->targets.size() == 2);
  assert(loaded.value->targetIdentities.contains("library::core"));
  assert(loaded.value->configurationInputs.size() == 3 && loaded.value->defaultTargets.size() == 1);
  assert(loaded.value->projects.back().project.targets.front().localUses.size() == 1);
  for (const auto &entry : loaded.value->targets) assert(entry.target.localUses.empty());
  assert(loaded.value->targets.back().resolvedUses.size() == 1 &&
      loaded.value->targets.back().resolvedUses.front().target == loaded.value->targetIdentities.at("headers::headers"));
  const auto documents = n::read_native_project_documents(root);
  assert(documents.valid() && documents.value->size() == 3);
  fs::remove(root / "library/vix.toml");
  const auto missingMember = n::read_native_project_documents(root);
  assert(!missingMember.valid() && missingMember.value && missingMember.value->size() == 2);
  assert(missingMember.value->front().project.members.size() == 2 && !missingMember.issues.empty());
  const auto unresolvedMissingMember = n::load_native_workspace(root);
  assert(!unresolvedMissingMember.valid() && !unresolvedMissingMember.value);
  write(root / "library/vix.toml", "invalid = [\n");
  const auto invalidMember = n::read_native_project_documents(root);
  assert(!invalidMember.valid() && invalidMember.value && invalidMember.value->size() == 2);
  write(root / "library/vix.toml", library);
  fs::remove(root / "library/core.cpp");
  assert(n::read_native_project_documents(root).valid());
  rejected(root, "source file does not exist");
  write(root / "library/core.cpp", "int value(){return 41;}\n");

  n::NativeBuildPlan guard;
  guard.configurationInputs = loaded.value->configurationInputs;
  std::string diagnostic;
  assert(n::native_plan_configuration_matches(guard, diagnostic));
  auto wrongRoot = guard;
  wrongRoot.configurationInputs.front().sourceRootAtLoad = root / "headers";
  assert(!n::native_plan_configuration_matches(wrongRoot, diagnostic) &&
      diagnostic.find("configuration source root changed") != std::string::npos);
  write(root / "library/vix.toml", std::string{library} + "\n# changed after loading\n");
  assert(!n::native_plan_configuration_matches(guard, diagnostic));
  assert(diagnostic.find("library") != std::string::npos);
  write(root / "library/vix.toml", library);
#ifndef _WIN32
  // Equal manifest bytes do not identify which source tree a declared member
  // path selects. Keep the old tree accessible while replacing only the alias.
  fs::rename(root / "library", root / "library-a");
  fs::copy(root / "library-a", root / "library-b", fs::copy_options::recursive);
  write(root / "library-b/core.cpp", "int value(){return 42;}\n");
  assert(vix::engine::sha256_file(root / "library-a/vix.toml") == vix::engine::sha256_file(root / "library-b/vix.toml"));
  fs::create_directory_symlink(root / "library-a", root / "library");
  const auto aliased = n::load_native_workspace(root);
  assert(aliased.valid());
  n::NativeBuildPlan aliasGuard;
  aliasGuard.configurationInputs = aliased.value->configurationInputs;
  assert(n::native_plan_configuration_matches(aliasGuard, diagnostic));
  fs::remove(root / "library");
  fs::create_directory_symlink(root / "library-b", root / "library");
  assert(!n::native_plan_configuration_matches(aliasGuard, diagnostic));
  assert(diagnostic.find("configuration source root changed") != std::string::npos);
  fs::remove(root / "library");
  fs::create_directory_symlink(root / "library-a", root / "library");
  assert(n::native_plan_configuration_matches(aliasGuard, diagnostic));
  fs::remove(root / "library");
  fs::rename(root / "library-a", root / "library");
  fs::remove_all(root / "library-b");
  const auto rootAlias = base / "root-alias", otherRoot = base / "other-root";
  fs::copy(root, otherRoot, fs::copy_options::recursive);
  write(otherRoot / "library/core.cpp", "int value(){return 43;}\n");
  fs::create_directory_symlink(root, rootAlias);
  const auto aliasedRoot = n::load_native_workspace(rootAlias);
  assert(aliasedRoot.valid() && aliasedRoot.value->projects.front().declaredRoot == rootAlias &&
      fs::equivalent(aliasedRoot.value->projects.front().root, root));
  aliasGuard.configurationInputs = aliasedRoot.value->configurationInputs;
  assert(n::native_plan_configuration_matches(aliasGuard, diagnostic));
  fs::remove(rootAlias); fs::create_directory_symlink(otherRoot, rootAlias);
  assert(!n::native_plan_configuration_matches(aliasGuard, diagnostic) &&
      diagnostic.find("configuration source root changed") != std::string::npos);
  fs::remove(rootAlias); fs::create_directory_symlink(root, rootAlias);
  assert(n::native_plan_configuration_matches(aliasGuard, diagnostic));
  fs::remove(rootAlias); fs::remove_all(otherRoot);
#endif
  auto text = std::string{library};
  text.replace(text.find("member=\"headers\""), 16, "member=\"missing\"");
  write(root / "library/vix.toml", text);
  rejected(root, "unknown workspace target: missing::headers");
  write(root / "library/vix.toml", library);
  write(root / "headers/vix.toml", std::string{headers} + R"(
[[targets.local-uses]]
member="library"
target="core"
visibility="interface"
)");
  rejected(root, "cyclic");
  write(root / "headers/vix.toml", headers);
  write(root / "library/vix.toml", std::string{library} + R"(
[[targets.package-uses]]
package="unresolved"
target="unresolved"
visibility="private"
)");
  rejected(root, "resolved dependency provider");
  const auto unresolvedDeclarations = n::read_native_project_documents(root);
  assert(unresolvedDeclarations.valid() && unresolvedDeclarations.value->back().project.targets.front().packageUses.size() == 1);

  write(root / "library/vix.toml", library);
  write(root / "vix.toml", std::string{workspace} + R"(
[[workspace.members]]
name="headers"
path="headers"
)");
  rejected(root, "unique nonempty ASCII identifiers");
  text = workspace;
  text.replace(text.find("path=\"library\""), 14, "path=\"../outside\"");
  write(root / "vix.toml", text);
  rejected(root, "remain within the workspace root");
  text = workspace;
  text.replace(text.find("path=\"library\""), 14, "path=\"missing\"");
  write(root / "vix.toml", text);
  rejected(root, "member directory is unavailable");
  write(root / "vix.toml", workspace);
  write(root / "library/vix.toml", R"(format=2
[project]
name="nested"
[[workspace.members]]
name="child"
path="child"
)");
  rejected(root, "nested workspace declarations");
  write(root / "library/vix.toml", library);
#ifndef _WIN32
  fs::create_directories(base / "outside");
  fs::create_directory_symlink(base / "outside", root / "escape");
  text = workspace;
  text.replace(text.find("path=\"library\""), 14, "path=\"escape\"");
  write(root / "vix.toml", text);
  rejected(root, "resolves outside");
  write(root / "vix.toml", workspace);
#endif
  // UTF-8 declaration paths are independent of the process locale.
  const auto unicode = fs::path{u8"membre-\u00e9 \u03bb"};
  fs::rename(root / "library", root / unicode);
  text = workspace;
  const auto unicodeBytes = unicode.generic_u8string();
  const std::string declared{reinterpret_cast<const char *>(unicodeBytes.data()), unicodeBytes.size()};
  text.replace(text.find("path=\"library\""), 14, "path=\"" + declared + "\"");
  write(root / "vix.toml", text);
  const auto unicodeWorkspace = n::load_native_workspace(root);
  assert(unicodeWorkspace.valid());
  assert(fs::equivalent(unicodeWorkspace.value->projects.back().root, root / unicode));
  write(root / unicode / "vix.toml", std::string{library} + R"(
[[targets]]
name="app"
kind="executable"
sources=["core.cpp"]
[[tests]]
name="ambiguous::name"
target="app"
)");
  rejected(root, "workspace test names cannot contain");
  write(root / unicode / "vix.toml", library);
  fs::rename(root / unicode, root / "library");
  write(root / "vix.toml", workspace);
  std::string tooMany = "format=2\n[project]\nname=\"budget\"\n";
  for (int index = 0; index < 4097; ++index)
    tooMany += "[[workspace.members]]\nname=\"member" + std::to_string(index) + "\"\npath=\"missing\"\n";
  write(root / "vix.toml", tooMany);
  rejected(root, "workspace exceeds its loading budget");
  write(root / "vix.toml", std::string(16 * 1024 * 1024 + 1, ' '));
  const auto oversized = n::read_native_project(root);
  assert(!oversized.valid() && oversized.issues.front().message.find("16 MiB limit") != std::string::npos);
  write(root / "vix.toml", workspace);
  std::atomic<bool> stop{true};
  vix::engine::process::ObservationOptions observation;
  observation.stopRequested = &stop;
  const auto cancelled = n::load_native_workspace(root, &observation);
  assert(!cancelled.valid() && cancelled.cancelled);
  const auto cancelledDocuments = n::read_native_project_documents(root, &observation);
  assert(!cancelledDocuments.valid() && cancelledDocuments.cancelled);

  stop.store(false);
  assert(n::load_native_workspace(root, &observation).valid());
  fs::remove_all(base);
}
