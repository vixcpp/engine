#include <vix/engine/NativeFeatures.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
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
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release";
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
  void live(const fs::path &root)
  {
    write(root / "main.cpp", "#ifdef HAS_EXTRA\nint optional_value();int main(){return optional_value();}\n#else\nint main(){return 0;}\n#endif\n");
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release";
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
#endif
}
int main()
{
  model();
#ifdef VIX_ENGINE_TEST_COMPILER
  Root root; live(root.path); conditional_local_edges(root.path / "conditional-local");
#endif
}
