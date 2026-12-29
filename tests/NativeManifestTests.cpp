#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <cassert>
#include <chrono>
#include <fstream>
#include <thread>
#include <tuple>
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
namespace
{
  void system_requirements_contract()
  {
    const std::string prefix = "format=2\n[project]\nname=\"system\"\n[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\n";
    const auto parsed = n::parse_native_manifest_text(prefix + "system={private=[\"threads\"]}\n");
    assert(parsed.valid() && n::validate_native_project(*parsed.value).valid());
    const auto &requirement = parsed.value->targets.front().systemRequirements.front();
    assert(requirement.kind == n::SystemRequirementKind::threads && requirement.visibility == n::UsageVisibility::private_);
    assert(n::to_string(requirement.kind) == "threads");
    const auto framework = n::parse_native_manifest_text(prefix + "system={private=[\"framework:CoreFoundation\"]}\n");
    assert(framework.valid() && n::validate_native_project(*framework.value).valid());
    const auto &frameworkRequirement = framework.value->targets.front().systemRequirements.front();
    assert(frameworkRequirement.kind == n::SystemRequirementKind::apple_framework && frameworkRequirement.name == "CoreFoundation" &&
        n::to_string(frameworkRequirement) == "framework:CoreFoundation");
    for (const auto &bundle : {std::string{}, std::string{"-option"}, std::string{"../outside"}, std::string{"with space"},
        std::string{"@response"}, std::string{"/absolute"}, std::string{"bad;command"}, std::string{"bad\\path"}, std::string(129, 'x')})
    {
      const auto badFramework = n::parse_native_manifest_text(prefix + "system={private=['framework:" + bundle + "']}\n");
      assert(!badFramework.valid() && badFramework.issues.front().code == n::ParseErrorCode::invalid_value &&
          badFramework.issues.front().fieldPath == "targets[0].system.private[0]");
    }
    auto invalidFramework = *framework.value;
    invalidFramework.targets.front().systemRequirements.front().name = "../outside";
    assert(!n::validate_native_project(invalidFramework).valid());
    auto unexpectedName = *parsed.value; unexpectedName.targets.front().systemRequirements.front().name = "CoreFoundation";
    assert(!n::validate_native_project(unexpectedName).valid());
    const auto conditionalFramework = n::parse_native_manifest_text(prefix +
        "[[targets.platform-requirements]]\nwhen={os=['macos']}\nsystem={private=['framework:Foundation']}\n");
    assert(conditionalFramework.valid());
    const auto macFramework = n::select_native_requirements(conditionalFramework.value->targets.front(),
        {n::NativeOperatingSystem::macos, n::NativeArchitecture::aarch64});
    const auto linuxFramework = n::select_native_requirements(conditionalFramework.value->targets.front(),
        {n::NativeOperatingSystem::linux_, n::NativeArchitecture::x86_64});
    assert(macFramework.valid() && macFramework.target->systemRequirements.size() == 1 &&
        macFramework.target->systemRequirements.front().name == "Foundation" &&
        linuxFramework.valid() && linuxFramework.target->systemRequirements.empty());
    const auto ipo = n::parse_native_manifest_text(prefix + "interprocedural-optimization=true\n");
    assert(ipo.valid() && n::validate_native_project(*ipo.value).valid());
    assert(ipo.value->targets.front().interproceduralOptimization == true);
    const auto noIpo = n::parse_native_manifest_text(prefix + "interprocedural-optimization=false\n");
    assert(noIpo.valid() && noIpo.value->targets.front().interproceduralOptimization == false);
    const auto badIpo = n::parse_native_manifest_text(prefix + "interprocedural-optimization=\"yes\"\n");
    assert(!badIpo.valid() && badIpo.issues.front().code == n::ParseErrorCode::wrong_type &&
        badIpo.issues.front().fieldPath == "targets[0].interprocedural-optimization");
    const auto profiles = n::parse_native_manifest_text(prefix + "interprocedural-optimization={debug=false,release=true}\n");
    assert(profiles.valid() && n::validate_native_project(*profiles.value).valid());
    const auto &profileTarget = profiles.value->targets.front();
    assert(!profileTarget.interproceduralOptimization && n::native_interprocedural_optimization(profileTarget, "debug") == false);
    assert(n::native_interprocedural_optimization(profileTarget, "release") == true);
    const auto partial = n::parse_native_manifest_text(prefix + "interprocedural-optimization={release=false}\n");
    assert(partial.valid() && !n::native_interprocedural_optimization(partial.value->targets.front(), "debug") &&
        n::native_interprocedural_optimization(partial.value->targets.front(), "release") == false);
    for (const auto &[declaration, code, field] : {
        std::tuple{"{}", n::ParseErrorCode::invalid_value, "targets[0].interprocedural-optimization"},
        std::tuple{"{debug=1}", n::ParseErrorCode::wrong_type, "targets[0].interprocedural-optimization.debug"},
        std::tuple{"{Release=true}", n::ParseErrorCode::unknown_field, "targets[0].interprocedural-optimization.Release"}})
    {
      const auto rejected = n::parse_native_manifest_text(prefix + "interprocedural-optimization=" + declaration + "\n");
      assert(!rejected.valid() && rejected.issues.front().code == code && rejected.issues.front().fieldPath == field);
    }
    auto ambiguous = *profiles.value; ambiguous.targets.front().interproceduralOptimization = true;
    assert(!n::validate_native_project(ambiguous).valid());
    auto legacyProfiles = *profiles.value; legacyProfiles.format = 1;
    assert(!n::validate_native_project(legacyProfiles).valid());
    auto interfaceIpo = *ipo.value;
    interfaceIpo.targets.front().kind = n::TargetKind::interface_library;
    interfaceIpo.targets.front().sources.clear();
    assert(!n::validate_native_project(interfaceIpo).valid());
    auto legacyIpo = *ipo.value; legacyIpo.format = 1;
    assert(!n::validate_native_project(legacyIpo).valid());
    const auto math = n::parse_native_manifest_text(prefix + "system={private=[\"math\"]}\n");
    assert(math.valid() && n::validate_native_project(*math.value).valid());
    assert(math.value->targets.front().systemRequirements.front().kind == n::SystemRequirementKind::math &&
        n::to_string(n::SystemRequirementKind::math) == "math");
    for (const auto &[suffix, code, field] : {
        std::tuple{"system={private=[\"pthread\"]}", n::ParseErrorCode::invalid_value, "targets[0].system.private[0]"},
        std::tuple{"system={private=[\"-lpthread\"]}", n::ParseErrorCode::invalid_value, "targets[0].system.private[0]"},
        std::tuple{"system={private=[\"-lm\"]}", n::ParseErrorCode::invalid_value, "targets[0].system.private[0]"},
        std::tuple{"system={private=[\"m\"]}", n::ParseErrorCode::invalid_value, "targets[0].system.private[0]"},
        std::tuple{"system={private=[17]}", n::ParseErrorCode::wrong_type, "targets[0].system.private[0]"},
        std::tuple{"system={private=\"threads\"}", n::ParseErrorCode::wrong_type, "targets[0].system.private"},
        std::tuple{"system={privte=[\"threads\"]}", n::ParseErrorCode::unknown_field, "targets[0].system.privte"},
        std::tuple{"system=17", n::ParseErrorCode::wrong_type, "targets[0].system"}})
    {
      const auto rejected = n::parse_native_manifest_text(prefix + suffix, "invalid-system.toml");
      assert(!rejected.valid() && rejected.issues.front().code == code && rejected.issues.front().fieldPath == field);
      assert(rejected.issues.front().location && rejected.issues.front().location->source == "invalid-system.toml");
    }
    auto legacy = prefix; legacy.replace(legacy.find("format=2"), 8, "format=1");
    const auto refused = n::parse_native_manifest_text(legacy + "system={private=[\"threads\"]}");
    assert(!refused.valid() && refused.issues.front().code == n::ParseErrorCode::unknown_field);
    auto project = *parsed.value;
    project.format = 1;
    auto invalid = n::validate_native_project(project);
    assert(!invalid.valid() && invalid.issues.front().code == n::ProjectValidationCode::invalid_system_requirement);
    project = *parsed.value;
    project.targets.front().systemRequirements.front().kind = static_cast<n::SystemRequirementKind>(99);
    invalid = n::validate_native_project(project);
    assert(!invalid.valid() && invalid.issues.front().code == n::ProjectValidationCode::invalid_system_requirement);
    project = *parsed.value;
    project.targets.front().systemRequirements.front().visibility = n::UsageVisibility::public_;
    invalid = n::validate_native_project(project);
    assert(!invalid.valid() && invalid.issues.front().code == n::ProjectValidationCode::invalid_visibility);
  }
}
int main()
{
  system_requirements_contract();
  n::NativeProject localOnly{1, "local", std::nullopt, {}, {}};
  assert(localOnly.packages.empty());
  auto value = n::parse_native_manifest_text(manifest, "virtual-cell-1");
  assert(value.valid() && value.value->targets.size() == 1 && value.value->packages.size() == 1);
  auto bad = n::parse_native_manifest_text("format=3\n", "virtual-cell-2");
  assert(!bad.valid() && bad.issues[0].code == n::ParseErrorCode::unsupported_format);
  assert(bad.issues[0].location && bad.issues[0].location->source == "virtual-cell-2");
  assert(bad.issues[0].location->line == 1);
  assert(!n::parse_native_manifest_text("format=1\nunknown=true\n").valid());
  assert(!n::parse_native_manifest_text("format=\"").valid());
  constexpr auto cManifest = R"(format=2
[project]
name="c-project"
c-standard="c17"
[[targets]]
name="c-lib"
kind="static"
language="c"
c-standard="c11"
sources=["source.data"]
)";
  const auto cProject = n::parse_native_manifest_text(cManifest);
  assert(cProject.valid() && cProject.value->format == 2);
  assert(cProject.value->cStandard == n::CStandard::c17);
  assert(cProject.value->targets[0].cStandard == n::CStandard::c11);
  assert(cProject.value->targets[0].language == n::NativeLanguage::c);
  for (const auto &[from, to, field, code] : {
      std::tuple{"format=2", "format=1", "project.c-standard", n::ParseErrorCode::unknown_field},
      std::tuple{"c17", "c18", "project.c-standard", n::ParseErrorCode::invalid_value},
      std::tuple{"language=\"c\"", "language=\"rust\"", "targets[0].language", n::ParseErrorCode::invalid_value},
      std::tuple{"language=\"c\"", "language=17", "targets[0].language", n::ParseErrorCode::wrong_type}})
  {
    std::string text = cManifest;
    text.replace(text.find(from), std::string_view{from}.size(), to);
    const auto rejected = n::parse_native_manifest_text(text);
    assert(!rejected.valid() && rejected.issues[0].code == code && rejected.issues[0].fieldPath == field);
  }
  constexpr auto importedManifest = R"(format=2
[project]
name="imported"
[[targets]]
name="vendor"
kind="static"
artifact="vendor/libvendor.a"
language="c"
)";
  const auto imported = n::parse_native_manifest_text(importedManifest);
  assert(imported.valid() && imported.value->targets.front().sources.empty());
  assert(imported.value->targets.front().artifact == "vendor/libvendor.a");
  for (const auto &[from, to, field, code] : {
      std::tuple{"format=2", "format=1", "targets[0].artifact", n::ParseErrorCode::unknown_field},
      std::tuple{"artifact=\"vendor/libvendor.a\"", "artifact=17", "targets[0].artifact", n::ParseErrorCode::wrong_type}})
  {
    auto text = std::string{importedManifest};
    text.replace(text.find(from), std::string_view{from}.size(), to);
    const auto rejected = n::parse_native_manifest_text(text);
    assert(!rejected.valid() && rejected.issues.front().code == code && rejected.issues.front().fieldPath == field);
  }
  const auto named = n::parse_native_manifest_text(R"(format=2
[project]
name="named"
[[targets]]
name="internal"
kind="shared"
sources=["library.cpp"]
output-name="public-api"
library-prefix=""
shared-version={version="1.2.3",abi="1"}
)");
  assert(named.valid());
  assert(named.value->targets.front().outputName == "public-api");
  assert(named.value->targets.front().libraryPrefix == "");
  assert(named.value->targets.front().sharedVersion->version == "1.2.3");
  assert(named.value->targets.front().sharedVersion->abi == "1");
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
