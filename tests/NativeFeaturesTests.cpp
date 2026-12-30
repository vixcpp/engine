#include <vix/engine/NativeFeatures.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
namespace n = vix::engine::native;
namespace fs = std::filesystem;
using namespace vix::engine;
namespace
{
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
  std::string manifest(bool enabled)
  {
    return std::string{"format=2\n[project]\nname=\"native-features\"\nfeatures="} +
        (enabled ? "[\"extra\"]\n" : "[]\n") + R"([[features]]
name="base"
[[features]]
name="extra"
requires=["base"]
conflicts=["tiny"]
[[features]]
name="tiny"
[[targets]]
name="optional"
kind="static"
requires-features=["extra"]
sources=["optional.cpp"]
definitions={public=["HAS_EXTRA=1"]}
[[targets]]
name="unavailable"
kind="executable"
requires-features=["tiny"]
sources=["unavailable.cpp"]
[[targets.configured-headers]]
input="unavailable.in"
output="unavailable.hpp"
visibility="private"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
[[targets.feature-uses]]
target="optional"
visibility="private"
requires-features=["extra"]
[[tests]]
name="consumer"
target="app"
[[tests]]
name="unavailable"
target="unavailable"
)";
  }
  void model()
  {
    const auto parsed = n::parse_native_manifest_text(manifest(true));
    require(parsed.valid(), "feature declarations failed parsing");
    const auto &raw = *parsed.value;
    require(!n::resolve_target_closure(raw.targets, {"app"}).valid(), "unconfigured structural resolution ignored optional edges");
    const auto on = n::configure_native_features(raw);
    require(on.valid() && on.project->enabledFeatures == std::vector<std::string>{"base", "extra"}, "feature requirement closure lost");
    require(on.project->targets.size() == 2 && on.project->targets.back().uses.size() == 1 && on.project->tests.size() == 1,
        "feature projection lost targets, conditional uses or test ownership");
    require(raw.targets.size() == 3 && raw.targets.back().uses.empty() && raw.tests.size() == 2, "configuration mutated original declarations");
    auto disabled = raw; disabled.enabledFeatures.clear();
    const auto off = n::configure_native_features(disabled);
    require(off.valid() && off.project->targets.size() == 1 && off.project->targets.front().uses.empty(), "disabled target or link leaked");
    auto together = raw; together.features[1].conflicts.clear();
    together.targets.front().requiresFeatures = {"extra", "tiny"};
    together.targets.back().featureUses.front().requiresFeatures = {"extra", "tiny"};
    const auto oneFeature = n::configure_native_features(together);
    require(oneFeature.valid() && oneFeature.project->targets.size() == 1, "feature lists used OR instead of AND");
    together.enabledFeatures.push_back("tiny");
    const auto bothFeatures = n::configure_native_features(together);
    require(bothFeatures.valid() && bothFeatures.project->targets.size() == 3, "combined feature predicates did not enable their target");
    auto local = raw;
    local.members = {{"member", "member"}};
    local.targets.back().localUses = {{n::UsageVisibility::private_, "member", "optional", {"extra"}}};
    require(!n::resolve_target_closure(local.targets, {"app"}).valid(), "unconfigured local feature edge was ignored");
    const auto localOn = n::configure_native_features(local);
    require(localOn.valid() && localOn.project->targets.back().localUses.size() == 1 &&
        localOn.project->targets.back().localUses.front().requiresFeatures.empty(), "selected local edge was not configured");
    local.enabledFeatures.clear();
    const auto localOff = n::configure_native_features(local);
    require(localOff.valid() && localOff.project->targets.back().localUses.empty(), "disabled local edge was retained");
    local.targets.back().localUses.front().requiresFeatures = {"unknown"};
    const auto localUnknown = n::configure_native_features(local);
    require(!localUnknown.valid() && localUnknown.validation.issues.front().subject.find("local-uses") != std::string::npos,
        "unknown local-use feature lost its constraint context");
    auto memberOptions = raw;
    memberOptions.members = {{"member", "member", std::vector<std::string>{"child-only"}}};
    require(n::validate_native_project(memberOptions).valid(), "member selection was resolved against the root feature catalog");
    memberOptions.members.front().features = std::vector<std::string>{"child-only", "child-only"};
    require(!n::validate_native_workspace_members(memberOptions).valid(), "duplicate member feature selection accepted");
    const auto memberType = n::parse_native_manifest_text("format=2\n[project]\nname=\"typed\"\n"
        "[[workspace.members]]\nname=\"member\"\npath=\"member\"\nfeatures=true\n", "workspace.toml");
    require(!memberType.valid() && memberType.issues.front().code == n::ParseErrorCode::wrong_type &&
        memberType.issues.front().fieldPath == "workspace.members[0].features" && memberType.issues.front().location,
        "member feature type error lost its field or position");
    const auto conditionType = n::parse_native_manifest_text("format=2\n[project]\nname=\"typed\"\n"
        "[[workspace.members]]\nname=\"member\"\npath=\"member\"\nrequires-features=true\n", "workspace.toml");
    require(!conditionType.valid() && conditionType.issues.front().code == n::ParseErrorCode::wrong_type &&
        conditionType.issues.front().fieldPath == "workspace.members[0].requires-features" && conditionType.issues.front().location,
        "member condition type error lost its field or position");
    auto gatedMember = raw;
    gatedMember.features[1].conflicts.clear();
    gatedMember.members = {{"member", "member", std::vector<std::string>{"child-only"}, {"base", "tiny"}}};
    const auto gatedOff = n::configure_native_features(gatedMember);
    require(gatedOff.valid() && gatedOff.project->members.empty(), "member predicate used OR instead of AND");
    gatedMember.enabledFeatures.push_back("tiny");
    const auto gatedOn = n::configure_native_features(gatedMember);
    require(gatedOn.valid() && gatedOn.project->members.size() == 1 && gatedOn.project->members.front().requiresFeatures.empty() &&
        gatedOn.project->members.front().features == gatedMember.members.front().features && gatedMember.members.front().requiresFeatures.size() == 2,
        "member predicate leaked into its own feature scope or modified parsed declarations");
    gatedMember.members.front().requiresFeatures.push_back("tiny");
    require(!n::configure_native_features(gatedMember).valid(), "duplicate member predicate accepted");
    auto invalid = raw; invalid.enabledFeatures.push_back("tiny");
    const auto conflict = n::configure_native_features(invalid);
    require(!conflict.valid() && conflict.validation.issues.front().message.find("conflict") != std::string::npos, "feature conflict ignored");
    invalid = raw; invalid.enabledFeatures.clear(); invalid.features.front().requiresFeatures = {"extra"};
    const auto cycle = n::configure_native_features(invalid);
    require(!cycle.valid() && cycle.validation.issues.front().message.find("cyclic") != std::string::npos, "disabled feature cycle accepted");
    invalid = raw; invalid.features[1].requiresFeatures.push_back("unknown");
    require(!n::configure_native_features(invalid).valid(), "unknown feature prerequisite accepted");
    invalid = raw; invalid.targets.back().featureUses.front().requiresFeatures.clear();
    require(!n::configure_native_features(invalid).valid(), "unconditional use disguised as a feature condition");
    auto negative = raw;
    n::NativeTarget fallback; fallback.name = "fallback"; fallback.kind = n::TargetKind::interface_library;
    negative.targets.back().featureUses.push_back({n::UsageVisibility::private_, "fallback", {}, {"extra"}});
    negative.targets.push_back(fallback);
    const auto checkFallback = [&](const n::NativeFeatureConfiguration &configuration, bool expected) {
      require(configuration.valid(), "negative feature predicate rejected valid configuration");
      const auto app = std::find_if(configuration.project->targets.begin(), configuration.project->targets.end(),
          [](const auto &target) { return target.name == "app"; });
      require(app != configuration.project->targets.end(), "feature projection lost consumer");
      require(std::any_of(app->uses.begin(), app->uses.end(), [](const auto &use) { return use.target == "fallback"; }) == expected,
          "negative feature condition did not use the enabled prerequisite closure");
    };
    checkFallback(n::configure_native_features(negative), false);
    negative.enabledFeatures.clear();
    checkFallback(n::configure_native_features(negative), true);
    auto combined = negative;
    combined.targets[2].featureUses.back().requiresFeatures = {"base"};
    checkFallback(n::configure_native_features(combined), false);
    combined.enabledFeatures = {"base"};
    checkFallback(n::configure_native_features(combined), true);
    combined.enabledFeatures = {"extra"};
    checkFallback(n::configure_native_features(combined), false);
    combined.targets[2].featureUses.back().requiresFeatures.clear();
    combined.targets[2].featureUses.back().excludesFeatures = {"base"};
    checkFallback(n::configure_native_features(combined), false);
    auto invalidNegative = negative;
    invalidNegative.targets[2].featureUses.back().excludesFeatures = {"unknown"};
    require(!n::configure_native_features(invalidNegative).valid(), "unknown excluded feature accepted");
    invalidNegative = negative;
    invalidNegative.targets[2].featureUses.back().excludesFeatures = {"extra", "extra"};
    require(!n::configure_native_features(invalidNegative).valid(), "duplicate excluded feature accepted");
    invalidNegative = negative;
    invalidNegative.targets[2].featureUses.back().requiresFeatures = {"extra"};
    require(!n::configure_native_features(invalidNegative).valid(), "impossible required/excluded predicate accepted");
    invalidNegative = negative;
    invalidNegative.targets[2].featureUses.back().excludesFeatures.resize(257, "extra");
    invalidNegative.targets[2].featureUses.back().requiresFeatures.resize(257, "base");
    require(!n::configure_native_features(invalidNegative).valid(), "excluded feature budget ignored");
    for (const auto value : {"42", "'extra'", "[1]"})
    {
      const auto rejected = n::parse_native_manifest_text(std::string{"format=2\n[project]\nname='negative-types'\n"
          "[[features]]\nname='extra'\n[[targets]]\nname='app'\nkind='interface'\n"
          "feature-uses=[{target='app',visibility='interface',excludes-features="} + value + "}]\n");
      require(!rejected.valid() && rejected.issues.front().fieldPath.find("excludes-features") != std::string::npos,
          "malformed excluded feature lost its field diagnostic");
    }
    invalid = raw; invalid.targets.back().uses.push_back({n::UsageVisibility::private_, "unavailable"});
    const auto unavailable = n::configure_native_features(invalid);
    require(!unavailable.valid() && std::any_of(unavailable.validation.issues.begin(), unavailable.validation.issues.end(), [](const auto &issue) {
      return issue.code == n::ProjectValidationCode::unknown_target;
    }), "active edge to disabled target was silently removed");
    invalid = raw; invalid.features.front().name = std::string(129, 'x');
    require(!n::configure_native_features(invalid).valid(), "oversized feature identity accepted");
    invalid = raw; invalid.enabledFeatures = {"\x1b[31m"};
    const auto control = n::configure_native_features(invalid);
    require(!control.valid() && control.validation.issues.front().message.find('\x1b') == std::string::npos,
        "invalid feature identity escaped into a diagnostic message");
    invalid = raw; invalid.features.resize(257);
    require(!n::configure_native_features(invalid).valid(), "feature budget ignored");
    invalid = raw;
    invalid.targets.front().featureUses = {{n::UsageVisibility::private_, "app", {"extra"}}};
    require(!n::configure_native_features(invalid).valid(), "enabled conditional target cycle accepted");
    invalid.enabledFeatures.clear();
    require(n::configure_native_features(invalid).valid(), "inactive conditional edge formed a false cycle");
    auto wrongType = manifest(true);
    wrongType.replace(wrongType.find("features=[\"extra\"]"), std::string{"features=[\"extra\"]"}.size(), "features=true");
    const auto typed = n::parse_native_manifest_text(wrongType);
    require(!typed.valid() && typed.issues.front().code == n::ParseErrorCode::wrong_type && typed.issues.front().fieldPath == "project.features", "feature selection type error lost");
    auto unknown = manifest(true); unknown.insert(unknown.find("requires=["), "unsupported=true\n");
    const auto malformed = n::parse_native_manifest_text(unknown, "feature.toml");
    require(!malformed.valid() && malformed.issues.front().code == n::ParseErrorCode::unknown_field &&
        malformed.issues.front().location && malformed.issues.front().location->source == "feature.toml", "feature diagnostic lost field/location");
    auto legacy = manifest(false); legacy.replace(0, 8, "format=1");
    require(!n::parse_native_manifest_text(legacy).valid(), "legacy format accepted features");
    for (unsigned repeat = 0; repeat < 8; ++repeat)
    {
      auto a = std::async(std::launch::async, [&] { return n::configure_native_features(raw); });
      auto b = std::async(std::launch::async, [&] { return n::configure_native_features(disabled); });
      const auto first = a.get(), second = b.get();
      require(first.valid() && second.valid() && first.project->targets.size() == 2 && second.project->targets.size() == 1, "concurrent feature analyses shared state");
    }
  }
#ifdef VIX_ENGINE_TEST_COMPILER
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        auto candidate = fs::temp_directory_path() / ("vix-native-features-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = std::move(candidate); return; }
      }
      throw std::runtime_error("cannot create isolated feature fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete; Root &operator=(const Root &) = delete;
  };
  void write(const fs::path &path, std::string_view text)
  { fs::create_directories(path.parent_path()); std::ofstream out(path, std::ios::binary); out << text; require(out.good(), "fixture write failed"); }
  void check(const NativeBuildResult &built)
  { if (!built.success()) { std::cerr << built.diagnostic << '\n'; for (const auto &task : built.execution.taskResults) std::cerr << task.output; } require(built.success(), "feature build failed"); }
  void run(const NativeBuildResult &built, std::string_view target, int expected)
  {
    const auto artifact = std::find_if(built.plan.artifacts.begin(), built.plan.artifacts.end(), [&](const auto &item) { return item.target == target; });
    require(artifact != built.plan.artifacts.end(), "feature executable missing");
    process::Command command; command.argv = {artifact->path.string()};
    const auto executed = process::execute(command);
    require(executed.started && executed.exitCode == expected, "executable did not reflect selected features");
  }
  void conditional_local_edges(const fs::path &root)
  {
    write(root / "member/vix.toml", "format=2\n[project]\nname=\"optional-member\"\n"
        "[[targets]]\nname=\"optional\"\nkind=\"static\"\ndefault-build=false\nsources=[\"optional.cpp\"]\n"
        "definitions={public=[\"HAS_LOCAL\"]}\n");
    write(root / "member/optional.cpp", "int local_value(){return 41;}\n");
    write(root / "main.cpp", "#ifdef HAS_LOCAL\nint local_value();int main(){return local_value();}\n"
        "#else\nint main(){return 0;}\n#endif\n");
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release"; request.jobs = 1;
    unsigned step = 0;
    for (const bool enabled : {false, true, false, true})
    {
      write(root / "vix.toml", std::string{"format=2\n[project]\nname=\"conditional-local\"\nfeatures="} +
          (enabled ? "[\"local\"]\n" : "[]\n") + "[[features]]\nname=\"local\"\n"
          "[[workspace.members]]\nname=\"member\"\npath=\"member\"\n"
          "[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\n"
          "[[targets.local-uses]]\nmember=\"member\"\ntarget=\"optional\"\nvisibility=\"private\"\nrequires-features=[\"local\"]\n");
      const auto built = Engine{}.build(request); check(built); run(built, "app", enabled ? 41 : 0);
      require(built.plan.artifacts.size() == (enabled ? 2U : 1U), "disabled local dependency entered the build closure");
      if (step >= 2)
        require(std::none_of(built.plan.tasks.begin(), built.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }),
            "conditional local edge did not restore its historical object");
      const auto warm = Engine{}.build(request); check(warm); require(warm.plan.tasks.empty(), "unchanged conditional local graph started work");
      ++step;
    }
  }
  void member_overrides(const fs::path &root)
  {
    const auto member = root / "member";
    write(member / "vix.toml", R"(format=2
[project]
name="member-options"
features=["slow"]
[[features]]
name="slow"
[[features]]
name="fast"
conflicts=["slow"]
[[targets]]
name="slow-config"
kind="interface"
requires-features=["slow"]
definitions={interface=["VALUE=42"]}
[[targets]]
name="fast-config"
kind="interface"
requires-features=["fast"]
definitions={interface=["VALUE=41"]}
[[targets]]
name="config"
kind="interface"
[[targets.feature-uses]]
target="slow-config"
visibility="interface"
requires-features=["slow"]
[[targets.feature-uses]]
target="fast-config"
visibility="interface"
requires-features=["fast"]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["config"]}
)");
    write(member / "main.cpp", "#include <cstdio>\n#ifndef VALUE\n#define VALUE 0\n#endif\nint main(){std::printf(\"%d\\n\",VALUE);}\n");
    const auto identity = sha256_file(member / "vix.toml"); require(identity.has_value(), "cannot identify member manifest");
    const auto selection = [&](std::string_view field) {
      write(root / "vix.toml", "format=2\n[project]\nname=\"workspace-options\"\nfeatures=[\"root-only\"]\n"
          "[[features]]\nname=\"root-only\"\n[[workspace.members]]\nname=\"member\"\npath=\"member\"\n" + std::string{field});
    };
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release"; request.jobs = 1;
    unsigned step = 0;
    for (const auto &[field, expected] : {std::pair{"", "42\n"}, std::pair{"features=[\"fast\"]\n", "41\n"},
        std::pair{"features=[]\n", "0\n"}, std::pair{"features=[\"fast\"]\n", "41\n"}})
    {
      selection(field);
      const auto built = Engine{}.build(request); check(built);
      const auto artifact = std::find_if(built.plan.artifacts.begin(), built.plan.artifacts.end(), [](const auto &item) { return item.target == "member::app"; });
      require(artifact != built.plan.artifacts.end(), "member executable missing");
      process::Command command; command.argv = {artifact->path.string()};
      const auto observed = process::execute(command);
      require(observed.success() && observed.output == expected, "workspace did not replace the member's default feature selection");
      if (step == 3)
        require(std::none_of(built.plan.tasks.begin(), built.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }),
            "member feature transition did not restore its cached object");
      const auto warm = Engine{}.build(request); check(warm); require(warm.plan.tasks.empty(), "unchanged member selection started work");
      require(sha256_file(member / "vix.toml") == identity, "workspace modified member source configuration");
      ++step;
    }
    selection("features=[\"missing\"]\n");
    const auto unknown = n::load_native_workspace(root);
    require(!unknown.valid() && unknown.issues.front().fieldPath == "workspace.members.member.features" &&
        unknown.issues.front().location && unknown.issues.front().location->source == (root / "vix.toml").generic_string() &&
        unknown.issues.front().message.find("unknown native feature") != std::string::npos,
        "member override error was attributed to the wrong source or field");
    selection("features=[\"fast\",\"slow\"]\n");
    const auto conflict = n::load_native_workspace(root);
    require(!conflict.valid() && conflict.issues.front().message.find("conflict") != std::string::npos, "conflicting member selection accepted");
    request.projectRoot = member;
    const auto standalone = Engine{}.build(request); check(standalone);
    process::Command command; command.argv = {standalone.plan.artifacts.front().path.string()};
    const auto independentlyRun = process::execute(command);
    require(independentlyRun.success() && independentlyRun.output == "42\n", "workspace override leaked into an independent member invocation");
    require(sha256_file(member / "vix.toml") == identity, "standalone member source changed");
    write(member / "vix.toml", "format=1\n[project]\nname=\"legacy\"\n[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\n");
    selection("features=[]\n");
    const auto unsupported = n::load_native_workspace(root);
    require(!unsupported.valid() && unsupported.issues.front().fieldPath == "workspace.members.member.features" &&
        unsupported.issues.front().message.find("format 2") != std::string::npos, "member format requirement was silently ignored");
    selection(""); request.projectRoot = root;
    const auto legacy = Engine{}.build(request); check(legacy);
    command.argv = {legacy.plan.artifacts.front().path.string()};
    const auto legacyRun = process::execute(command);
    require(legacyRun.success() && legacyRun.output == "0\n", "legacy member inherited a stale feature selection");
  }
  void conditional_members(const fs::path &root)
  {
    const auto manifest = [](bool enabled) {
      return std::string{"format=2\n[project]\nname=\"optional-workspace\"\nfeatures="} +
          (enabled ? "[\"extra\"]\n" : "[]\n") + "[[features]]\nname=\"extra\"\n"
          "[[workspace.members]]\nname=\"optional\"\npath=\"optional\"\nrequires-features=[\"extra\"]\n"
          "[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.c\"]\n"
          "[[targets.local-uses]]\nmember=\"optional\"\ntarget=\"api\"\nvisibility=\"private\"\nrequires-features=[\"extra\"]\n";
    };
    write(root / "main.c", "#ifndef VALUE\n#define VALUE 0\n#endif\nint main(void){return VALUE;}\n");
    write(root / "vix.toml", manifest(false));
    const auto parsed = n::parse_native_manifest_text(manifest(false));
    require(parsed.valid(), "conditional workspace member failed parsing");
    const auto configured = n::configure_native_features(*parsed.value);
    require(configured.valid() && configured.project->members.empty() && parsed.value->members.size() == 1,
        "member feature projection changed original declarations or retained a disabled member");
    NativeBuildRequest request; request.projectRoot = root; request.compiler = "/missing-unused-cxx";
    request.cCompiler = VIX_ENGINE_TEST_C_COMPILER; request.profile = "release"; request.jobs = 1;
    const auto absent = Engine{}.build(request); check(absent); run(absent, "app", 0);
    require(absent.plan.configurationInputs.size() == 1, "disabled member entered configuration observations");
    write(root / "vix.toml", manifest(true));
    const auto missing = Engine{}.build(request);
    require(!missing.success() && missing.execution.taskResults.empty() &&
        missing.diagnostic.find("member directory is unavailable") != std::string::npos, "enabled missing member was not rejected before execution");
    write(root / "optional/vix.toml", "invalid = [\n");
    write(root / "vix.toml", manifest(false));
    const auto malformedOff = Engine{}.build(request); check(malformedOff); run(malformedOff, "app", 0);
    write(root / "vix.toml", manifest(true));
    const auto malformedOn = n::load_native_workspace(root);
    require(!malformedOn.valid() && malformedOn.issues.front().code == n::ParseErrorCode::toml_syntax_error &&
        malformedOn.issues.front().location && malformedOn.issues.front().location->source == (root / "optional/vix.toml").generic_string(),
        "active member syntax failure lost its actual source");
    write(root / "optional/vix.toml", "format=2\n[project]\nname=\"optional\"\n[[targets]]\nname=\"api\"\nkind=\"interface\"\ndefinitions={interface=[\"VALUE=41\"]}\n");
    unsigned step = 0;
    for (const bool enabled : {false, true, false, true})
    {
      write(root / "vix.toml", manifest(enabled));
      const auto workspace = n::load_native_workspace(root);
      require(workspace.valid() && workspace.value->projects.size() == (enabled ? 2U : 1U) &&
          workspace.value->configurationInputs.size() == workspace.value->projects.size(), "inactive member entered the resolved workspace");
      const auto built = Engine{}.build(request); check(built); run(built, "app", enabled ? 41 : 0);
      if (step >= 2)
        require(std::none_of(built.plan.tasks.begin(), built.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }),
            "member selection did not restore its historical object");
      const auto warm = Engine{}.build(request); check(warm); require(warm.plan.tasks.empty(), "unchanged member selection started work");
      ++step;
    }
    write(root / "vix.toml", manifest(false));
    const auto beforeInactiveEdit = Engine{}.build(request); check(beforeInactiveEdit); run(beforeInactiveEdit, "app", 0);
    write(root / "optional/vix.toml", "invalid = [\n");
    const auto inactiveEdit = Engine{}.build(request); check(inactiveEdit);
    require(inactiveEdit.plan.tasks.empty(), "editing a disabled member invalidated active outputs");
    const auto declarations = n::read_native_project_documents(root);
    require(!declarations.valid() && declarations.value && declarations.value->front().project.members.size() == 1 &&
        !declarations.value->front().project.members.front().requiresFeatures.empty(), "watcher declarations lost an inactive member");
    auto activeEdge = manifest(false);
    const std::string condition = "requires-features=[\"extra\"]\n";
    activeEdge.erase(activeEdge.rfind(condition), condition.size());
    write(root / "vix.toml", activeEdge);
    const auto dangling = Engine{}.build(request);
    require(!dangling.success() && dangling.execution.taskResults.empty() &&
        dangling.diagnostic.find("unknown workspace target: optional::api") != std::string::npos,
        "active edge to disabled member was silently omitted");
    auto unknown = manifest(false);
    unknown.replace(unknown.find(condition), condition.size(), "requires-features=[\"unknown\"]\n");
    write(root / "vix.toml", unknown);
    const auto invalid = n::load_native_workspace(root);
    require(!invalid.valid() && invalid.issues.front().fieldPath == "workspace.members.optional.requires-features" &&
        invalid.issues.front().message.find("unknown native feature") != std::string::npos, "unknown disabled-member condition was ignored");
    auto outside = manifest(false);
    outside.replace(outside.find("path=\"optional\""), std::string{"path=\"optional\""}.size(), "path=\"../outside\"");
    write(root / "vix.toml", outside);
    const auto invalidPath = n::load_native_workspace(root);
    require(!invalidPath.valid() && invalidPath.issues.front().message.find("remain within") != std::string::npos,
        "inactive member bypassed lexical containment");
#ifndef _WIN32
    fs::create_directory(root / "../outside");
    fs::create_directory_symlink(root / "../outside", root / "escape");
    outside = manifest(false);
    outside.replace(outside.find("path=\"optional\""), std::string{"path=\"optional\""}.size(), "path=\"escape\"");
    write(root / "vix.toml", outside);
    const auto escaped = n::load_native_workspace(root);
    require(!escaped.valid() && escaped.issues.front().message.find("outside the workspace root") != std::string::npos,
        "inactive member bypassed physical containment");
#endif
  }
  void live(const fs::path &root)
  {
    write(root / "main.cpp", "#ifdef HAS_EXTRA\nint optional_value();int main(){return optional_value();}\n#else\nint main(){return 0;}\n#endif\n");
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release"; request.jobs = 1;
    write(root / "vix.toml", manifest(false));
    const auto coldOff = Engine{}.build(request); check(coldOff); run(coldOff, "app", 0);
    require(coldOff.project.targets.size() == 1 && coldOff.plan.configuredHeaders.empty(), "disabled inputs entered preparation");
    write(root / "optional.cpp", "int optional_value(){return 41;}\n");
    // Adding a new source changes the observed include-search namespace.
    // Establish the off state for that same namespace before comparing hits.
    const auto seededOff = Engine{}.build(request); check(seededOff); run(seededOff, "app", 0);
    unsigned step = 0;
    for (const bool enabled : {true, false, true})
    {
      write(root / "vix.toml", manifest(enabled));
      const auto built = Engine{}.build(request); check(built); run(built, "app", enabled ? 41 : 0);
      require(built.plan.configuredHeaders.empty(), "disabled generator ran");
      if (step > 0)
        require(std::none_of(built.plan.tasks.begin(), built.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }), "feature transition did not restore its cached object");
      const auto warm = Engine{}.build(request); check(warm); require(warm.plan.tasks.empty(), "unchanged features started compilation, archiving or linking");
      ++step;
    }
    write(root / "vix.toml", manifest(false));
    request.target = "optional";
    const auto unavailable = Engine{}.build(request);
    require(!unavailable.success() && unavailable.diagnostic.find("missing") != std::string::npos, "explicit disabled target became available");
    request.target.reset();
    const auto member = root / "member"; fs::create_directory(member);
    for (const auto *name : {"vix.toml", "main.cpp", "optional.cpp"}) fs::rename(root / name, member / name);
    write(root / "vix.toml", "format=2\n[project]\nname=\"feature-workspace\"\nfeatures=[\"extra\"]\n"
        "[[features]]\nname=\"extra\"\n[[workspace.members]]\nname=\"member\"\npath=\"member\"\n");
    const auto workspace = Engine{}.build(request); check(workspace); run(workspace, "member::app", 0);
    require(workspace.plan.artifacts.size() == 1, "root feature selection leaked into its member");
  }
  void excluded_uses(const fs::path &root)
  {
    const std::string body = R"([[features]]
name="backend"
[[targets]]
name="optional"
kind="static"
requires-features=["backend"]
sources=["optional.cpp"]
definitions={public=["HAS_BACKEND=1"]}
[[targets]]
name="fallback"
kind="interface"
definitions={interface=["HAS_BACKEND=0"]}
[[targets]]
name="facade"
kind="interface"
[[targets.feature-uses]]
target="optional"
visibility="interface"
requires-features=["backend"]
[[targets.feature-uses]]
target="fallback"
visibility="interface"
excludes-features=["backend"]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["facade"]}
)";
    write(root / "main.cpp", "#ifndef HAS_BACKEND\n#error missing explicit backend policy\n#endif\n"
        "#if HAS_BACKEND\nint provided();int main(){return provided();}\n#else\nint main(){return 0;}\n#endif\n");
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER;
    request.profile = "release"; request.target = "app"; request.jobs = 1;
    Engine engine;
    const auto select = [&](bool enabled) {
      write(root / "vix.toml", "format=2\n[project]\nname='negative-features'\nfeatures=" +
          std::string{enabled ? "['backend']\n" : "[]\n"} + body);
    };
    select(false);
    const auto unavailable = engine.build(request); check(unavailable); run(unavailable, "app", 0);
    require(unavailable.plan.artifacts.size() == 1, "disabled backend entered the native graph");
    write(root / "optional.cpp", "int provided(){return 41;}\n");
    check(engine.build(request));
    for (const bool enabled : {true, false, true})
    {
      select(enabled);
      const auto built = engine.build(request); check(built); run(built, "app", enabled ? 41 : 0);
      require(built.plan.artifacts.size() == (enabled ? 2u : 1u), "excluded backend artifact leaked or disappeared");
      const auto warm = engine.build(request); check(warm);
      require(warm.plan.tasks.empty(), "negative feature predicate repeated unchanged work");
    }
    select(false); fs::remove(root / "optional.cpp");
    const auto disabled = engine.build(request); check(disabled); run(disabled, "app", 0);
  }
#endif
}
int main()
{
  model();
#ifdef VIX_ENGINE_TEST_COMPILER
  Root root; live(root.path); conditional_local_edges(root.path / "conditional-local"); member_overrides(root.path / "member-options");
  conditional_members(root.path / "conditional-members");
  excluded_uses(root.path / "excluded-uses");
#endif
}
