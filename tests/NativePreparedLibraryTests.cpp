#include <vix/engine/Engine.hpp>
#include <vix/engine/ArtifactCache.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeRuntime.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include "../src/NativePreparedLibraryProjection.hpp"
#include <algorithm>
#include <atomic>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace e = vix::engine;
namespace n = e::native;
namespace
{
  void require(bool value, const char *message)
  { if (!value) throw std::runtime_error(message); }
  void write(const fs::path &file, std::string_view bytes)
  {
    fs::create_directories(file.parent_path()); std::ofstream output(file, std::ios::binary);
    output << bytes; require(output.good(), "cannot write prepared-library fixture");
  }
  void check(const e::NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.output;
    }
    require(result.success(), "prepared-library build failed");
  }
  std::size_t count(const e::NativeBuildResult &result, e::BuildTaskKind kind)
  {
    return static_cast<std::size_t>(std::count_if(result.plan.tasks.begin(), result.plan.tasks.end(),
        [&](const auto &task) { return task.kind == kind; }));
  }
  const n::NativePlannedArtifact &program(const e::NativeBuildResult &result)
  {
    const auto found = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(),
        [](const auto &artifact) { return artifact.target == "app"; });
    require(found != result.plan.artifacts.end(), "prepared-library consumer executable missing"); return *found;
  }
  void output(const e::NativeBuildResult &result, std::string_view expected)
  {
    const auto &artifact = program(result); const auto text = artifact.path.generic_u8string();
    e::process::Command command; command.argv = {std::string{text.begin(), text.end()}};
    std::string issue;
    require(n::prepare_native_runtime_environment(command, n::native_host_source_platform().operatingSystem,
        artifact.runtimeLibraryDirectories, issue), "cannot prepare consumer runtime environment");
    const auto ran = e::process::execute(command);
    require(ran.success() && ran.output == expected, "prepared-library consumer executed stale or incompatible contents");
  }
  const std::string consumerManifest = R"(format=2
[project]
name="prepared-library-consumer"
cxx-standard="c++20"
[[packages]]
alias="dependency"
source="registry"
registry="vix"
publisher="fixture"
name="prepared-library"
requirement={exact="1.0.0"}
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
[[targets.package-uses]]
package="dependency"
target="core"
visibility="private"
)";
  const std::string consumerSource = R"(#include <api.hpp>
#include <cstdio>
#ifdef BUILDING_LIBRARY
#error private producer options leaked into a consumer
#endif
int main(){std::printf("%d\n",core());}
)";
  e::NativeBuildRequest consumer(const fs::path &root, const fs::path &libraryRoot,
      const std::shared_ptr<const n::NativePreparedLibrary> &published)
  {
    const auto document = n::read_native_project(root); require(document.valid(), "consumer manifest invalid");
    const auto dependency = n::read_native_project(libraryRoot); require(dependency.valid(), "library manifest invalid");
    n::ResolvedNativeTarget app;
    app.localName = app.buildName = "app"; app.sourceRoot = root;
    app.projectFormat = 2; app.projectStandard = document.value->project.cxxStandard;
    app.target = document.value->project.targets.front(); app.resolvedUses = {{n::UsageVisibility::private_, "prepared-core"}};
    n::ResolvedNativeTarget core;
    core.packageNodeId = "verified-provider-fixture"; core.localName = "core"; core.buildName = "prepared-core";
    core.sourceRoot = libraryRoot; core.projectFormat = 2;
    core.projectStandard = dependency.value->project.cxxStandard; core.projectCStandard = dependency.value->project.cStandard;
    core.target = dependency.value->project.targets.front(); core.preparedLibrary = published;
    e::NativeBuildRequest request; request.projectRoot = root; request.target = "app";
    request.compiler = VIX_ENGINE_TEST_COMPILER; request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
    request.profile = "release"; request.jobs = 1;
    request.resolvedManifestIdentity = document.value->manifestIdentity; request.resolvedTargets = {app, core};
    return request;
  }

  std::string reuse(const fs::path &root, bool shared, bool cSource)
  {
    const auto libraryRoot = root / fs::path{u8"library \u03a9"};
    const std::string manifest = std::string{R"(format=2
[project]
name="prepared-library"
cxx-standard="c++23"
[[targets]]
name="core"
kind=")"} + (shared ? "shared" : "static") + "\"\nsources=[\"core." + (cSource ? "c" : "cpp") + R"("]
includes={public=["include"]}
definitions={private=["BUILDING_LIBRARY=1"],public=["PUBLISHED_SHARED=)" + (shared ? "1" : "0") + R"("]}
[[targets.configured-headers]]
input="configuration.in"
output="configuration.hpp"
visibility="public"
values={VALUE="1"}
)";
    const std::string source = "#include <api.hpp>\n#include \"value.hpp\"\n#ifndef BUILDING_LIBRARY\n#error missing producer option\n#endif\nint core(void){return VALUE;}\n";
    write(libraryRoot / "vix.toml", manifest);
    write(libraryRoot / "configuration.in", "#define CONFIGURED_VALUE @VALUE@\n");
    write(libraryRoot / "value.hpp", "#define VALUE 41\n");
    write(libraryRoot / (cSource ? "core.c" : "core.cpp"), source);
    write(libraryRoot / "include/api.hpp", R"(#pragma once
#include <configuration.hpp>
#if CONFIGURED_VALUE != 1
#error generated public configuration was lost
#endif
#if defined(__cplusplus)
#if __cplusplus <= 202002L
#error public C++ minimum was lost
#endif
extern "C" {
#endif
#if defined(_WIN32) && PUBLISHED_SHARED
#if defined(BUILDING_LIBRARY)
#define API __declspec(dllexport)
#else
#define API __declspec(dllimport)
#endif
#else
#define API
#endif
API int core(void);
#ifdef __cplusplus
}
#endif
)");
    e::ArtifactCachePaths paths{root / "compiled-cache"}; e::Artifact identity;
    identity.package = "fixture/prepared-library"; identity.version = "1.0.0";
    identity.target = n::native_platform_identity(); identity.compiler = "native-contexts";
    identity.buildType = "release"; identity.fingerprint = *e::sha256_file(libraryRoot / "vix.toml");
    e::NativeBuildRequest dependency; dependency.projectRoot = libraryRoot; dependency.target = "core";
    dependency.compiler = VIX_ENGINE_TEST_COMPILER; dependency.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
    dependency.profile = "release"; dependency.jobs = 1;
    dependency.stateDirectory = e::ArtifactCache::artifact_path(paths, identity);
    e::Engine engine; auto published = engine.build_native_library(dependency); check(published);
    require(published.library && count(published, e::BuildTaskKind::Compile) == 1,
        "library construction did not use the ordinary native planner");
    for (unsigned index = 0; index != 4; ++index)
    {
      const auto project = root / ("consumer " + std::to_string(index));
      write(project / "vix.toml", consumerManifest); write(project / "main.cpp", consumerSource);
      const auto reused = engine.build_native_library(dependency); check(reused);
      require(reused.library && reused.plan.tasks.empty(), "compatible consumer repeated package compilation/linkage/archiving");
      auto request = consumer(project, libraryRoot, reused.library);
      const auto cold = engine.build(request); check(cold); output(cold, "41\n");
      require(count(cold, e::BuildTaskKind::Compile) == 1 && count(cold, e::BuildTaskKind::Archive) == 0 &&
          count(cold, e::BuildTaskKind::Link) == 1 && cold.plan.minimumCxxStandards.at("app") == n::CxxStandard::cxx23,
          "consumer rebuilt the package or lost its public language requirements");
      const auto warm = engine.build(request); check(warm);
      require(warm.plan.tasks.empty(), "unchanged prepared-library consumer did new work");
      write(project / "main.cpp", consumerSource + "// consumer-only edit\n");
      const auto edited = engine.build(request); check(edited); output(edited, "41\n");
      require(count(edited, e::BuildTaskKind::Compile) == 1 && count(edited, e::BuildTaskKind::Archive) == 0,
          "consumer-only source changes rebuilt a shared package");
      if (index == 3)
      {
        std::error_code error; fs::remove_all(project / ".vix", error); require(!error, "cannot remove owned local fixture build");
        const auto preserved = engine.build_native_library(dependency); check(preserved);
        require(preserved.plan.tasks.empty(), "local consumer cleanup removed the shared dependency cache");
        const auto rebuilt = engine.build(request); check(rebuilt); output(rebuilt, "41\n");
        const auto binaryIdentity = e::sha256_file(program(rebuilt).path);
        const auto stamp = fs::last_write_time(libraryRoot / "value.hpp");
        write(libraryRoot / "value.hpp", "#define VALUE 42\n"); fs::last_write_time(libraryRoot / "value.hpp", stamp);
        const auto stale = engine.build(request);
        require(!stale.success() && stale.execution.tasksRun == 0 && e::sha256_file(program(rebuilt).path) == binaryIdentity,
            "changed producer inputs reused old publication evidence");
        const auto changed = engine.build_native_library(dependency); check(changed);
        request.resolvedTargets.back().preparedLibrary = changed.library;
        const auto current = engine.build(request); check(current); output(current, "42\n");
        write(libraryRoot / "value.hpp", "#define VALUE 41\n"); fs::last_write_time(libraryRoot / "value.hpp", stamp);
        const auto restored = engine.build_native_library(dependency); check(restored);
        require(count(restored, e::BuildTaskKind::Compile) == 0, "prepared library source restoration missed ObjectCache");
        request.resolvedTargets.back().preparedLibrary = restored.library;
        const auto back = engine.build(request); check(back); output(back, "41\n");
        write(restored.library->data().artifact.path, "corrupt owned library\n");
        require(!engine.build(request).success(), "corrupt prepared library passed consumer validation");
        const auto repaired = engine.build_native_library(dependency); check(repaired);
        require(repaired.library && count(repaired, e::BuildTaskKind::Compile) == 0,
            "repairing a corrupt published library unnecessarily recompiled its objects");
        request.resolvedTargets.back().preparedLibrary = repaired.library;
        const auto recovered = engine.build(request); check(recovered); output(recovered, "41\n");
        request.profile = "debug";
        const auto incompatible = engine.build(request);
        require(!incompatible.success() && incompatible.diagnostic.find("publication profile") != std::string::npos &&
            incompatible.execution.tasksRun == 0, "different profiles reused a prepared library");
        const auto validLibrary = e::sha256_file(repaired.library->data().artifact.path);
        write(libraryRoot / (cSource ? "core.c" : "core.cpp"), "invalid source syntax\n");
        const auto failed = engine.build_native_library(dependency);
        require(!failed.success() && !failed.library && failed.verifiedInputSnapshots.empty() &&
            e::sha256_file(repaired.library->data().artifact.path) == validLibrary,
            "failed library compilation certified inputs or replaced a valid shared artifact");
        write(libraryRoot / (cSource ? "core.c" : "core.cpp"), source);
        const auto resumed = engine.build_native_library(dependency); check(resumed);
        require(resumed.plan.tasks.empty(), "failed producer build lost compatible publication evidence");
      }
    }
    return published.context.toolchain.compilerFamily;
  }

  void transitive(const fs::path &root, bool lto, bool shared = false)
  {
    const auto bottomRoot = root / "bottom";
    auto bottomManifest = std::string{R"(format=2
[project]
name="bottom"
[[targets]]
name="core"
kind="static"
sources=["bottom.cpp"]
)"} + (lto ? "interprocedural-optimization=true\n" : "");
    if (shared)
    {
      const auto kind = bottomManifest.find("kind=\"static\""); require(kind != std::string::npos, "bottom kind missing");
      bottomManifest.replace(kind, std::string{"kind=\"static\""}.size(), "kind=\"shared\"\noutput-name=\"bottom\"");
    }
    const std::string exports = shared ? "#ifdef _WIN32\n#define API __declspec(dllexport)\n#else\n#define API\n#endif\n" : "#define API\n";
    write(bottomRoot / "vix.toml", bottomManifest);
    write(bottomRoot / "bottom.cpp", exports + "extern \"C\" API int bottom(){return 41;}\n");
    e::NativeBuildRequest bottom; bottom.projectRoot = bottomRoot; bottom.target = "core";
    bottom.compiler = VIX_ENGINE_TEST_COMPILER; bottom.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
    bottom.profile = "release"; bottom.jobs = 1; bottom.stateDirectory = root / "cache/bottom";
    e::Engine engine; const auto builtBottom = engine.build_native_library(bottom); check(builtBottom);
    require(builtBottom.library != nullptr, "transitive bottom publication missing");
    const auto topRoot = root / "top";
    auto topManifest = consumerManifest;
    const auto replace = [&](const std::string &before, const std::string &after) {
      const auto offset = topManifest.find(before); require(offset != std::string::npos, "transitive fixture declaration missing");
      topManifest.replace(offset, before.size(), after);
    };
    replace("name=\"app\"", "name=\"core\"");
    replace("kind=\"executable\"", shared ? "kind=\"shared\"\noutput-name=\"top\"" : "kind=\"static\"");
    write(topRoot / "vix.toml", topManifest);
    write(topRoot / "main.cpp", exports + "extern \"C\" int bottom();extern \"C\" API int core(){return bottom()+1;}\n");
    auto top = consumer(topRoot, bottomRoot, builtBottom.library);
    top.target = "core"; top.stateDirectory = root / "cache/top";
    top.resolvedTargets.front().localName = top.resolvedTargets.front().buildName = "core";
    const auto builtTop = engine.build_native_library(top); check(builtTop);
    require(builtTop.library && count(builtTop, e::BuildTaskKind::Compile) == 1 &&
        count(builtTop, shared ? e::BuildTaskKind::Link : e::BuildTaskKind::Archive) == 1,
        "transitive producer rebuilt its prepared dependency");
    const auto appRoot = root / "app";
    write(appRoot / "vix.toml", consumerManifest);
    write(appRoot / "main.cpp", "#include <cstdio>\nextern \"C\" int core();int main(){std::printf(\"%d\\n\",core());}\n");
    auto app = consumer(appRoot, topRoot, builtTop.library);
    auto dependency = top.resolvedTargets.back();
    dependency.buildName = "bottom-core";
    dependency.packageNodeId = "verified-bottom-fixture";
    app.resolvedTargets.back().resolvedUses = {{n::UsageVisibility::private_, dependency.buildName}};
    app.resolvedTargets.push_back(std::move(dependency));
    const auto built = engine.build(app); check(built); output(built, "42\n");
    require(count(built, e::BuildTaskKind::Compile) == 1 && count(built, e::BuildTaskKind::Archive) == 0 &&
        count(built, e::BuildTaskKind::Link) == 1, "transitive consumer repeated package work");
    require(built.plan.inheritedInputSnapshots.empty() &&
        built.plan.preparedInputSnapshots.size() == builtTop.library->data().inputs.size(),
        "a transitive library duplicated its ancestor input observations");
    for (const auto &snapshot : builtBottom.library->data().inputs)
      require(std::count(builtTop.library->data().inputs.begin(), builtTop.library->data().inputs.end(), snapshot) == 1,
          "transitive producer copied or duplicated an ancestor observation");
    const auto warm = engine.build(app); check(warm);
    require(warm.plan.tasks.empty(), "transitive warm reuse repeated build work");
    auto incomplete = warm.plan;
    incomplete.preparedInputSnapshots.push_back({});
    const auto rejected = engine.execute_native_plan(incomplete, {});
    require(!rejected.success() && rejected.execution.tasksRun == 0 &&
        rejected.diagnostic.find("owned input snapshot") != std::string::npos,
        "missing prepared dependency observation permitted native execution");
    output(warm, "42\n");
    if (shared && n::native_host_source_platform().operatingSystem != n::NativeOperatingSystem::windows)
    {
      const auto requirement = std::find_if(warm.plan.runtimeRequirements.begin(), warm.plan.runtimeRequirements.end(),
          [&](const auto &value) { return value.artifact == program(warm).path; });
      require(requirement != warm.plan.runtimeRequirements.end() && !requirement->directoryAliases.empty(),
          "transitive shared publication lost its owned runtime directory layouts");
      const auto aliasDirectory = requirement->directory / ".vix-runtime";
      const auto savedDirectory = requirement->directory / "saved-owned-aliases";
      const auto outside = root / "outside-runtime";
      fs::create_directories(outside / ".vix-runtime");
      for (const auto &entry : fs::directory_iterator(requirement->directory))
        if (entry.is_regular_file()) fs::copy_file(entry.path(), outside / entry.path().filename());
      for (const auto &fingerprint : requirement->directoryAliases)
        fs::create_directory_symlink(fs::path{".."}, outside / ".vix-runtime" / fingerprint);
      fs::rename(aliasDirectory, savedDirectory);
      fs::create_directory_symlink(outside / ".vix-runtime", aliasDirectory);
      e::Options options; options.jobs = 1;
      const auto redirected = engine.execute_native_plan(warm.plan, options);
      require(!redirected.success() && redirected.execution.tasksRun == 0 &&
          redirected.diagnostic.find("configuration input location changed") != std::string::npos,
          "identical receipt bytes and alias text hid an external runtime-directory redirection");
      require(fs::remove(aliasDirectory), "cannot remove owned redirected alias-directory fixture");
      fs::rename(savedDirectory, aliasDirectory);
      const auto alias = requirement->directory / ".vix-runtime" / *requirement->directoryAliases.begin();
      require(fs::read_symlink(alias) == fs::path{".."} && fs::canonical(alias) == fs::canonical(requirement->directory),
          "runtime directory alias escapes its verified flat closure");
      require(fs::remove(alias), "cannot remove owned runtime alias fixture");
      const auto repaired = engine.build(app); check(repaired); output(repaired, "42\n");
      require(repaired.plan.tasks.empty(), "restoring an identical runtime alias relinked the consumer");
      require(fs::remove(alias), "runtime alias repair did not publish the alias");
      write(alias, "obstructed runtime alias\n");
      const auto executableIdentity = e::sha256_file(program(repaired).path);
      const auto obstructed = engine.build(app);
      require(!obstructed.success() && obstructed.execution.tasksRun == 0 &&
          e::sha256_file(program(repaired).path) == executableIdentity, "obstructed runtime alias certified or replaced a consumer artifact");
      require(fs::remove(alias), "cannot remove owned runtime alias obstruction");
      const auto resumed = engine.build(app); check(resumed); output(resumed, "42\n");
      require(resumed.plan.tasks.empty(), "runtime layout repair discarded compatible published consumer inputs");
      const auto relocated = root / "relocated program";
      fs::create_directories(relocated / ".vix-runtime");
      fs::copy(requirement->directory, relocated / ".vix-runtime" / requirement->directory.filename(),
          fs::copy_options::recursive | fs::copy_options::copy_symlinks);
      const auto moved = relocated / program(resumed).path.filename();
      fs::copy_file(program(resumed).path, moved);
      e::process::Command command; const auto bytes = moved.generic_u8string(); command.argv = {std::string{bytes.begin(), bytes.end()}};
      const auto ran = e::process::execute(command);
      require(ran.success() && ran.output == "42\n", "relocated prepared shared runtime closure cannot execute independently");
    }
    if (lto)
    {
      const auto link = std::find_if(built.plan.tasks.begin(), built.plan.tasks.end(),
          [](const auto &task) { return task.kind == e::BuildTaskKind::Link; });
      require(link != built.plan.tasks.end() && std::any_of(link->command.begin(), link->command.end(),
          [](const auto &argument) { return argument.starts_with("-flto"); }), "prepared static dependency lost its LTO linkage requirement");
    }
    write(bottomRoot / "bottom.cpp", exports + "extern \"C\" API int bottom(){return 42;}\n");
    const auto stale = engine.build(app);
    require(!stale.success() && stale.execution.tasksRun == 0, "transitive producer source mutation reused stale publication evidence");
  }

  void sdk_context(const fs::path &root)
  {
    const auto libraryRoot = root / "library";
    write(libraryRoot / "vix.toml", R"(format=2
[project]
name="sdk-library"
[[targets]]
name="core"
kind="static"
sources=["core.cpp"]
sdk={private=["FixtureSdk"]}
)");
    write(libraryRoot / "core.cpp", "extern \"C\" int core(){return SDK_VALUE;}\n");
    n::NativeSdkUsage usage; usage.prefix = root / "sdk";
    fs::create_directories(usage.prefix / "include");
    usage.distribution = "explicit-local-fixture"; usage.fingerprint = "fixture-sdk-usage";
    n::NativeSdkComponent component; component.name = "FixtureSdk"; component.kind = "interface";
    component.definitions = {"SDK_VALUE=41"}; usage.components.emplace(component.name, component);
    e::NativeBuildRequest dependency; dependency.projectRoot = libraryRoot; dependency.target = "core";
    dependency.compiler = VIX_ENGINE_TEST_COMPILER; dependency.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
    dependency.profile = "release"; dependency.jobs = 1; dependency.usage = usage;
    dependency.stateDirectory = root / "cache";
    e::Engine engine; const auto published = engine.build_native_library(dependency); check(published);
    require(published.library != nullptr, "SDK-bound library publication missing");
    const auto appRoot = root / "app";
    write(appRoot / "vix.toml", consumerManifest);
    write(appRoot / "main.cpp", "#include <cstdio>\n#ifdef SDK_VALUE\n#error private SDK definitions leaked\n#endif\nextern \"C\" int core();int main(){std::printf(\"%d\\n\",core());}\n");
    auto request = consumer(appRoot, libraryRoot, published.library); request.usage = usage;
    {
      auto target = request.resolvedTargets.back().target; std::vector<std::string> issues;
      require(n::detail::project_prepared_native_library(request.resolvedTargets.back(), target, "release", e::SanitizerMode::None,
          &published.context.toolchain, nullptr, usage, nullptr, issues), "compatible SDK projection was rejected");
      const n::NativeToolchainEnvironment differentEnvironment;
      require(!n::detail::project_prepared_native_library(request.resolvedTargets.back(), target, "release", e::SanitizerMode::None,
          &published.context.toolchain, nullptr, usage, &differentEnvironment, issues) &&
          !issues.empty() && issues.back().find("closed target-tool environment differs") != std::string::npos,
          "closed environment changes reused an inherited-environment library");
      auto changedTools = published.context.toolchain; changedTools.predefinedMacrosIdentity += ":changed";
      require(!n::detail::project_prepared_native_library(request.resolvedTargets.back(), target, "release", e::SanitizerMode::None,
          &changedTools, nullptr, usage, nullptr, issues), "changed observed compiler macros reused an old library publication");
    }
    const auto built = engine.build(request); check(built); output(built, "41\n");
    usage.components.at("FixtureSdk").definitions = {"SDK_VALUE=42"};
    request.usage = usage;
    const auto changed = engine.build(request);
    require(!changed.success() && changed.execution.tasksRun == 0 &&
        changed.diagnostic.find("SDK usage requirements differ") != std::string::npos,
        "SDK options changed under a stable provider fingerprint without invalidating the prepared library");
    dependency.usage = usage;
    const auto updated = engine.build_native_library(dependency); check(updated);
    request.resolvedTargets.back().preparedLibrary = updated.library;
    const auto rebuilt = engine.build(request); check(rebuilt); output(rebuilt, "42\n");
    require(count(rebuilt, e::BuildTaskKind::Compile) == 0, "private producer SDK changes recompiled the consumer");
    component.name = "AdditionalSdk"; component.definitions.clear();
    request.usage->components.emplace(component.name, component);
    const auto expanded = engine.build(request); check(expanded);
    require(expanded.plan.tasks.empty(), "an unused additional consumer SDK component invalidated compatible package inputs");
    request.usage->prefix = root / "different-sdk";
    const auto mismatch = engine.build(request);
    require(!mismatch.success() && mismatch.execution.tasksRun == 0 && mismatch.diagnostic.find("resolved SDK identity") != std::string::npos,
        "a different SDK locator reused a prepared library");
    std::atomic<bool> stop{false};
    dependency.stopRequested = &stop;
    dependency.usage->components.at("FixtureSdk").definitions = {"SDK_VALUE=43"};
    dependency.onEvent = [&](const e::Event &) { stop.store(true); };
    const auto cancelled = engine.build_native_library(dependency);
    require(!cancelled.success() && !cancelled.library && cancelled.verifiedInputSnapshots.empty() &&
        cancelled.execution.status == e::ExecutionStatus::Cancelled,
        "cancellation after producer callbacks certified a prepared library");
    stop.store(false); dependency.onEvent = {};
    const auto resumed = engine.build_native_library(dependency); check(resumed);
    require(resumed.library && resumed.plan.tasks.empty(), "late cancellation discarded a valid already-published producer artifact");
  }
}
int main(int argc, char **argv) try
{
  n::detail::CompilerToolQueryDirectory fixture;
  require(!fixture.path.empty(), "cannot create isolated prepared-library fixture");
  if (argc == 2 && std::string_view{argv[1]} == "--shared-transitive")
  {
    transitive(fixture.path / "transitive-shared", false, true);
    std::cout << "Native prepared shared transitive libraries: PASS\n"; return 0;
  }
  require(argc == 1, "unexpected prepared-library test argument");
  const auto family = reuse(fixture.path / "static", false, false);
  reuse(fixture.path / "shared", true, false);
  reuse(fixture.path / "c-static", false, true);
  transitive(fixture.path / "transitive", family == "gcc");
  transitive(fixture.path / "transitive-shared", false, true);
  sdk_context(fixture.path / "sdk-context");
  std::cout << "Native prepared libraries: PASS\n";
}
catch (const std::exception &error)
{ std::cerr << error.what() << '\n'; return 1; }
