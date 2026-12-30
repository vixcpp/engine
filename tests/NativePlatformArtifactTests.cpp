#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/ContentHash.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace n = vix::engine::native;
using namespace vix::engine;
namespace
{
  void require(bool value, const char *message)
  { if (!value) throw std::runtime_error(message); }
  const std::string provider = R"(format=2
[project]
name="platform-import"
cxx-standard="c++20"
[[targets]]
name="vendor"
kind="static"
includes={public=["include"]}
[[targets.platform-artifacts]]
file="lib/value.a"
when={os=["linux"]}
[[targets.platform-artifacts]]
file="lib/value.lib"
when={os=["windows"]}
[[targets]]
name="bridge"
kind="interface"
uses={interface=["vendor"]}
)";
  void model()
  {
    const auto parsed = n::parse_native_manifest_text(provider);
    require(parsed.valid() && n::validate_native_project(*parsed.value).valid(), "platform import model rejected");
    const auto &target = parsed.value->targets.front();
    require(n::native_target_is_imported(target), "conditional import treated as a source producer");
    const auto linuxImport = n::select_native_artifact(target, {n::NativeOperatingSystem::linux_, n::NativeArchitecture::x86_64});
    require(linuxImport.valid() && linuxImport.target->artifact == "lib/value.a" && linuxImport.target->platformArtifacts.empty(), "Linux imported location not projected");
    const auto windows = n::select_native_artifact(target, {n::NativeOperatingSystem::windows, n::NativeArchitecture::aarch64});
    require(windows.valid() && windows.target->artifact == "lib/value.lib", "Windows imported location not projected");
    require(target.platformArtifacts.size() == 2 && !target.artifact, "pure import selection mutated declarations");
    require(!n::select_native_artifact(target, {}).valid(), "unknown platform guessed an imported file");
    require(!n::select_native_artifact(target, {n::NativeOperatingSystem::macos, n::NativeArchitecture::aarch64}).valid(), "unsupported platform reused an unrelated import");
    auto invalid = *parsed.value;
    invalid.targets.front().artifact = "literal.a";
    require(!n::validate_native_project(invalid).valid(), "literal and conditional import identities accepted together");
    invalid = *parsed.value;
    invalid.targets.front().platformArtifacts.back().operatingSystems = {n::NativeOperatingSystem::linux_};
    require(!n::validate_native_project(invalid).valid() && !n::select_native_artifact(invalid.targets.front(),
        {n::NativeOperatingSystem::linux_, n::NativeArchitecture::x86_64}).valid(), "ambiguous imported locations accepted");
    invalid = *parsed.value;
    invalid.targets.front().platformArtifacts.front().file = "../escape.a";
    require(!n::validate_native_project(invalid).valid(), "imported platform location escaped its owner");
    invalid = *parsed.value;
    invalid.targets.front().sources = {"source.cpp"};
    require(!n::validate_native_project(invalid).valid(), "conditional import compiled source files");
    auto hostProvider = provider;
    hostProvider.insert(hostProvider.find("includes="), "artifact-role='host'\n");
    const auto hostParsed = n::parse_native_manifest_text(hostProvider);
    require(hostParsed.valid() && n::validate_native_project(*hostParsed.value).valid(), "host-role conditional import rejected");
    invalid = *parsed.value;
    invalid.targets.front().platformArtifacts.resize(65);
    require(!n::validate_native_project(invalid).valid(), "conditional import budget ignored");
    auto legacy = provider; legacy.replace(legacy.find("format=2"), 8, "format=1");
    require(!n::parse_native_manifest_text(legacy).valid(), "legacy format accepted conditional imports");
    for (const auto *file : {"42", "true", "['lib.a']"})
    {
      auto malformed = provider;
      malformed.replace(malformed.find("\"lib/value.a\""), std::string_view{"\"lib/value.a\""}.size(), file);
      const auto rejected = n::parse_native_manifest_text(malformed);
      require(!rejected.valid() && rejected.issues.front().fieldPath.find("platform-artifacts[0].file") != std::string::npos,
          "malformed conditional file lost its field diagnostic");
    }
  }

#if defined(VIX_ENGINE_TEST_COMPILER) && defined(__linux__)
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix platform artifact " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim platform artifact fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &file, std::string_view text)
  { fs::create_directories(file.parent_path()); std::ofstream out(file, std::ios::binary); out << text; require(out.good(), "fixture write failed"); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.output << '\n';
    }
    require(result.success(), "native platform artifact build failed");
  }
  fs::path archive(const NativeBuildResult &result)
  {
    check(result);
    const auto found = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(), [](const auto &item) { return item.kind == n::TargetKind::static_library; });
    require(found != result.plan.artifacts.end(), "fixture archive missing");
    return found->path;
  }
  void run(const NativeBuildResult &result, int expected)
  {
    check(result);
    const auto found = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(), [](const auto &item) { return item.target == "app"; });
    require(found != result.plan.artifacts.end(), "fixture executable missing");
    process::Command command; command.argv = {found->path.string()};
    const auto executed = process::execute(command);
    require(executed.started && executed.exitCode == expected, "platform import linked stale or unrelated bytes");
  }
  void live()
  {
    Root root;
    const auto source = root.path / "producer", sdk = root.path / "sdk with spaces";
    write(source / "vix.toml", "format=2\n[project]\nname='producer'\n[[targets]]\nname='value'\nkind='static'\nsources=['value.cpp']\n");
    write(source / "value.cpp", "int value(){return 41;}\n");
    NativeBuildRequest producerRequest; producerRequest.projectRoot = source;
    producerRequest.compiler = VIX_ENGINE_TEST_COMPILER; producerRequest.profile = "release"; producerRequest.jobs = 1;
    Engine engine;
    const auto library = sdk / "lib/value.a";
    fs::create_directories(library.parent_path());
    fs::copy_file(archive(engine.build(producerRequest)), library);
    write(sdk / "vix.toml", provider);
    write(sdk / "include/value.hpp", "int value();\n");
    write(root.path / "vix.toml", R"(format=2
[project]
name="import-consumer"
[[workspace.members]]
name="vendor"
path="sdk with spaces"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
[[targets.local-uses]]
member="vendor"
target="bridge"
visibility="private"
)");
    write(root.path / "main.cpp", "#include <value.hpp>\nint main(){return value();}\n");
    NativeBuildRequest request; request.projectRoot = root.path; request.compiler = VIX_ENGINE_TEST_COMPILER;
    request.profile = "release"; request.jobs = 1; request.target = "app";
    run(engine.build(request), 41);
    const auto warm = engine.build(request); run(warm, 41);
    require(warm.plan.tasks.empty(), "unchanged platform import rebuilt artifacts");
    const auto sourceTime = fs::last_write_time(source / "value.cpp"), libraryTime = fs::last_write_time(library);
    const auto librarySize = fs::file_size(library);
    for (const auto value : {42, 41})
    {
      write(source / "value.cpp", "int value(){return " + std::to_string(value) + ";}\n");
      fs::last_write_time(source / "value.cpp", sourceTime);
      fs::copy_file(archive(engine.build(producerRequest)), library, fs::copy_options::overwrite_existing);
      require(fs::file_size(library) == librarySize, "fixture did not preserve imported archive size");
      fs::last_write_time(library, libraryTime);
      const auto result = engine.build(request); run(result, value);
      require(std::none_of(result.plan.tasks.begin(), result.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }),
          "imported byte mutation unnecessarily recompiled the consumer");
    }
    fs::remove(library);
    const auto missing = engine.build(request);
    require(!missing.success() && missing.diagnostic.find("imported artifact file does not exist") != std::string::npos,
        "missing selected platform artifact failed for an unrelated reason");
    request.controls.emit = std::vector{n::NativeArtifactKind::object};
    const auto intermediate = engine.build(request); check(intermediate);
    require(intermediate.emittedArtifacts.size() == 1 && intermediate.emittedArtifacts.front().category == n::NativeArtifactKind::object,
        "intermediate compilation required an unused archive or produced the wrong stage");
    const auto restored = archive(engine.build(producerRequest));
    fs::copy_file(restored, library);
    request.controls.emit.reset();
    run(engine.build(request), 41);
    write(sdk / "vix.toml", provider + R"(
[[targets]]
name="path-probe"
kind="executable"
sources=["path.cpp"]
path-definitions=[{name="IMPORTED_PATH",target="vendor",visibility="private"}]
)");
    write(sdk / "path.cpp", "#include <fstream>\nint main(){std::ifstream f(IMPORTED_PATH,std::ios::binary);return f?0:1;}\n");
    request.target = "vendor::path-probe";
    const auto probe = engine.build(request); check(probe);
    const auto program = std::find_if(probe.plan.artifacts.begin(), probe.plan.artifacts.end(), [](const auto &item) { return item.target == "vendor::path-probe"; });
    require(program != probe.plan.artifacts.end(), "path-valued conditional import consumer missing");
    process::Command command; command.argv = {program->path.string()};
    require(process::execute(command).success(), "path-valued definition did not resolve its owning import");
    const auto probeWarm = engine.build(request); check(probeWarm);
    require(probeWarm.plan.tasks.empty(), "path-valued conditional import repeated work");
    const auto sharedRoot = root.path / "shared-consumer";
    write(source / "vix.toml", "format=2\n[project]\nname='producer'\n[[targets]]\nname='value'\nkind='shared'\nsources=['value.cpp']\n");
    const auto sharedProducer = engine.build(producerRequest); check(sharedProducer);
    const auto shared = std::find_if(sharedProducer.plan.artifacts.begin(), sharedProducer.plan.artifacts.end(), [](const auto &item) { return item.kind == n::TargetKind::shared_library; });
    require(shared != sharedProducer.plan.artifacts.end(), "fixture shared library missing");
    fs::create_directories(sharedRoot / "vendor");
    fs::copy_file(shared->path, sharedRoot / "vendor/value.data");
    write(sharedRoot / "vix.toml", R"(format=2
[project]
name="conditional-shared"
[[targets]]
name="vendor"
kind="shared"
runtime={name="libvalue.so",system=["libc.so.6","libstdc++.so.6","libm.so.6","libgcc_s.so.1"]}
[[targets.platform-artifacts]]
file="vendor/value.data"
when={os=["linux"]}
[[targets.platform-artifacts]]
file="vendor/missing.dylib"
when={os=["macos"]}
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["vendor"]}
)");
    write(sharedRoot / "main.cpp", "int value();int main(){return value();}\n");
    auto sharedRequest = request; sharedRequest.projectRoot = sharedRoot; sharedRequest.target = "app";
    run(engine.build(sharedRequest), 41);
    const auto sharedWarm = engine.build(sharedRequest); run(sharedWarm, 41);
    require(sharedWarm.plan.tasks.empty(), "conditional shared runtime repeated work");
    write(source / "vix.toml", "format=2\n[project]\nname='producer'\n[[targets]]\nname='value'\nkind='static'\nsources=['value.cpp']\n");
#ifdef VIX_ENGINE_TEST_CROSS_COMPILER
    auto hostProvider = provider;
    hostProvider.insert(hostProvider.find("includes="), "artifact-role='host'\n");
    write(sdk / "vix.toml", hostProvider);
    write(root.path / "vix.toml", R"(format=2
[project]
name="host-import"
[[workspace.members]]
name="vendor"
path="sdk with spaces"
[[targets]]
name="codegen"
kind="executable"
host-tool=true
sources=["tool.cpp"]
[[targets.local-uses]]
member="vendor"
target="bridge"
visibility="private"
[[generators]]
name="header"
tool={host-target="codegen"}
arguments=["{output:0}"]
outputs=["generated.hpp"]
[[targets]]
name="app"
kind="static"
sources=["app.cpp"]
generated-includes=[{generator="header",visibility="private"}]
)");
    write(root.path / "tool.cpp", "#include <fstream>\n#include <value.hpp>\nint main(int n,char**v){if(n!=2)return 2;std::ofstream f(v[1]);f<<\"#define GENERATED \"<<value()<<'\\n';return f.good()?0:3;}\n");
    write(root.path / "app.cpp", "#include <generated.hpp>\nint answer(){return GENERATED;}\n");
    std::string quoted{"'"};
    for (const char ch : std::string_view{VIX_ENGINE_TEST_CROSS_COMPILER}) quoted += ch == '\'' ? "'\\''" : std::string(1, ch);
    quoted += '\'';
    write(root.path / "target-compiler", "#!/bin/sh\nexec " + quoted + " --target=x86_64-w64-windows-gnu \"$@\"\n");
    fs::permissions(root.path / "target-compiler", fs::perms::owner_all);
    request.target = "app"; request.compiler = (root.path / "target-compiler").string();
    request.host.compiler = VIX_ENGINE_TEST_COMPILER; request.targetTriple = "x86_64-w64-windows-gnu";
    request.controls.emit = std::vector{n::NativeArtifactKind::object};
    const auto build = [&] {
      auto result = engine.build(request); check(result);
      require(result.emittedArtifacts.size() == 1, "cross consumer object missing");
      const auto info = n::inspect_native_artifact(result.emittedArtifacts.front().path);
      require(info.valid() && info.machines.size() == 1 && info.machines.front().format == n::NativeObjectFormat::coff &&
          info.machines.front().architecture == n::NativeArchitecture::x86_64, "host import fixture did not produce x86-64 COFF");
      return result;
    };
    const auto initial = build();
    const auto initialContent = sha256_file(initial.emittedArtifacts.front().path);
    require(initialContent.has_value(), "cross object identity missing");
    const auto hostWarm = build();
    require(hostWarm.plan.tasks.empty() && hostWarm.preparation.execution.tasksRun == 0,
        "unchanged host import repeated target or generator work");
    for (const auto value : {42, 41})
    {
      write(source / "value.cpp", "int value(){return " + std::to_string(value) + ";}\n");
      fs::last_write_time(source / "value.cpp", sourceTime);
      fs::copy_file(archive(engine.build(producerRequest)), library, fs::copy_options::overwrite_existing);
      fs::last_write_time(library, libraryTime);
      const auto result = build();
      const auto content = sha256_file(result.emittedArtifacts.front().path);
      require(content.has_value() && (value == 41 ? content == initialContent : content != initialContent),
          "host imported archive change did not reach the generated target object");
    }
    write(sdk / "vix.toml", provider);
    const auto wrongRole = engine.build(request);
    require(!wrongRole.success() && wrongRole.diagnostic.find("target-role imported library") != std::string::npos,
        "host generator consumed a target-role conditional import");
#endif
  }
#endif
}
int main()
{
  try
  {
    model();
#if defined(VIX_ENGINE_TEST_COMPILER) && defined(__linux__)
    live();
#endif
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
