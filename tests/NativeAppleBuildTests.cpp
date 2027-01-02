#include "NativeQualificationTools.hpp"
#ifndef VIX_ENGINE_TEST_APPLE_COMPILER
#define VIX_ENGINE_TEST_APPLE_COMPILER ""
#endif
#ifndef VIX_ENGINE_TEST_APPLE_LINKER
#define VIX_ENGINE_TEST_APPLE_LINKER ""
#endif
#ifndef VIX_ENGINE_TEST_APPLE_ARCHIVER
#define VIX_ENGINE_TEST_APPLE_ARCHIVER ""
#endif
#include "EnvGuard.hpp"
#include "../src/NativeArtifactNaming.hpp"
#include "../src/NativeDriverLinkInputs.hpp"
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/NativeRuntime.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/env/Get.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace n = vix::engine::native;
namespace
{
  const std::string configuredAppleCompiler = vix::engine::testing::configured_tool("VIX_ENGINE_TEST_APPLE_COMPILER", VIX_ENGINE_TEST_APPLE_COMPILER);
  const std::string configuredAppleLinker = vix::engine::testing::configured_tool("VIX_ENGINE_TEST_APPLE_LINKER", VIX_ENGINE_TEST_APPLE_LINKER);
  const std::string configuredAppleArchiver = vix::engine::testing::configured_tool("VIX_ENGINE_TEST_APPLE_ARCHIVER", VIX_ENGINE_TEST_APPLE_ARCHIVER);
  void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix Apple native " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim an isolated Apple native fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  void write(const fs::path &path, std::string_view bytes)
  { std::ofstream out(path, std::ios::binary); out << bytes; require(out.good(), "cannot write Apple fixture"); }
  std::string read(const fs::path &path)
  { std::ifstream input(path, std::ios::binary); return {std::istreambuf_iterator<char>{input}, {}}; }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.taskId << ": " << task.output << '\n';
    }
    require(result.success(), "native Apple build failed");
  }
  fs::path artifact(const NativeBuildResult &result, std::string_view name)
  {
    for (const auto &file : result.plan.artifacts) if (file.target == name) return file.path;
    throw std::runtime_error("native Apple artifact is missing");
  }
  void driver_library_search(const fs::path &linker)
  {
    Root root;
    const auto archives = root.path / "archives", stubs = root.path / "stubs";
    fs::create_directory(archives); fs::create_directory(stubs);
    const auto source = root.path / "main.cpp", implementation = root.path / "implementation.cpp";
    const auto object = root.path / "main.o", libraryObject = root.path / "implementation.o", output = root.path / "output";
    write(source, "extern \"C\" int selection();int main(){return selection();}\n");
    write(implementation, "extern \"C\" int selection(){return 41;}\n");
    write(stubs / "libselection.tbd", "--- !tapi-tbd\ntbd-version: 4\ntargets: [ x86_64-macos ]\n"
        "install-name: '/usr/lib/libselection.dylib'\nexports:\n  - targets: [ x86_64-macos ]\n    symbols: [ _selection ]\n...\n");
    const auto execute = [&](std::vector<std::string> arguments) {
      process::Command command; command.argv = std::move(arguments); command.workingDirectory = root.path; command.mergeStdErr = false;
      process::ObservationOptions options; options.standardInput = std::string_view{}; options.timeout = std::chrono::seconds{20};
      options.retainedBytes = 1024 * 1024; options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
      const auto result = process::observe(command, options);
      if (result.exitCode != 0) std::cerr << result.stdoutEvidence << result.stderrEvidence;
      require(result.started && result.exitCode == 0 && result.captureComplete && result.evidenceComplete && result.inputComplete &&
          !result.interrupted && !result.timedOut && result.errorMessage.empty(), "real Darwin library-search fixture failed");
    };
    for (const auto &[input, destination] : {std::pair{source, object}, std::pair{implementation, libraryObject}})
      execute({configuredAppleCompiler, "--target=x86_64-apple-macos11.0", "-c", input.string(), "-o", destination.string()});
    execute({configuredAppleArchiver, "rcs", (archives / "libselection.a").string(), libraryObject.string()});
    for (const auto &[mode, dynamic] : {std::pair{"", false}, std::pair{"-search_dylibs_first", true},
        std::pair{"-search_dylibs_first,-search_paths_first", false}, std::pair{"-search_paths_first,-search_dylibs_first", true}})
    {
      std::vector<std::string> command{configuredAppleCompiler, "--target=x86_64-apple-macos11.0", "-mlinker-version=820",
          "-nostdlib", "-fuse-ld=" + linker.string(), "-Wl,-fixup_chains", object.string(), "-L" + archives.string(),
          "-L" + stubs.string(), "-lselection", "-o", output.string()};
      if (*mode) command.push_back("-Wl," + std::string{mode});
      InputFingerprintSession inputs;
      const auto observed = n::detail::observe_native_driver_link_inputs(command, {object}, root.path,
          {n::NativeOperatingSystem::macos, n::NativeArchitecture::x86_64}, inputs, nullptr, nullptr);
      if (!observed.valid()) std::cerr << observed.issue << '\n';
      require(observed.valid(), "Darwin library-search inputs could not be observed");
      execute(command);
      const auto machine = n::inspect_native_artifact(output); require(machine.valid(), "real Darwin search result is not valid Mach-O");
      const bool actualDynamic = std::any_of(machine.machines.begin(), machine.machines.end(), [](const auto &entry) {
        return std::any_of(entry.appleLibraries.begin(), entry.appleLibraries.end(), [](const auto &reference) {
          return reference.kind == n::NativeAppleLibraryKind::load && reference.name == "/usr/lib/libselection.dylib";
        });
      });
      const auto expectedInput = dynamic ? stubs / "libselection.tbd" : archives / "libselection.a";
      const bool inputMatches = std::any_of(observed.files.begin(), observed.files.end(), [&](const auto &input) { return input.path == expectedInput; });
      if (actualDynamic != dynamic || !inputMatches) std::cerr << "Darwin search mode " << mode << ": actual dynamic=" << actualDynamic << ", expected input=" << expectedInput << '\n';
      require(actualDynamic == dynamic && inputMatches, "driver runtime identity disagrees with the actual Darwin library-search result");
    }
    const auto shared = root.path / "shared"; fs::create_directory(shared);
    const auto sharedFile = shared / "libselection.so";
    execute({configuredAppleCompiler, "--target=x86_64-apple-macos11.0", "-mlinker-version=820",
        "-nostdlib", "-dynamiclib", "-fuse-ld=" + linker.string(), "-Wl,-fixup_chains,-install_name,/usr/lib/libselection-so.dylib",
        libraryObject.string(), "-o", sharedFile.string()});
    std::vector<std::string> command{configuredAppleCompiler, "--target=x86_64-apple-macos11.0", "-mlinker-version=820",
        "-nostdlib", "-fuse-ld=" + linker.string(), "-Wl,-fixup_chains,-search_dylibs_first", object.string(),
        "-L" + shared.string(), "-L" + stubs.string(), "-lselection", "-o", output.string()};
    InputFingerprintSession inputs;
    const auto observed = n::detail::observe_native_driver_link_inputs(command, {object}, root.path,
        {n::NativeOperatingSystem::macos, n::NativeArchitecture::x86_64}, inputs, nullptr, nullptr);
    if (!observed.valid()) std::cerr << observed.issue << '\n';
    require(observed.valid() && std::any_of(observed.files.begin(), observed.files.end(), [&](const auto &input) {
      return input.path == sharedFile;
    }), "LLVM dylibs-first lookup skipped an earlier Mach-O .so provider");
    execute(command);
    const auto machine = n::inspect_native_artifact(output);
    require(machine.valid() && std::any_of(machine.machines.begin(), machine.machines.end(), [](const auto &entry) {
      return std::any_of(entry.appleLibraries.begin(), entry.appleLibraries.end(), [](const auto &reference) {
        return reference.kind == n::NativeAppleLibraryKind::load && reference.name == "/usr/lib/libselection-so.dylib";
      });
    }), "the real LLVM linker disagreed with the observed .so-before-later-dylib lookup");
  }
  void imported_runtime_fixture(NativeBuildRequest request, const fs::path &linker)
  {
    Root root;
    fs::create_directory(root.path / "prebuilt");
    const auto leaf = root.path / "prebuilt/leaf.data", provider = root.path / "prebuilt/provider.data";
    write(root.path / "leaf.cpp", "extern \"C\" int leaf(){return 41;}\n");
    write(root.path / "provider.cpp", "extern \"C\" int leaf();extern \"C\" int provider(){return leaf();}\n");
    const auto buildLibrary = [&](const char *source, const fs::path &output, const char *identity, bool usesLeaf) {
      process::Command command;
      command.argv = {request.compiler, "-nostdlib", "-dynamiclib", "-fuse-ld=" + linker.string(),
          "-Wl,-fixup_chains,-install_name,@rpath/" + std::string{identity}, (root.path / source).string()};
      if (usesLeaf) command.argv.push_back(leaf.string());
      command.argv.insert(command.argv.end(), {"-o", output.string()}); command.workingDirectory = root.path;
      process::ObservationOptions options; options.timeout = std::chrono::seconds{20}; options.standardInput = std::string_view{};
      options.retainedBytes = 1024 * 1024; options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
      const auto result = process::observe(command, options);
      if (result.exitCode != 0) std::cerr << result.stdoutEvidence << result.stderrEvidence;
      require(result.started && result.exitCode == 0 && result.captureComplete && result.evidenceComplete &&
          result.inputComplete && !result.interrupted && !result.timedOut, "cannot produce real imported Mach-O fixture");
    };
    buildLibrary("leaf.cpp", leaf, "libleaf.dylib", false);
    buildLibrary("provider.cpp", provider, "libprovider.dylib", true);
    write(root.path / "main.c", "int provider(void);int main(void){return provider();}\n");
    write(root.path / "vix.toml", R"(format=2
[project]
name="apple-shared-imports"
[[targets]]
name="app"
kind="executable"
sources=["main.c"]
uses={private=["provider"]}
[[targets]]
name="provider"
kind="shared"
artifact="prebuilt/provider.data"
runtime={name="libprovider.dylib",system=[]}
uses={private=["leaf"]}
[[targets]]
name="leaf"
kind="shared"
artifact="prebuilt/leaf.data"
runtime={name="libleaf.dylib",system=[]}
)");
    request.projectRoot = root.path; request.target = "app"; request.controls = {};
    const auto built = Engine{}.build(request); check(built);
    require(built.plan.runtimeRequirements.size() == 1 && built.plan.runtimeRequirements.front().names.size() == 2,
        "Mach-O shared imports lost their transitive runtime closure");
    const auto &runtime = built.plan.runtimeRequirements.front();
    require(sha256_file(runtime.directory / "libprovider.dylib") == sha256_file(provider) &&
        sha256_file(runtime.directory / "libleaf.dylib") == sha256_file(leaf), "Mach-O runtime publication changed imported bytes");
    std::string issue;
    const auto dynamic = n::inspect_native_runtime(artifact(built, "app"), runtime.machinePlatform, issue);
    require(dynamic && n::native_runtime_has_search_path(*dynamic, runtime.machinePlatform, runtime.searchPath),
        "Mach-O consumer lost its private loader search path");
    const auto warm = Engine{}.build(request); check(warm);
    require(warm.execution.tasksRun == 0, "unchanged imported Mach-O graph repeated work");
    auto invalid = read(root.path / "vix.toml");
    invalid.replace(invalid.find("name=\"libleaf.dylib\""), std::string_view{"name=\"libleaf.dylib\""}.size(), "name=\"incorrect.dylib\"");
    write(root.path / "vix.toml", invalid);
    const auto rejected = Engine{}.build(request);
    require(!rejected.success() && rejected.execution.tasksRun == 0 && rejected.diagnostic.find("loader identity") != std::string::npos,
        "contradictory imported dylib identity reached compiler/linker execution");
  }
  void sdk_fixture(NativeBuildRequest request, const fs::path &linker, bool json = false)
  {
    Root root, sdk;
    fs::create_directories(sdk.path / "usr/lib");
    write(root.path / "vix.toml", "format=2\n[project]\nname=\"synthetic-apple-sdk\"\n[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.c\"]\nuses={private=[\"core\"]}\n"
        "[[targets]]\nname=\"core\"\nkind=\"static\"\nsources=[\"core.c\"]\nsystem={private=[\"framework:Fixture\"]}\n");
    write(root.path / "main.c", "int fixture(void);int embedded(void);int core_value(void);int main(void){return fixture()+embedded()+core_value();}\n");
    write(root.path / "core.c", "int framework_fixture(void);int core_value(void){return framework_fixture();}\n");
    // These are owned test declarations, not a redistributed Apple SDK or a
    // claim that the declared functions have an installed runtime implementation.
    const std::string prefix{"--- !tapi-tbd\ntbd-version: 4\ntargets: [ x86_64-macos, arm64-macos ]\n"};
    const auto jsonLibrary = [](std::string_view name, std::string_view symbol) {
      using Json = nlohmann::json;
      Json library{{"target_info", Json::array({{{"target", "x86_64-macos"}}, {{"target", "arm64-macos"}}})},
          {"install_names", Json::array({{{"name", name}}})}};
      if (!symbol.empty()) library["exported_symbols"] = Json::array({{{"text", {{"global", Json::array({symbol})}}}}});
      return library;
    };
    const auto jsonFile = [&](std::string_view name, std::string_view symbol) {
      return nlohmann::json{{"tapi_tbd_version", 5}, {"main_library", jsonLibrary(name, symbol)}}.dump();
    };
    std::string top = prefix + "install-name: '/usr/lib/libSystem.dylib'\nreexported-libraries:\n"
        "  - targets: [ x86_64-macos, arm64-macos ]\n    libraries: [ '/usr/lib/libfixture.dylib', '/usr/lib/libembedded.dylib' ]\n" +
        prefix + "install-name: '/usr/lib/libembedded.dylib'\nexports:\n  - targets: [ x86_64-macos, arm64-macos ]\n    symbols: [ _embedded ]\n...\n";
    std::string child = prefix + "install-name: '/usr/lib/libfixture.dylib'\nexports:\n"
        "  - targets: [ x86_64-macos, arm64-macos ]\n    symbols: [ _fixture ]\n...\n";
    if (json)
    {
      auto systemLibrary = jsonLibrary("/usr/lib/libSystem.dylib", {});
      systemLibrary["reexported_libraries"] = nlohmann::json::array({{{"names", nlohmann::json::array({"/usr/lib/libfixture.dylib", "/usr/lib/libembedded.dylib"})}}});
      top = nlohmann::json{{"tapi_tbd_version", 5}, {"main_library", systemLibrary},
          {"libraries", nlohmann::json::array({jsonLibrary("/usr/lib/libembedded.dylib", "_embedded")})}}.dump();
      child = jsonFile("/usr/lib/libfixture.dylib", "_fixture");
    }
    const auto systemFile = sdk.path / "usr/lib/libSystem.tbd", childFile = sdk.path / "usr/lib/libfixture.tbd";
    write(systemFile, top); write(childFile, child);
    const auto embeddedFile = sdk.path / "usr/lib/libembedded.tbd";
    const auto externalEmbedded = json ? jsonFile("/usr/lib/libembedded.dylib", "_embedded") : prefix + "install-name: '/usr/lib/libembedded.dylib'\nexports:\n"
        "  - targets: [ x86_64-macos, arm64-macos ]\n    symbols: [ _embedded ]\n...\n";
    write(embeddedFile, externalEmbedded);
    const auto frameworkFile = sdk.path / "System/Library/Frameworks/Fixture.framework/Fixture.tbd";
    fs::create_directories(frameworkFile.parent_path());
    const auto framework = json ? jsonFile("/System/Library/Frameworks/Fixture.framework/Fixture", "_framework_fixture") : prefix + "install-name: '/System/Library/Frameworks/Fixture.framework/Fixture'\nexports:\n"
        "  - targets: [ x86_64-macos, arm64-macos ]\n    symbols: [ _framework_fixture ]\n...\n";
    write(frameworkFile, framework);
    const auto alternateFile = sdk.path / "System/Library/Frameworks/Alternate.framework/Alternate.tbd";
    fs::create_directories(alternateFile.parent_path());
    auto alternateFramework = framework;
    alternateFramework.replace(alternateFramework.find("Fixture.framework/Fixture"), std::string_view{"Fixture.framework/Fixture"}.size(),
        "Alternate.framework/Alternate");
    write(alternateFile, alternateFramework);
    tests::EnvGuard flags("LDFLAGS"); flags.set("-Wl,-fixup_chains -fuse-ld=\"" + linker.string() + "\"");
    request.projectRoot = root.path; request.sysroot = sdk.path; request.target = "app"; request.controls = {};
    const auto built = Engine{}.build(request); check(built); const auto binary = artifact(built, "app");
    for (const auto &task : built.plan.tasks)
      if (task.kind == BuildTaskKind::Archive)
        require(std::find(task.command.begin(), task.command.end(), "-framework") == task.command.end(),
            "a static library's private framework was passed to its archiver");
      else if (task.id == "link:app")
        require(std::count(task.command.begin(), task.command.end(), "-framework") == 1 &&
            std::find(task.command.begin(), task.command.end(), "Fixture") != task.command.end(),
            "a static library's private framework was lost or duplicated in its consumer link");
    const auto original = sha256_file(binary);
    require(std::any_of(built.plan.toolchainInputs.begin(), built.plan.toolchainInputs.end(), [&](const auto &input) { return input.path == childFile; }) &&
        std::any_of(built.plan.toolchainInputs.begin(), built.plan.toolchainInputs.end(), [&](const auto &input) { return input.path == systemFile; }) &&
        std::any_of(built.plan.toolchainInputs.begin(), built.plan.toolchainInputs.end(), [&](const auto &input) { return input.path == frameworkFile; }) &&
        std::any_of(built.plan.toolchainInputs.begin(), built.plan.toolchainInputs.end(), [&](const auto &input) { return input.path == embeddedFile; }),
        "the SDK search-path provider overriding an embedded reexport was not retained as a content input");
    const auto warm = Engine{}.build(request); check(warm); require(warm.execution.tasksRun == 0, "unchanged SDK text stubs repeated native work");
    const auto embeddedTime = fs::last_write_time(embeddedFile);
    auto changedEmbedded = externalEmbedded;
    changedEmbedded.replace(changedEmbedded.find("_embedded"), 9, "_missingx");
    write(embeddedFile, changedEmbedded); fs::last_write_time(embeddedFile, embeddedTime);
    const auto failedEmbedded = Engine{}.build(request);
    require(!failedEmbedded.success() && sha256_file(binary) == original &&
        std::none_of(failedEmbedded.plan.tasks.begin(), failedEmbedded.plan.tasks.end(), [](const auto &task) {
          return task.kind == BuildTaskKind::Compile || task.kind == BuildTaskKind::Archive;
        }) && std::any_of(failedEmbedded.execution.taskResults.begin(), failedEmbedded.execution.taskResults.end(), [](const auto &task) {
          return task.taskId == "link:app" && task.exitCode != 0 && task.output.find("embedded") != std::string::npos;
        }), "mutation of an external provider shadowing an embedded document did not invalidate its consumer link");
    write(embeddedFile, externalEmbedded); fs::last_write_time(embeddedFile, embeddedTime);
    const auto restoredEmbedded = Engine{}.build(request); check(restoredEmbedded);
    require(sha256_file(binary) == original, "external reexport recovery did not preserve the correct executable");
    fs::remove(embeddedFile);
    const auto inlined = Engine{}.build(request); check(inlined);
    require(std::none_of(inlined.plan.toolchainInputs.begin(), inlined.plan.toolchainInputs.end(), [&](const auto &input) {
      return input.path == embeddedFile;
    }), "a missing external reexport was retained instead of its embedded fallback");
    const auto inlinedWarm = Engine{}.build(request); check(inlinedWarm);
    require(inlinedWarm.execution.tasksRun == 0, "an unchanged embedded fallback repeated work");
    write(embeddedFile, externalEmbedded);
    const auto externalAgain = Engine{}.build(request); check(externalAgain);
    require(sha256_file(binary) == original && std::any_of(externalAgain.plan.toolchainInputs.begin(), externalAgain.plan.toolchainInputs.end(), [&](const auto &input) {
      return input.path == embeddedFile;
    }), "recreating an external provider did not replace the embedded fallback in the observed closure");
    const auto manifest = read(root.path / "vix.toml");
    auto alternateManifest = manifest;
    alternateManifest.replace(alternateManifest.find("framework:Fixture"), std::string_view{"framework:Fixture"}.size(), "framework:Alternate");
    write(root.path / "vix.toml", alternateManifest);
    const auto alternate = Engine{}.build(request); check(alternate);
    require(sha256_file(binary) != original && std::none_of(alternate.plan.tasks.begin(), alternate.plan.tasks.end(), [](const auto &task) {
      return task.kind == BuildTaskKind::Compile || task.kind == BuildTaskKind::Archive;
    }), "changing a private static framework did not relink its consumer alone");
    write(root.path / "vix.toml", manifest);
    const auto restoredFramework = Engine{}.build(request); check(restoredFramework);
    require(sha256_file(binary) == original && std::none_of(restoredFramework.plan.tasks.begin(), restoredFramework.plan.tasks.end(), [](const auto &task) {
      return task.kind == BuildTaskKind::Compile || task.kind == BuildTaskKind::Archive;
    }), "returning to a framework provider recompiled or archived unchanged native inputs");
    const auto time = fs::last_write_time(childFile);
    auto changed = child; changed.replace(changed.find("_fixture"), 8, "_missing");
    write(childFile, changed); fs::last_write_time(childFile, time);
    const auto failed = Engine{}.build(request);
    require(!failed.success() && sha256_file(binary) == original &&
        std::none_of(failed.plan.tasks.begin(), failed.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }) &&
        std::any_of(failed.execution.taskResults.begin(), failed.execution.taskResults.end(), [](const auto &task) {
          return task.taskId == "link:app" && task.exitCode != 0 && task.output.find("fixture") != std::string::npos;
        }), "changed SDK export bytes did not invalidate linkage or preserved a false success");
    write(childFile, child); fs::last_write_time(childFile, time);
    const auto recovered = Engine{}.build(request); check(recovered);
    require(sha256_file(binary) == original, "return to SDK content A did not recover the valid executable");
    const auto rejected = [&](std::string_view reason) {
      const auto result = Engine{}.build(request);
      if (result.success() || result.diagnostic.find(reason) == std::string::npos) std::cerr << result.diagnostic << '\n';
      require(!result.success() && result.execution.tasksRun == 0 && result.diagnostic.find(reason) != std::string::npos &&
          sha256_file(binary) == original, "invalid SDK dependency did not fail before execution/publication with the expected cause");
    };
    fs::remove(childFile); rejected("missing"); write(childFile, child);
    fs::remove(frameworkFile); rejected("framework");
    auto objects = request; objects.controls.emit = std::vector{n::NativeArtifactKind::object};
    const auto intermediate = Engine{}.build(objects); check(intermediate);
    require(std::none_of(intermediate.plan.tasks.begin(), intermediate.plan.tasks.end(), [](const auto &task) {
      return task.kind == BuildTaskKind::Archive || task.kind == BuildTaskKind::Link;
    }), "object-only emission required an unneeded framework or library link");
    write(frameworkFile, framework);
    write(childFile, "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios ]\ninstall-name: '/usr/lib/libfixture.dylib'\n...\n");
    rejected("architecture/platform"); write(childFile, child);
    write(childFile, "interrupted stub"); rejected("text stub"); write(childFile, child);
    write(childFile, prefix + "install-name: '/usr/lib/libfixture.dylib'\nreexported-libraries:\n"
        "  - targets: [ x86_64-macos, arm64-macos ]\n    libraries: [ '/usr/lib/libSystem.dylib' ]\n...\n");
    rejected("cyclic"); write(childFile, child);
    fs::copy_file(binary, sdk.path / "usr/lib/libSystem.dylib"); rejected("ambiguous"); fs::remove(sdk.path / "usr/lib/libSystem.dylib");
    const auto final = Engine{}.build(request); check(final);
    require(sha256_file(binary) == original, "SDK rejection/recovery damaged the last successful artifact");
  }
}
int main(int argc, char **argv)
{
  if (!vix::engine::testing::has_tool_configuration({
      {"VIX_ENGINE_TEST_APPLE_COMPILER", configuredAppleCompiler},
      {"VIX_ENGINE_TEST_APPLE_LINKER", configuredAppleLinker},
      {"VIX_ENGINE_TEST_APPLE_ARCHIVER", configuredAppleArchiver}})) return 77;

  try
  {
    std::string testCase;
    if (argc == 1)
      if (const auto selected = vix::env::get("VIX_ENGINE_TEST_APPLE_CASE")) testCase = selected.value();
    if (!testCase.empty() && testCase != "all" && testCase != "sdk" && testCase != "sdk-json" && testCase != "driver-search" && testCase != "imports")
      throw std::runtime_error("unsupported native Apple regression case");
    const bool sdkOnly = testCase == "sdk" || testCase == "sdk-json", searchOnly = testCase == "driver-search";
    if (argc > 1)
    {
      process::Command command; command.mergeStdErr = false;
      command.argv = {configuredAppleCompiler, "--target=" + read(fs::absolute(argv[0]).parent_path() / "target")};
      if (fs::path{argv[0]}.filename() == "selected-cc") command.argv.push_back("--driver-mode=gcc");
      bool linking = true;
      for (int index = 1; index < argc; ++index)
      {
        const std::string_view argument{argv[index]};
        if (argument == "-c" || argument == "-S" || argument == "-E" || argument == "-fsyntax-only" ||
            argument == "-dumpmachine" || argument.starts_with("-print-")) linking = false;
      }
      // Select the modern Darwin link-command dialect supported by this LLD;
      // this declared driver option is not an observed Apple ld version.
      if (linking) command.argv.push_back("-mlinker-version=820");
      for (int index = 1; index < argc; ++index) command.argv.emplace_back(argv[index]);
      process::ObservationOptions options; options.retainedBytes = 1024 * 1024;
      const auto result = process::observe(command, options);
      std::cout << result.stdoutEvidence; std::cerr << result.stderrEvidence;
      return result.started && result.captureComplete && result.evidenceComplete && result.inputComplete &&
          !result.interrupted && !result.timedOut && result.errorMessage.empty() ? result.exitCode : 127;
    }
    Root root, tools, home;
    tests::EnvGuard selectedHome("HOME"), cpp("CPPFLAGS"), cxx("CXXFLAGS"), c("CFLAGS"), ld("LDFLAGS"),
        cp("CPATH"), ci("C_INCLUDE_PATH"), cxxi("CPLUS_INCLUDE_PATH"), ar("AR"), sdk("SDKROOT"), deployment("MACOSX_DEPLOYMENT_TARGET");
    selectedHome.set(home.path.string()); cpp.set(""); cxx.set(""); c.set(""); cp.set(""); ci.set(""); cxxi.set("");
    sdk.unset(); deployment.unset(); ar.set(configuredAppleArchiver);
    const auto linker = tools.path / "ld64.lld";
    // LLVM's installed multi-driver dispatches by argv[0]. Preserve its owned
    // Darwin role alias, even when the executable image itself is named lld.
    fs::create_symlink(configuredAppleLinker, linker);
    if (!sdkOnly && testCase != "imports") driver_library_search(linker);
    if (searchOnly) { std::cout << "Darwin library-search cases passed; no target execution\n"; return 0; }
    ld.set("-nostdlib -Wl,-fixup_chains -fuse-ld=" + std::string{"\""} + linker.string() + "\"");
    write(root.path / "vix.toml", R"(format=2
[project]
name="apple-native"
[[targets]]
name="base"
kind="static"
sources=["base.c"]
[[targets]]
name="core"
kind="static"
sources=["core.cpp"]
uses={private=["base"]}
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["core"]}
[[targets]]
name="shared"
kind="shared"
sources=["shared é source.cpp"]
uses={private=["leaf"]}
shared-version={version="2.3.4",abi="2"}
default-build=false
[[targets]]
name="leaf"
kind="shared"
sources=["leaf.cpp"]
default-build=false
[[targets]]
name="dynamic"
kind="executable"
sources=["dynamic.cpp"]
uses={private=["shared"]}
default-build=false
)");
    write(root.path / "value.h", "#define VALUE 41\n");
    write(root.path / "base.c", "int base(void){return 0;}\n");
    write(root.path / "core.cpp", "#include \"value.h\"\nextern \"C\" int base(void);int value(){return VALUE+base();}\n");
    const std::string entry{"int value();int main(){return value();}\n"}; write(root.path / "main.cpp", entry);
    write(root.path / "leaf.cpp", "extern \"C\" int leaf_value(){return 41;}\n");
    write(root.path / fs::path{u8"shared é source.cpp"}, "extern \"C\" int leaf_value();extern \"C\" int shared_value(){return leaf_value();}\n");
    write(root.path / "dynamic.cpp", "extern \"C\" int shared_value();int main(){return shared_value();}\n");
    require(n::detail::native_apple_library_version("65535.255.255") == std::optional<std::uint32_t>{0xffffffffu} &&
        !n::detail::native_apple_library_version("1.2.3.4") && !n::detail::native_apple_library_version("65536") &&
        !n::detail::native_apple_library_version("1.256") && !n::detail::native_apple_library_version("1.2.256"),
        "Mach-O version admission lost the packed field limits");
    for (const auto *declared : {"x86_64-apple-macos11.0", "arm64-apple-macos11.0"})
    {
      const auto directory = tools.path / declared; fs::create_directory(directory); write(directory / "target", declared);
      const auto compiler = directory / "selected-cxx", cCompiler = directory / "selected-cc";
      fs::copy_file(fs::absolute(argv[0]), compiler); fs::copy_file(fs::absolute(argv[0]), cCompiler);
      process::Command query; query.argv = {compiler.string(), "-dumpmachine"}; query.mergeStdErr = false;
      process::ObservationOptions queryOptions; queryOptions.standardInput = std::string_view{};
      queryOptions.timeout = std::chrono::seconds{15}; queryOptions.retainedBytes = 1024 * 1024;
      queryOptions.ownProcessGroup = true; queryOptions.retireDescendantsOnExit = true;
      const auto target = process::observe(query, queryOptions);
      require(target.started && target.exitCode == 0 && target.captureComplete && target.evidenceComplete &&
          target.inputComplete && !target.timedOut && !target.interrupted && target.errorMessage.empty(), "Apple fixture cannot report its actual target");
      auto triple = target.stdoutEvidence; while (!triple.empty() && (triple.back() == '\n' || triple.back() == '\r')) triple.pop_back();
      NativeBuildRequest request; request.projectRoot = root.path; request.compiler = compiler.string(); request.cCompiler = cCompiler.string();
      request.targetTriple = triple; request.target = "app"; request.profile = "release"; request.jobs = 2;
      if (sdkOnly) { sdk_fixture(request, linker, testCase == "sdk-json"); continue; }
      if (testCase == "imports") { imported_runtime_fixture(request, linker); continue; }
      const auto first = Engine{}.build(request); check(first); const auto output = artifact(first, "app");
      const auto expected = n::native_source_platform_from_compiler_target(triple);
      for (const auto &file : first.plan.artifacts)
      {
        const auto machine = n::inspect_native_artifact(file.path);
        require(machine.valid() && machine.machineEvidenceComplete && n::native_artifact_target_issue(machine, expected).empty(),
            "published Apple executable/archive has incompatible machine facts");
      }
      const auto digest = sha256_file(output); require(digest.has_value(), "cannot observe the linked Mach-O bytes");
      const auto warm = Engine{}.build(request); check(warm); require(warm.execution.tasksRun == 0, "unchanged Apple graph repeated work");
      const auto time = fs::last_write_time(root.path / "value.h");
      write(root.path / "value.h", "#define VALUE 42\n"); fs::last_write_time(root.path / "value.h", time);
      const auto changed = Engine{}.build(request); check(changed); const auto changedDigest = sha256_file(output);
      require(changedDigest != digest && std::count_if(changed.plan.tasks.begin(), changed.plan.tasks.end(), [](const auto &task) {
        return task.kind == BuildTaskKind::Compile; }) == 1, "Apple invalidation lost new bytes or recompiled an unrelated unit");
      write(root.path / "value.h", "#define VALUE 41\n"); fs::last_write_time(root.path / "value.h", time);
      write(root.path / "main.cpp", "int missing_symbol();int main(){return missing_symbol();}\n");
      const auto failed = Engine{}.build(request);
      require(!failed.success() && sha256_file(output) == changedDigest && std::any_of(failed.execution.taskResults.begin(), failed.execution.taskResults.end(), [](const auto &task) {
        return task.taskId == "link:app" && task.exitCode != 0 && task.output.find("missing_symbol") != std::string::npos;
      }), "failed Apple link certified or replaced the old executable");
      write(root.path / "main.cpp", entry);
      const auto restored = Engine{}.build(request); check(restored);
      require(sha256_file(output) == digest && std::none_of(restored.plan.tasks.begin(), restored.plan.tasks.end(), [](const auto &task) {
        return task.kind == BuildTaskKind::Compile; }), "Apple A-B-A object restoration did not relink the matching executable");
      request.controls.emit = n::parse_native_artifact_selection("all,link-map").kinds;
      const auto emitted = Engine{}.build(request); check(emitted);
      require(std::any_of(emitted.emittedArtifacts.begin(), emitted.emittedArtifacts.end(), [](const auto &file) {
        return file.category == n::NativeArtifactKind::link_map && fs::is_regular_file(file.path) && fs::file_size(file.path) > 0;
      }), "Apple linker map was not published with its producing link");
      const auto emittedWarm = Engine{}.build(request); check(emittedWarm);
      require(emittedWarm.execution.tasksRun == 0, "unchanged Apple intermediate emission repeated work");
      auto libraryRequest = request; libraryRequest.target = "shared";
      const auto library = Engine{}.build(libraryRequest); check(library); const auto dylib = artifact(library, "shared");
      require(dylib.filename() == "libshared.2.3.4.dylib" &&
          fs::read_symlink(dylib.parent_path() / "libshared.2.dylib") == dylib.filename() &&
          fs::read_symlink(dylib.parent_path() / "libshared.dylib") == dylib.filename(),
          "Apple shared version naming/aliases inherited an ELF naming policy");
      const auto dynamic = n::inspect_native_artifact(dylib);
      require(dynamic.valid() && n::native_artifact_target_issue(dynamic, expected).empty(), "native dylib has incompatible Mach-O facts");
      const auto link = std::find_if(library.plan.tasks.begin(), library.plan.tasks.end(), [](const auto &task) { return task.id == "link:shared"; });
      require(link != library.plan.tasks.end() && std::find(link->command.begin(), link->command.end(), "-dynamiclib") != link->command.end() &&
          std::find(link->command.begin(), link->command.end(), "@rpath/libshared.2.dylib") != link->command.end() &&
          std::none_of(link->command.begin(), link->command.end(), [](const auto &argument) {
            return argument == "-soname" || argument == "-shared" || argument.find("$ORIGIN") != argument.npos;
          }), "Apple shared link received GNU/ELF runtime naming controls");
      const auto libraryWarm = Engine{}.build(libraryRequest); check(libraryWarm);
      require(libraryWarm.execution.tasksRun == 0, "unchanged native dylib repeated compilation or linkage");
      auto dynamicRequest = request; dynamicRequest.target = "dynamic";
      // This explicitly selected LLD mode supports runtime-free imports without
      // adding a dyld binder symbol from a system library absent in this fixture.
      dynamicRequest.controls.linkerArguments = {"-Wl,-fixup_chains"};
      const auto consumer = Engine{}.build(dynamicRequest); check(consumer);
      const auto consumerLink = std::find_if(consumer.plan.tasks.begin(), consumer.plan.tasks.end(), [](const auto &task) { return task.id == "link:dynamic"; });
      require(consumerLink != consumer.plan.tasks.end() &&
          std::count(consumerLink->command.begin(), consumerLink->command.end(), "-L") == 2 &&
          std::find(consumerLink->command.begin(), consumerLink->command.end(), "-rpath-link") == consumerLink->command.end(),
          "private transitive dylib lookup did not use Darwin library search paths");
      for (const auto &task : consumer.execution.taskResults)
        require(task.output.find("not yet implemented") == std::string::npos, "Mach-O linkage relied on an unimplemented linker option");
      const auto consumerMachine = n::inspect_native_artifact(artifact(consumer, "dynamic"));
      require(consumerMachine.valid() && n::native_artifact_target_issue(consumerMachine, expected).empty(),
          "the consumer of a native dylib did not produce a matching Mach-O executable");
      const auto consumerWarm = Engine{}.build(dynamicRequest); check(consumerWarm);
      require(consumerWarm.execution.tasksRun == 0, "unchanged dylib consumer repeated build work");
      const auto validManifest = read(root.path / "vix.toml"); const std::string versionField{"version=\"2.3.4\",abi=\"2\""};
      const auto versionAt = validManifest.find(versionField); require(versionAt != std::string::npos, "version fixture declaration was lost");
      const auto previousDylib = sha256_file(dylib);
      for (const auto &[version, compatibility] : {std::pair{"65536.0", "2"}, std::pair{"2.256", "2"},
          std::pair{"2.3.4.5", "2"}, std::pair{"2.3.4", "3"}})
      {
        auto invalid = validManifest;
        invalid.replace(versionAt, versionField.size(), "version=\"" + std::string{version} + "\",abi=\"" + compatibility + "\"");
        write(root.path / "vix.toml", invalid);
        const auto rejected = Engine{}.build(libraryRequest);
        require(!rejected.success() && rejected.execution.tasksRun == 0 && rejected.diagnostic.find("shared-version") != std::string::npos &&
            sha256_file(dylib) == previousDylib, "invalid Mach-O version reached a linker or damaged the previous valid dylib");
      }
      write(root.path / "vix.toml", validManifest);
      auto debug = request; debug.profile = "debug";
      const auto debugBuild = Engine{}.build(debug); check(debugBuild);
      require(debugBuild.context.id != emitted.context.id && artifact(debugBuild, "app") != output,
          "Apple Debug and Release artifacts shared a context");
      const auto debugWarm = Engine{}.build(debug); check(debugWarm); require(debugWarm.execution.tasksRun == 0, "unchanged Apple Debug repeated work");
      const auto releaseAgain = Engine{}.build(request); check(releaseAgain);
      require(releaseAgain.execution.tasksRun == 0, "return to compatible Apple Release repeated work");
      sdk_fixture(request, linker);
      sdk_fixture(request, linker, true);
    }
    std::cout << (testCase == "imports" ? "Real transitive Mach-O shared imports passed" : sdkOnly ? "Synthetic x86-64/ARM64 SDK cases passed" :
        "Real x86-64/ARM64 Mach-O graphs, C/C++ archives, A-B-A, failed-link recovery and emission passed")
        << "; real Apple SDK and macOS execution NOT RUN\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
