#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>

namespace fs = std::filesystem;
namespace n = vix::engine::native;
using namespace vix::engine;
namespace
{
  void require(bool value, const char *message)
  { if (!value) throw std::runtime_error(message); }
  void write(const fs::path &path, std::string_view text)
  {
    std::ofstream output(path, std::ios::binary); output << text;
    require(output.good(), "cannot write SDK selection fixture");
  }
  std::set<std::string> components(const n::NativeSdkSelection &selection)
  {
    require(selection.valid(), "SDK component selection failed");
    return {selection.components.begin(), selection.components.end()};
  }
  void declarations()
  {
    const auto parsed = n::parse_native_manifest_text(R"(format=2
[project]
name="sdk-scope"
[[targets]]
name="app"
kind="static"
sources=["main.cpp"]
sdk={private=["Own"],public=["OwnPublic"]}
uses={private=["library"],interface=["unbuilt"]}
[[targets]]
name="library"
kind="static"
default-build=false
sources=["library.cpp"]
sdk={private=["LibraryPrivate"],public=["API"]}
uses={public=["headers"],private=["hidden"]}
[[targets]]
name="headers"
kind="interface"
sdk={public=["Headers","API"]}
[[targets]]
name="hidden"
kind="interface"
sdk={public=["Hidden"]}
[[targets]]
name="unbuilt"
kind="interface"
sdk={public=["Unbuilt"]}
)");
    require(parsed.valid(), "SDK scope declarations did not parse");
    const auto &targets = parsed.value->targets;
    const std::set<std::string> compile{"Own", "OwnPublic", "API", "Headers"};
    const auto selected = n::native_sdk_components(targets, "app", {}, false);
    require(components(selected) == compile && selected.components.size() == compile.size(),
        "intermediate SDK selection lost visibility or retained duplicate components");
    require(components(n::native_sdk_components(targets, {}, {}, false)) == compile,
        "default intermediate roots differ from explicit target selection");
    require(components(n::native_sdk_components(targets, {}, {"app"}, false)) == compile,
        "provider intermediate roots differ from explicit target selection");
    require(components(n::native_sdk_components(targets, "library", {}, false)) ==
        std::set<std::string>{"LibraryPrivate", "API", "Headers", "Hidden"},
        "selecting the library omitted its own private SDK or exposed interface-only requirements");
    const std::set<std::string> linked{"Own", "OwnPublic", "LibraryPrivate",
        "API", "Headers", "Hidden", "Unbuilt"};
    require(components(n::native_sdk_components(targets, "app")) == linked,
        "final artifact selection discarded an SDK dependency");
    require(n::native_sdk_components(targets, "headers", {}, false).components.empty(),
        "an interface target invented an intermediate compilation requirement");
    auto missing = targets;
    missing.front().uses.front().target = "absent";
    const auto invalid = n::native_sdk_components(missing, "app", {}, false);
    require(!invalid.valid() && invalid.issues.front().find("missing") != std::string::npos,
        "SDK selection did not diagnose a missing dependency");
    auto cyclic = targets;
    cyclic[1].uses.push_back({n::UsageVisibility::public_, "app"});
    const auto cycle = n::native_sdk_components(cyclic, "app", {}, false);
    require(!cycle.valid() && cycle.issues.front().find("cyclic") != std::string::npos,
        "SDK selection did not diagnose a dependency cycle");
  }
  void build()
  {
    n::detail::CompilerToolQueryDirectory root, sdk;
    require(!root.path.empty() && !sdk.path.empty(), "cannot claim isolated SDK selection directories");
    const auto parsed = n::parse_native_manifest_text(R"(format=2
[project]
name="sdk-intermediate"
[[targets]]
name="library"
kind="static"
sources=["library.cpp"]
includes={public=["include"]}
sdk={private=["Unavailable"]}
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["library"]}
)");
    require(parsed.valid(), "SDK intermediate fixture did not parse");
    fs::create_directory(root.path / "include");
    write(root.path / "include/value.hpp", "inline constexpr int value=41;\n");
    write(root.path / "library.cpp", "#error unselected dependency must not compile\n");
    write(root.path / "main.cpp", "#include <value.hpp>\nint main(){return value==41?0:1;}\n");
    NativeBuildRequest request;
    request.projectRoot = root.path; request.sourceProject = *parsed.value;
    request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release";
    request.target = "app"; request.jobs = 1;
    request.controls.emit = std::vector{n::NativeArtifactKind::object};
    Engine engine;
    const auto object = engine.build(request);
    require(object.success(), object.diagnostic.c_str());
    require(object.plan.emittedArtifacts.size() == 1 &&
        object.plan.emittedArtifacts.front().category == n::NativeArtifactKind::object &&
        fs::is_regular_file(object.plan.emittedArtifacts.front().path),
        "selected application object was not produced");
    require(object.plan.tasks.size() == 1 && object.plan.tasks.front().kind == BuildTaskKind::Compile,
        "intermediate emission built a dependency or final artifact");
    const auto warm = engine.build(request);
    require(warm.success() && warm.plan.tasks.empty(), "unchanged SDK-free object emission rebuilt");
    auto finalRequest = request; finalRequest.controls.emit.reset();
    const auto final = engine.build(finalRequest);
    require(!final.success() && final.diagnostic.find("SDK component requirements") != std::string::npos,
        "final build bypassed a private SDK dependency or failed for an unrelated reason");
    request.sourceProject->targets.front().sdkRequirements.push_back({n::UsageVisibility::public_, "API"});
    const auto missing = engine.build(request);
    require(!missing.success() && missing.diagnostic.find("SDK component requirements") != std::string::npos,
        "intermediate emission bypassed a public SDK compile requirement");
    n::NativeSdkUsage usage; usage.prefix = sdk.path; usage.fingerprint = "isolated-sdk-selection";
    n::NativeSdkComponent api; api.name = "API"; api.kind = "interface";
    api.definitions = {"SDK_SELECTION_API=1"}; usage.components.emplace(api.name, api);
    request.usage = usage;
    write(root.path / "main.cpp", "#include <value.hpp>\n#ifndef SDK_SELECTION_API\n#error SDK compile requirement missing\n#endif\nint main(){return value==41?0:1;}\n");
    const auto provided = engine.build(request);
    require(provided.success(), provided.diagnostic.c_str());
    require(provided.plan.emittedArtifacts.size() == 1 && provided.plan.tasks.size() == 1 &&
        provided.plan.tasks.front().kind == BuildTaskKind::Compile,
        "provided public SDK did not produce only the requested object");
    const auto providedWarm = engine.build(request);
    require(providedWarm.success() && providedWarm.plan.tasks.empty(), "provided SDK object emission rebuilt unchanged inputs");
    request.sourceProject->targets.back().sdkRequirements.push_back({n::UsageVisibility::private_, "Own"});
    const auto ownMissing = engine.build(request);
    require(!ownMissing.success() && ownMissing.diagnostic.find("component Own") != std::string::npos,
        "intermediate emission bypassed its own missing private SDK");
  }
}
int main() try
{
  declarations(); build();
  std::cout << "Native SDK operation selection: PASS\n";
  return 0;
}
catch (const std::exception &error)
{ std::cerr << error.what() << '\n'; return 1; }
