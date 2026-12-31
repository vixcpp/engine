#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativePreparedLibrary.hpp>
#include <vix/engine/NativeSdkProject.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeRuntime.hpp>
#include <vix/engine/Process.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"

#include <algorithm>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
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
    std::ofstream output(path, std::ios::binary | std::ios::trunc); output << text;
    require(output.good(), "cannot write native SDK fixture");
  }
  std::string path_text(const fs::path &path)
  { const auto text = path.generic_u8string(); return {reinterpret_cast<const char *>(text.data()), text.size()}; }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.output;
    }
    require(result.success(), "native SDK build failed");
  }
  std::size_t count(const NativeBuildResult &result, BuildTaskKind kind)
  { return static_cast<std::size_t>(std::count_if(result.plan.tasks.begin(), result.plan.tasks.end(),
      [&](const auto &task) { return task.kind == kind; })); }
  void run(const NativeBuildResult &result, std::string_view expected)
  {
    const auto found = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(),
        [](const auto &artifact) { return artifact.target == "app"; });
    require(found != result.plan.artifacts.end(), "native SDK consumer artifact is missing");
    process::Command command; command.argv = {path_text(found->path)};
    const auto output = process::execute(command);
    require(output.success() && output.output == expected, "native SDK produced incorrect consumer behavior");
  }
  void contracts(const fs::path &sdk)
  {
    require(!n::load_native_sdk_project({}, {{"Fixture", "api"}}).valid(), "empty SDK prefix selected the working directory");
    for (const auto &digests : {std::map<std::string, std::string>{{"../escape", std::string(64, 'a')}},
        std::map<std::string, std::string>{{"lib/CON.lib", std::string(64, 'a')}},
        std::map<std::string, std::string>{{"lib/valid.a", "invalid"}}})
    {
      const auto invalid = n::load_native_sdk_project(sdk, {{"Fixture", "api"}}, digests, nullptr);
      require(!invalid.valid() && invalid.issues.front().find("SHA-256") != std::string::npos,
          "SDK artifact evidence admitted an invalid path or digest");
    }
    const auto expect = [&](std::string_view document, std::string_view message) {
      write(sdk / "vix.toml", document);
      const auto loaded = n::load_native_sdk_project(sdk, {{"Fixture", "api"}});
      require(!loaded.valid() && !loaded.issues.empty() && loaded.issues.front().find(message) != std::string::npos,
          "invalid SDK project did not report its expected cause");
    };
    expect("format=1\n[project]\nname='legacy'\n[[targets]]\nname='api'\nkind='interface'\n", "format 2");
    expect("format=2\n[project]\nname='compiled'\n[[targets]]\nname='api'\nkind='static'\nsources=['untrusted.cpp']\n", "library import");
    expect("format=2\n[project]\nname='recursive'\n[[targets]]\nname='api'\nkind='interface'\nsdk={public=['Other']}\n", "independent interface");
    expect("format=2\n[project]\nname='cyclic'\n[[targets]]\nname='api'\nkind='interface'\nuses={interface=['cycle']}\n[[targets]]\nname='cycle'\nkind='interface'\nuses={interface=['api']}\n", "cycle");
    expect("format=2\n[project]\nname='escape'\n[[targets]]\nname='api'\nkind='interface'\nincludes={interface=['../outside']}\n", "inside project root");
    write(sdk / "vix.toml", "format=2\n[project]\nname='missing'\n[[targets]]\nname='different'\nkind='interface'\n");
    const auto missing = n::load_native_sdk_project(sdk, {{"Fixture", "api"}});
    require(!missing.valid() && missing.issues.front().find("unknown local target") != std::string::npos,
        "SDK export did not validate its actual native target");
    require(!n::load_native_sdk_project(sdk, {{"Injected--option", "different"}}).valid(),
        "SDK component mapping admitted command-like identifiers");
  }
}
int main() try
{
  n::detail::CompilerToolQueryDirectory fixture;
  require(!fixture.path.empty(), "cannot claim isolated SDK project fixture");
  const auto producer = fixture.path / "producer";
  const auto consumer = fixture.path / "consumer";
  const auto sdk = fixture.path / fs::path{u8"native SDK \u00e9"};
  fs::create_directories(producer); fs::create_directories(consumer);
  fs::create_directories(sdk / "include"); fs::create_directories(sdk / "lib");
  contracts(sdk);
  write(producer / "a1.cpp", "int b();int a1(){return b();}\n");
  write(producer / "a2.cpp", "int a2(){return 41;}\n");
  write(producer / "b.cpp", "int a2();int b(){return a2();}\n");
  write(producer / "payload.cpp", "int a1();int payload(){return a1();}\n");
  const auto project = n::parse_native_manifest_text(R"(format=2
[project]
name="sdk-producer"
[[targets]]
name="A"
kind="static"
sources=["a1.cpp","a2.cpp"]
[[targets]]
name="B"
kind="static"
sources=["b.cpp"]
[[targets]]
name="payload"
kind="static"
sources=["payload.cpp"]
uses=[{target="A",visibility="public"},{target="B",visibility="private"},{target="A",visibility="public"}]
)");
  require(project.valid(), "SDK producer declarations did not parse");
  NativeBuildRequest build;
  build.projectRoot = producer; build.sourceProject = *project.value;
  build.compiler = VIX_ENGINE_TEST_COMPILER; build.profile = "release"; build.jobs = 1; build.target = "payload";
  Engine engine;
  const auto libraries = engine.build(build); check(libraries);
  std::map<std::string, std::string> files;
  for (const auto &artifact : libraries.plan.artifacts)
  {
    files.emplace(artifact.target, path_text(artifact.path.filename()));
    fs::copy_file(artifact.path, sdk / "lib" / artifact.path.filename());
  }
  require(files.size() == 3, "SDK producer did not publish its three archives");
  write(sdk / "include/value.hpp", "int payload();\n");
  const std::string document = "format=2\n[project]\nname='published-sdk'\ncxx-standard='c++20'\n"
      "[[targets]]\nname='api'\nkind='interface'\ncxx-standard='c++23'\nuses={interface=['payload']}\n"
      "[[targets]]\nname='internal'\nkind='interface'\ndefinitions={interface=['SDK_PRIVATE=1']}\n"
      "[[targets]]\nname='payload'\nkind='static'\nartifact='lib/" + files.at("payload") + "'\n"
      "includes={public=['include']}\ndefinitions={public=['SDK_VISIBLE=1']}\n"
      "uses=[{target='A',visibility='public'},{target='B',visibility='private'},{target='A',visibility='public'},{target='internal',visibility='private'}]\n"
      "[[targets]]\nname='A'\nkind='static'\nartifact='lib/" + files.at("A") + "'\n"
      "[[targets]]\nname='B'\nkind='static'\nartifact='lib/" + files.at("B") + "'\n";
  write(sdk / "vix.toml", document);
  const auto loaded = n::load_native_sdk_project(sdk, {{"Fixture", "api"}});
  if (!loaded.valid()) for (const auto &issue : loaded.issues) std::cerr << issue << '\n';
  require(loaded.valid() && loaded.value->has_binary_libraries(), "published native SDK could not be loaded");
  auto concurrent = std::async(std::launch::async, [&] { return n::load_native_sdk_project(sdk, {{"Fixture", "api"}}); });
  const auto repeated = n::load_native_sdk_project(sdk, {{"Fixture", "api"}});
  const auto parallel = concurrent.get();
  require(repeated.valid() && parallel.valid() && repeated.value->identity() == loaded.value->identity() &&
      parallel.value->identity() == loaded.value->identity(), "independent SDK observations were inconsistent");
  write(consumer / "main.cpp", "#include <cstdio>\n#include <value.hpp>\n#ifndef SDK_VISIBLE\n#error public SDK definition missing\n#endif\n#ifdef SDK_PRIVATE\n#error private SDK requirement leaked\n#endif\nint main(){std::printf(\"%d\\n\",payload());}\n");
  const auto app = n::parse_native_manifest_text("format=2\n[project]\nname='sdk-consumer'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\nsdk={private=['Fixture']}\n");
  require(app.valid(), "SDK consumer did not parse");
  n::NativeSdkUsage usage;
  usage.prefix = sdk; usage.fingerprint = loaded.value->identity(); usage.nativeProject = loaded.value;
  usage.libstdcxxAbi = libraries.context.toolchain.libstdcxxAbi;
  usage.cxxStandardLibrary = libraries.context.toolchain.cxxStandardLibrary;
  usage.compilerTarget = libraries.context.toolchain.compilerTarget;
  usage.targetPlatform = n::native_source_platform_from_compiler_target(usage.compilerTarget);
  NativeBuildRequest request = build; request.projectRoot = consumer; request.sourceProject = *app.value;
  request.target = "app"; request.usage = usage;
  const auto initial = engine.build(request); check(initial); run(initial, "41\n");
  require(initial.plan.artifacts.size() == 4, "SDK import closure did not retain its real machine artifacts");
  require(count(initial, BuildTaskKind::Compile) == 1 && count(initial, BuildTaskKind::Link) == 1,
      "SDK consumption rebuilt imported libraries or omitted the consumer");
  require(std::any_of(initial.plan.tasks.front().command.begin(), initial.plan.tasks.front().command.end(),
      [](const auto &arg) { return arg == "-std=c++23" || arg == "/std:c++latest"; }),
      "native SDK interface minimum language standard was lost");
  request.usage->nativeProject = repeated.value;
  const auto warm = engine.build(request); check(warm);
  require(warm.plan.tasks.empty(), "unchanged native SDK consumption repeated build work");
  auto undeclared = request; undeclared.usage->compilerTarget.clear();
  const auto missingFacts = engine.build(undeclared);
  require(!missingFacts.success() && missingFacts.diagnostic.find("explicit target") != std::string::npos,
      "a compiled native SDK without target facts was admitted");
  const auto archive = sdk / "lib" / fs::path{files.at("A")};
  const auto timestamp = fs::last_write_time(archive);
  std::ifstream original(archive, std::ios::binary);
  const std::string originalBytes{std::istreambuf_iterator<char>{original}, {}};
  original.close();
  write(producer / "a2.cpp", "int a2(){return 42;}\n");
  const auto updated = engine.build(build); check(updated);
  const auto updatedArchive = std::find_if(updated.plan.artifacts.begin(), updated.plan.artifacts.end(),
      [](const auto &artifact) { return artifact.target == "A"; });
  require(updatedArchive != updated.plan.artifacts.end(), "changed SDK fixture archive is missing");
  fs::copy_file(updatedArchive->path, archive, fs::copy_options::overwrite_existing);
  fs::last_write_time(archive, timestamp);
  const auto changed = engine.build(request); check(changed); run(changed, "42\n");
  require(count(changed, BuildTaskKind::Compile) == 0 && count(changed, BuildTaskKind::Link) == 1,
      "changed SDK archive failed to relink or caused unnecessary consumer compilation");
  write(archive, originalBytes); fs::last_write_time(archive, timestamp);
  const auto restored = engine.build(request); check(restored); run(restored, "41\n");
  require(count(restored, BuildTaskKind::Compile) == 0 && count(restored, BuildTaskKind::Link) == 1,
      "restoring previous SDK bytes failed to relink or repeated consumer compilation");
  write(archive, "invalid archive bytes"); fs::last_write_time(archive, timestamp);
  const auto corrupted = engine.build(request);
  require(!corrupted.success() && corrupted.diagnostic.find("archive") != std::string::npos,
      "invalid SDK archive was reused or failed for an unrelated reason");
  write(archive, originalBytes); fs::last_write_time(archive, timestamp);
  const auto archiveRecovered = engine.build(request); check(archiveRecovered);
  require(archiveRecovered.plan.tasks.empty(), "recovering a valid SDK archive repeated unchanged work");
  auto intermediate = request; intermediate.controls.emit = std::vector{n::NativeArtifactKind::object};
  const auto objects = engine.build(intermediate); check(objects);
  require(count(objects, BuildTaskKind::Link) == 0 && objects.plan.emittedArtifacts.size() == 1,
      "native SDK intermediate emission performed linkage");
  auto mixed = request; n::NativeSdkComponent legacy; legacy.name = "Legacy"; legacy.kind = "interface";
  mixed.usage->components.emplace("Legacy", legacy);
  const auto invalid = engine.build(mixed);
  require(!invalid.success() && invalid.diagnostic.find("cannot be mixed") != std::string::npos,
      "SDK native graph silently mixed with legacy flattened requirements");
  auto contradictory = request; contradictory.controls.compilerArguments = {"-D_GLIBCXX_USE_CXX11_ABI=" +
      std::string{usage.libstdcxxAbi == "1" ? "0" : "1"}};
  if (usage.cxxStandardLibrary == "libstdc++")
  {
    const auto abi = engine.build(contradictory);
    require(!abi.success() && abi.diagnostic.find("ABI") != std::string::npos,
        "SDK native graph bypassed the observed libstdc++ ABI policy");
  }
  write(sdk / "vix.toml", document + "\n# changed after the provider observation\n");
  const auto stale = engine.build(request);
  require(!stale.success() && stale.execution.taskResults.empty(), "a stale SDK observation certified a build");
  write(sdk / "vix.toml", document);
  const auto recovered = engine.build(request); check(recovered); run(recovered, "41\n");
  require(recovered.plan.tasks.empty(), "restoring valid SDK metadata lost unchanged artifacts");
  const auto wrapperRoot = fixture.path / "prepared wrapper";
  const auto dependentRoot = fixture.path / "prepared consumer";
  fs::create_directory(wrapperRoot); fs::create_directory(dependentRoot);
  write(wrapperRoot / "vix.toml", "format=2\n[project]\nname='wrapper'\n[[targets]]\nname='wrapper'\nkind='static'\nsources=['wrapper.cpp']\nsdk={private=['Fixture']}\n");
  write(wrapperRoot / "wrapper.cpp", "#include <value.hpp>\nint wrapper(){return payload();}\n");
  write(dependentRoot / "vix.toml", "format=2\n[project]\nname='prepared-consumer'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\n");
  write(dependentRoot / "main.cpp", "#include <cstdio>\nint wrapper();int main(){std::printf(\"%d\\n\",wrapper());}\n");
  auto producerRequest = request; producerRequest.sourceProject.reset(); producerRequest.projectRoot = wrapperRoot;
  producerRequest.target = "wrapper";
  const auto prepared = engine.build_native_library(producerRequest); check(prepared);
  require(static_cast<bool>(prepared.library), "SDK library did not return its successful owned publication");
  const auto wrapperDocument = n::read_native_project(wrapperRoot);
  const auto dependentDocument = n::read_native_project(dependentRoot);
  require(wrapperDocument.valid() && dependentDocument.valid(), "prepared SDK fixture did not parse");
  n::ResolvedNativeTarget wrapper;
  wrapper.packageNodeId = "verified-sdk-fixture"; wrapper.localName = "wrapper"; wrapper.buildName = "prepared-wrapper";
  wrapper.sourceRoot = wrapperRoot; wrapper.projectFormat = 2;
  wrapper.target = wrapperDocument.value->project.targets.front(); wrapper.preparedLibrary = prepared.library;
  n::ResolvedNativeTarget dependent;
  dependent.localName = dependent.buildName = "app"; dependent.sourceRoot = dependentRoot; dependent.projectFormat = 2;
  dependent.target = dependentDocument.value->project.targets.front();
  dependent.resolvedUses = {{n::UsageVisibility::private_, wrapper.buildName}};
  auto dependentRequest = request; dependentRequest.sourceProject.reset(); dependentRequest.projectRoot = dependentRoot;
  dependentRequest.resolvedTargets = {dependent, wrapper};
  dependentRequest.resolvedManifestIdentity = dependentDocument.value->manifestIdentity;
  const auto reused = engine.build(dependentRequest); check(reused); run(reused, "41\n");
  require(count(reused, BuildTaskKind::Compile) == 1 && count(reused, BuildTaskKind::Link) == 1 &&
      reused.plan.tasks.size() == 2, "a compatible prepared SDK library was rebuilt in its consumer");
  const auto dependentWarm = engine.build(dependentRequest); check(dependentWarm);
  require(dependentWarm.plan.tasks.empty(), "a compatible prepared SDK context was not reusable");
  const auto additionalExport = n::load_native_sdk_project(sdk, {{"Fixture", "api"}, {"Additional", "A"}});
  require(additionalExport.valid(), "additional unused SDK export fixture is invalid");
  dependentRequest.usage->nativeProject = additionalExport.value;
  const auto extended = engine.build(dependentRequest); check(extended); run(extended, "41\n");
  require(count(extended, BuildTaskKind::Compile) <= 1 && count(extended, BuildTaskKind::Link) <= 1 &&
      extended.plan.tasks.size() <= 2, "an additional unused SDK export rebuilt a prepared package");
  const auto differentExport = n::load_native_sdk_project(sdk, {{"Fixture", "payload"}});
  require(differentExport.valid(), "alternate SDK export fixture is invalid");
  dependentRequest.usage->nativeProject = differentExport.value;
  const auto incompatible = engine.build(dependentRequest);
  require(!incompatible.success() && incompatible.diagnostic.find("native SDK project differs") != std::string::npos,
      "prepared SDK usage accepted changed native descriptors under the same provider fingerprint");
  write(producer / "dynamic.cpp", "#if defined(_WIN32)\n#define API __declspec(dllexport)\n#else\n#define API\n#endif\nextern \"C\" API int dynamic_value(){return 42;}\n");
  n::NativeTarget dynamicTarget;
  dynamicTarget.name = "dynamic"; dynamicTarget.kind = n::TargetKind::shared_library;
  dynamicTarget.sources = {"dynamic.cpp"};
  auto dynamicRequest = build; dynamicRequest.sourceProject->targets.push_back(dynamicTarget); dynamicRequest.target = "dynamic";
  const auto dynamic = engine.build_native_library(dynamicRequest); check(dynamic);
  require(dynamic.library && dynamic.library->data().runtime, "shared SDK fixture has no validated runtime descriptor");
  const auto &dynamicData = dynamic.library->data();
  require(!dynamicData.artifact.linkFile.empty() && dynamicData.linkFile == dynamicData.artifact.linkFile,
      "prepared shared library did not use the planner's actual link operand");
  fs::copy_file(dynamicData.linkFile, sdk / "lib" / dynamicData.linkFile.filename());
  std::string runtime = "runtime={name='" + dynamicData.runtime->name + "',system=[";
  for (const auto &name : dynamicData.runtime->system)
  {
    require(name.find('\'') == std::string::npos, "unexpected fixture runtime spelling");
    runtime += "'" + name + "',";
  }
  runtime += "]";
  if (dynamicData.runtime->file)
  {
    fs::copy_file(dynamicData.artifact.path, sdk / "lib" / dynamicData.artifact.path.filename());
    runtime += ",file='lib/" + path_text(dynamicData.artifact.path.filename()) + "'";
  }
  runtime += "}\n";
  write(sdk / "vix.toml", document + "[[targets]]\nname='dynamic'\nkind='shared'\nartifact='lib/" +
      path_text(dynamicData.linkFile.filename()) + "'\n" + runtime);
  const auto sharedSdk = n::load_native_sdk_project(sdk, {{"Fixture", "api"}, {"Dynamic", "dynamic"}});
  require(sharedSdk.valid(), "native shared SDK project did not load");
  write(consumer / "main.cpp", "#include <cstdio>\n#if defined(_WIN32)\n#define API __declspec(dllimport)\n#else\n#define API\n#endif\nextern \"C\" API int dynamic_value();int main(){std::printf(\"%d\\n\",dynamic_value());}\n");
  auto sharedRequest = request;
  sharedRequest.sourceProject->targets.front().sdkRequirements = {{n::UsageVisibility::private_, "Dynamic"}};
  sharedRequest.usage->nativeProject = sharedSdk.value; sharedRequest.usage->fingerprint = sharedSdk.value->identity();
  const auto shared = engine.build(sharedRequest); check(shared); run(shared, "42\n");
  require(!shared.plan.runtimeRequirements.empty() && count(shared, BuildTaskKind::Compile) == 1 &&
      count(shared, BuildTaskKind::Link) == 1 && count(shared, BuildTaskKind::Archive) == 0,
      "native shared SDK did not use ordinary runtime publication without rebuilding the import");
  const auto appArtifact = std::find_if(shared.plan.artifacts.begin(), shared.plan.artifacts.end(),
      [](const auto &artifact) { return artifact.target == "app"; });
  require(appArtifact != shared.plan.artifacts.end(), "shared SDK consumer artifact is missing");
  std::string runtimeIssue;
  const auto bundle = n::project_native_runtime_bundle(shared.plan, appArtifact->path, runtimeIssue);
  require(bundle && runtimeIssue.empty() && !bundle->libraries.empty() &&
      bundle->libraries.size() == bundle->expectedDigests.size(), "native runtime publication description was lost");
  auto incompletePlan = shared.plan;
  for (auto &requirement : incompletePlan.runtimeRequirements)
    if (requirement.artifact == appArtifact->path) requirement.expectedDigests.clear();
  require(!n::project_native_runtime_bundle(incompletePlan, appArtifact->path, runtimeIssue) &&
      runtimeIssue.find("expected content identity") != std::string::npos,
      "runtime publication description certified incomplete content evidence");
  const auto sharedWarm = engine.build(sharedRequest); check(sharedWarm); run(sharedWarm, "42\n");
  require(sharedWarm.plan.tasks.empty(), "unchanged native shared SDK consumption repeated build work");
  std::map<std::string, std::string> digests;
  for (const auto &entry : fs::directory_iterator(sdk / "lib"))
  {
    const auto digest = sha256_file_bounded(entry.path(), 256u * 1024u * 1024u);
    require(digest.has_value(), "cannot acquire real SDK artifact identities");
    digests.emplace("lib/" + path_text(entry.path().filename()), *digest);
  }
  const auto pinned = n::load_native_sdk_project(sdk, {{"Fixture", "api"}, {"Dynamic", "dynamic"}}, digests, nullptr);
  require(pinned.valid(), "SDK content evidence did not load");
  auto pinnedRequest = sharedRequest; pinnedRequest.usage->nativeProject = pinned.value;
  pinnedRequest.usage->fingerprint = pinned.value->identity();
  const auto verified = engine.build(pinnedRequest); check(verified); run(verified, "42\n");
  const auto image = sdk / "lib" / dynamicData.artifact.path.filename();
  std::ifstream imageInput(image, std::ios::binary);
  const std::string imageBytes{std::istreambuf_iterator<char>{imageInput}, {}}; imageInput.close();
  const auto imageTime = fs::last_write_time(image);
  write(producer / "dynamic.cpp", "#if defined(_WIN32)\n#define API __declspec(dllexport)\n#else\n#define API\n#endif\nextern \"C\" API int dynamic_value(){return 43;}\n");
  const auto differentImage = engine.build_native_library(dynamicRequest); check(differentImage);
  require(differentImage.library != nullptr, "changed runtime publication is missing");
  fs::copy_file(differentImage.library->data().artifact.path, image, fs::copy_options::overwrite_existing);
  fs::last_write_time(image, imageTime);
  const auto rejectedImage = engine.build(pinnedRequest);
  constexpr std::string_view contentIssue = "cannot retain the verified shared import contents and locator";
  if (rejectedImage.success() || !rejectedImage.execution.taskResults.empty() ||
      rejectedImage.diagnostic.find(contentIssue) == std::string::npos)
    std::cerr << "Pinned runtime rejection: success=" << rejectedImage.success() << " tasks=" <<
        rejectedImage.execution.taskResults.size() << " diagnostic=" << rejectedImage.diagnostic << '\n';
  require(!rejectedImage.success() && rejectedImage.execution.taskResults.empty() &&
      rejectedImage.diagnostic.find(contentIssue) != std::string::npos,
      "SDK runtime mutation did not fail at the expected content and locator guard");
  run(verified, "42\n");
  write(image, imageBytes); fs::last_write_time(image, imageTime);
  const auto verifiedWarm = engine.build(pinnedRequest); check(verifiedWarm); run(verifiedWarm, "42\n");
  require(verifiedWarm.plan.tasks.empty(), "restoring valid provider-pinned SDK bytes caused unnecessary work");
  const auto incomplete = n::load_native_sdk_project(sdk, {{"Dynamic", "dynamic"}},
      std::map<std::string, std::string>{{"lib/" + files.at("A"), digests.at("lib/" + files.at("A"))}}, nullptr);
  require(incomplete.valid(), "structurally valid incomplete SDK evidence did not load");
  pinnedRequest.usage->nativeProject = incomplete.value;
  const auto absentDigest = engine.build(pinnedRequest);
  require(!absentDigest.success() && absentDigest.diagnostic.find("provider SHA-256") != std::string::npos,
      "selected SDK artifact without its provider identity was silently admitted");
  auto pinnedObject = pinnedRequest; pinnedObject.controls.emit = std::vector{n::NativeArtifactKind::object};
  const auto noLink = engine.build(pinnedObject); check(noLink);
  require(count(noLink, BuildTaskKind::Link) == 0 && noLink.plan.emittedArtifacts.size() == 1,
      "object emission required provider evidence for an unused link artifact");
#if !defined(_WIN32)
  const auto outside = fixture.path / "outside-sdk-headers";
  fs::create_directory(outside); fs::rename(sdk / "include", sdk / "saved-include");
  fs::create_directory_symlink(outside, sdk / "include");
  const auto escaped = engine.build(sharedRequest);
  require(!escaped.success() && escaped.execution.taskResults.empty() &&
      escaped.diagnostic.find("outside project root") != std::string::npos,
      "SDK path containment was trusted after its include locator changed");
  fs::remove(sdk / "include"); fs::rename(sdk / "saved-include", sdk / "include");
#endif
  std::cout << "Native SDK imported project: PASS\n";
  return 0;
}
catch (const std::exception &error)
{ std::cerr << error.what() << '\n'; return 1; }
