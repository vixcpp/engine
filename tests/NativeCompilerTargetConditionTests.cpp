#include <vix/engine/Engine.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/Process.hpp>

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

  void model()
  {
    const std::string declaration = R"(format=2
[project]
name="compiler-target-condition"
[[targets]]
name="provider"
kind="static"
[[targets.source-groups]]
sources=["provider.cpp"]
when={os=["wasi"],triple=["wasm32-wasip2"]}
[[targets.source-groups]]
sources=["provider.cpp"]
when={os=["wasi"],triple=["wasm32-wasip1"]}
[[targets]]
name="standard"
kind="interface"
[[targets.platform-requirements]]
when={os=["wasi"],triple=["wasm32-wasip2"]}
compile={interface={exceptions=false}}
)";
    const auto parsed = n::parse_native_manifest_text(declaration);
    require(parsed.valid() && n::validate_native_project(*parsed.value).valid(), "disjoint compiler target conditions rejected");
    const auto &provider = parsed.value->targets.front();
    const auto p2 = n::native_source_platform_from_compiler_target("wasm32-wasip2");
    require(p2.compilerTarget == "wasm32-wasip2", "compiler target spelling not retained");
    require(n::select_native_sources(provider, p2).sources == std::vector<std::string>{"provider.cpp"}, "Preview 2 provider not selected exactly once");
    const auto p1 = n::native_source_platform_from_compiler_target("wasm32-wasip1");
    require(n::select_native_sources(provider, p1).sources.size() == 1, "Preview 1 declaration was not independently selected");
    require(n::select_native_sources(provider, n::native_source_platform_from_compiler_target("wasm32-wasi")).sources.empty(), "unspecified WASI environment guessed");
    require(!n::select_native_sources(provider, {n::NativeOperatingSystem::wasi, n::NativeArchitecture::wasm32}).valid(), "unknown required triple was guessed");
    require(n::select_native_sources(provider, {n::NativeOperatingSystem::linux_, {}}).valid(), "known OS exclusion demanded unrelated facts");
    auto exact = provider;
    exact.sourceGroups.resize(1);
    exact.sourceGroups.front().compilerTargets = {"wasm32-wasip2"};
    require(n::select_native_sources(exact, n::native_source_platform_from_compiler_target("wasm32-unknown-wasip2")).sources.size() == 1,
        "declared/observed vendor aliases selected different provider sources");
    auto overlap = *parsed.value;
    overlap.targets.front().sourceGroups.back().compilerTargets.push_back("wasm32-wasip2");
    require(!n::validate_native_project(overlap).valid(), "overlapping compiler conditions accepted duplicate producers");
    auto invalid = provider;
    invalid.sourceGroups.front().compilerTargets = {"wasm32-wasip2", "wasm32-wasip2"};
    require(!n::select_native_sources(invalid, p2).valid(), "duplicate programmatic triples accepted");
    invalid.sourceGroups.front().compilerTargets = {"wasm32-wasip2", "wasm32-unknown-wasip2"};
    require(!n::select_native_sources(invalid, p2).valid(), "equivalent programmatic triples accepted as distinct alternatives");
    invalid.sourceGroups.front().compilerTargets.assign(17, "wasm32-wasip2");
    require(!n::select_native_sources(invalid, p2).valid(), "triple count limit ignored");
    for (const auto *value : {"[]", "['']", "['missing separator']", "['wasm32--wasip2']", "['wasm32-wasip2','wasm32-wasip2']",
        "['wasm32-wasip2','wasm32-unknown-wasip2']", "[42]"})
    {
      auto malformed = declaration;
      const auto begin = malformed.find("[\"wasm32-wasip2\"]");
      malformed.replace(begin, std::string_view{"[\"wasm32-wasip2\"]"}.size(), value);
      const auto rejected = n::parse_native_manifest_text(malformed);
      require(!rejected.valid() && rejected.issues.front().fieldPath.find("when.triple") != std::string::npos, "invalid triple lost its field diagnostic");
    }
    const auto &standard = parsed.value->targets.back();
    const auto selected = n::select_native_requirements(standard, p2);
    require(selected.valid() && selected.target->compileRequirements.size() == 1 && selected.target->compileRequirements.front().options.exceptions == false,
        "Preview 2 exception policy not selected");
    const auto other = n::select_native_requirements(standard, p1);
    require(other.valid() && other.target->compileRequirements.empty(), "Preview 2 policy leaked into Preview 1");
    auto compile = *parsed.value;
    compile.targets.resize(1);
    compile.targets.front().kind = n::TargetKind::executable;
    compile.targets.front().defaultBuild = false;
    n::TestRegistration registration;
    registration.name = "check"; registration.target = "provider"; registration.kind = n::NativeTestKind::compile_pass;
    compile.tests.push_back(registration);
    require(n::validate_native_project(compile).valid(), "disjoint triple-specific compile checks rejected");
    compile.targets.front().sourceGroups.back().compilerTargets.push_back("wasm32-wasip2");
    require(!n::validate_native_project(compile).valid(), "multi-source compile check admitted overlapping triples");

    const std::string android = R"(format=2
[project]
name="android-api-condition"
[[targets]]
name="provider"
kind="static"
[[targets.source-groups]]
sources=["provider.cpp"]
when={os=["android"],architecture=["aarch64","x86_64"],android-api-min=21}
[[targets.platform-requirements]]
when={os=["android"],android-api-min=21}
definitions={public=["PROVIDER_API_AVAILABLE=1"]}
)";
    const auto androidParsed = n::parse_native_manifest_text(android);
    require(androidParsed.valid() && n::validate_native_project(*androidParsed.value).valid(), "Android API condition rejected");
    const auto &androidTarget = androidParsed.value->targets.front();
    const auto api21 = n::native_source_platform_from_compiler_target("aarch64-linux-android21");
    require(api21.androidApi == 21 && n::select_native_sources(androidTarget, api21).sources.size() == 1, "Android API 21 provider not selected");
    require(n::select_native_sources(androidTarget, n::native_source_platform_from_compiler_target("aarch64-linux-android20")).sources.empty(), "Android API 20 admitted API-21 provider");
    require(n::select_native_sources(androidTarget, n::native_source_platform_from_compiler_target("x86_64-linux-android35")).sources.size() == 1, "newer Android API rejected");
    require(!n::select_native_sources(androidTarget, n::native_source_platform_from_compiler_target("aarch64-linux-android")).valid(), "unknown Android API guessed");
    require(n::native_source_platform_from_compiler_target("armv7a-linux-androideabi21").androidApi == 21, "ARM Android API suffix lost");
    require(n::select_native_requirements(androidTarget, api21).target->definitions.size() == 1, "Android API requirement not selected");
    const auto older = n::select_native_requirements(androidTarget, n::native_source_platform_from_compiler_target("aarch64-linux-android20"));
    require(older.valid() && older.target->definitions.empty(), "Android API requirement leaked into older context");
    for (const auto *value : {"0", "-1", "4294967296", "'21'", "true"})
    {
      auto malformed = android;
      malformed.replace(malformed.find("android-api-min=21"), std::string_view{"android-api-min=21"}.size(), std::string{"android-api-min="} + value);
      const auto rejected = n::parse_native_manifest_text(malformed);
      require(!rejected.valid() && rejected.issues.front().fieldPath.find("android-api-min") != std::string::npos, "invalid API constraint lost its field diagnostic");
    }
    auto wrongOs = android;
    wrongOs.replace(wrongOs.find("os=[\"android\"]"), std::string_view{"os=[\"android\"]"}.size(), "os=[\"linux\"]");
    require(!n::parse_native_manifest_text(wrongOs).valid(), "Android API constraint accepted for another OS");
    auto programmaticApi = androidTarget;
    programmaticApi.sourceGroups.front().minimumAndroidApi = 0;
    require(!n::select_native_sources(programmaticApi, api21).valid(), "zero programmatic API constraint accepted");

    n::NativeProject providers; providers.format = 2; providers.name = "provider-matrix";
    n::NativeTarget many; many.name = "many"; many.kind = n::TargetKind::static_library;
    for (unsigned index = 0; index < 64; ++index)
    {
      n::NativeTarget::SourceGroup group;
      group.compilerTargets = {"x86_64-linux-gnu" + std::to_string(index)};
      for (unsigned file = 0; file < 128; ++file) group.sources.push_back("source" + std::to_string(file) + ".cpp");
      many.sourceGroups.push_back(std::move(group));
    }
    providers.targets.push_back(std::move(many));
    require(n::validate_native_project(providers).valid(), "large disjoint provider matrix rejected");
    providers.targets.front().sourceGroups.back().compilerTargets = providers.targets.front().sourceGroups.front().compilerTargets;
    require(!n::validate_native_project(providers).valid(), "large provider matrix failed to detect overlapping producers");
  }

#if defined(VIX_ENGINE_TEST_COMPILER) && defined(__linux__)
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        auto candidate = fs::temp_directory_path() / ("vix compiler condition " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim compiler condition fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &file, std::string_view value)
  { fs::create_directories(file.parent_path()); std::ofstream out(file, std::ios::binary); out << value; require(out.good(), "fixture write failed"); }
  void live()
  {
    Root root;
    const auto tools = n::native_toolchain_identity(root.path, VIX_ENGINE_TEST_COMPILER);
    require(n::native_host_toolchain_compatible(tools), "local compiler facts unavailable");
    write(root.path / "vix.toml", "format=2\n[project]\nname=\"workspace\"\n[[workspace.members]]\nname=\"core\"\npath=\"core\"\n"
        "[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\n"
        "[[targets.local-uses]]\nmember=\"core\"\ntarget=\"core\"\nvisibility=\"private\"\n");
    write(root.path / "core/vix.toml", "format=2\n[project]\nname=\"core\"\n[[targets]]\nname=\"core\"\nkind=\"static\"\n"
        "[[targets.source-groups]]\nsources=[\"value.cpp\"]\nwhen={triple=[\"" + tools.compilerTarget + "\"]}\n"
        "[[targets.source-groups]]\nsources=[\"unavailable-preview2.cpp\"]\nwhen={os=[\"wasi\"],triple=[\"wasm32-wasip2\"]}\n");
    write(root.path / "core/value.cpp", "int value(){return 41;}\n");
    write(root.path / "main.cpp", "int value(); int main(){return value();}\n");
    NativeBuildRequest request; request.projectRoot = root.path; request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release"; request.jobs = 1;
    const auto unknown = Engine{}.build(request);
    require(!unknown.success() && unknown.diagnostic.find("compiler target/API facts") != std::string::npos, "missing compiler-target context did not fail explicitly");
    // A conventional vendor alias is accepted by toolchain identity validation;
    // source-path loading and final planning must select the same provider.
    const auto native = n::native_source_platform_from_compiler_target(tools.compilerTarget);
    require(native.operatingSystem == n::NativeOperatingSystem::linux_, "live fixture requires its registered Linux toolchain");
    const auto separator = tools.compilerTarget.find('-');
    const auto remaining = tools.compilerTarget.substr(separator + 1);
    const auto end = remaining.find('-');
    const auto vendor = remaining.substr(0, end);
    request.targetTriple = (vendor == "unknown" || vendor == "pc" || vendor == "none") ?
        tools.compilerTarget.substr(0, separator + 1) + remaining.substr(end + 1) :
        tools.compilerTarget.substr(0, separator + 1) + "unknown-" + remaining;
    require(n::native_compiler_targets_equivalent(*request.targetTriple, tools.compilerTarget), "fixture vendor spelling is not a toolchain alias");
    Engine engine;
    const auto check = [&](const NativeBuildResult &built, int expected) {
      if (!built.success()) std::cerr << built.diagnostic << '\n';
      require(built.success(), "explicit triple workspace build failed");
      const auto executable = std::find_if(built.plan.artifacts.begin(), built.plan.artifacts.end(), [](const auto &artifact) { return artifact.target == "app"; });
      require(executable != built.plan.artifacts.end(), "workspace executable missing");
      process::Command command; command.argv = {executable->path.string()};
      const auto result = process::execute(command);
      require(result.started && result.exitCode == expected, "conditional archive or consumer retained stale bytes");
    };
    check(engine.build(request), 41);
    const auto time = fs::last_write_time(root.path / "core/value.cpp");
    for (const auto value : {42, 41})
    {
      write(root.path / "core/value.cpp", "int value(){return " + std::to_string(value) + ";}\n");
      fs::last_write_time(root.path / "core/value.cpp", time);
      const auto built = engine.build(request); check(built, value);
      if (value == 41) require(std::none_of(built.plan.tasks.begin(), built.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }),
          "restoring an already cached conditional object recompiled it");
    }
    const auto warm = engine.build(request); check(warm, 41);
    require(warm.plan.tasks.empty(), "unchanged compiler-target workspace did unnecessary work");
    fs::remove(root.path / "core/value.cpp");
    const auto missing = engine.build(request);
    require(!missing.success() && missing.diagnostic.find("source file does not exist") != std::string::npos, "selected missing input accepted");

    auto geometry = *n::parse_native_manifest_file(root.path / "core/vix.toml").value;
    require(n::validate_native_build_paths(geometry, root.path / "core", &native,
        n::ConditionalInputAvailability::deferred_to_native_plan).valid(), "deferred source availability rejected metadata");
    geometry.targets.front().sourceGroups.front().sources = {"../outside.cpp"};
    require(!n::validate_native_build_paths(geometry, root.path / "core", &native,
        n::ConditionalInputAvailability::deferred_to_native_plan).valid(), "deferred availability bypassed source containment");
    Root outside;
    write(outside.path / "outside.cpp", "int outside;\n");
    fs::create_directory_symlink(outside.path, root.path / "core/escape");
    geometry.targets.front().sourceGroups.front().sources = {"escape/outside.cpp"};
    require(!n::validate_native_build_paths(geometry, root.path / "core", &native,
        n::ConditionalInputAvailability::deferred_to_native_plan).valid(), "deferred availability followed an escaping source symlink");
  }
#ifdef VIX_ENGINE_TEST_CROSS_COMPILER
  void host_role()
  {
    Root root;
    write(root.path / "vix.toml", R"(format=2
[project]
name="host-role-regression"
[[targets]]
name="helper"
kind="static"
[[targets.source-groups]]
sources=["helper.cpp"]
when={os=["linux"]}
[[targets.source-groups]]
sources=["missing-target-helper.cpp"]
when={os=["windows"]}
[[targets]]
name="codegen"
kind="executable"
host-tool=true
sources=["tool.cpp"]
uses={private=["helper"]}
[[generators]]
name="header"
tool={host-target="codegen"}
arguments=["{output:0}"]
inputs=[]
outputs=["generated.hpp"]
[[targets]]
name="app"
kind="static"
sources=["app.cpp"]
generated-includes=[{generator="header",visibility="private"}]
)");
    write(root.path / "helper.cpp", "int answer(){return 41;}\n");
    write(root.path / "tool.cpp", "#include <fstream>\nint answer();int main(int n,char**v){if(n!=2)return 2;std::ofstream f(v[1]);f<<\"#define GENERATED \"<<answer()<<'\\n';return f.good()?0:3;}\n");
    write(root.path / "app.cpp", "#include <generated.hpp>\nint value(){return GENERATED;}\n");
    std::string quoted{"'"};
    for (const char ch : std::string_view{VIX_ENGINE_TEST_CROSS_COMPILER}) quoted += ch == '\'' ? "'\\''" : std::string(1, ch);
    quoted += '\'';
    write(root.path / "target-compiler", "#!/bin/sh\nexec " + quoted + " --target=x86_64-w64-windows-gnu \"$@\"\n");
    fs::permissions(root.path / "target-compiler", fs::perms::owner_all);
    NativeBuildRequest request; request.projectRoot = root.path; request.target = "app";
    request.compiler = (root.path / "target-compiler").string(); request.host.compiler = VIX_ENGINE_TEST_COMPILER;
    request.profile = "release"; request.jobs = 1; request.targetTriple = "x86_64-w64-windows-gnu";
    request.controls.emit = std::vector{n::NativeArtifactKind::object};
    Engine engine;
    const auto build = [&] {
      auto result = engine.build(request);
      if (!result.success()) std::cerr << result.diagnostic << '\n';
      require(result.success(), "host dependency selected target-platform sources");
      require(result.emittedArtifacts.size() == 1, "cross object emission missing");
      const auto info = n::inspect_native_artifact(result.emittedArtifacts.front().path);
      require(info.valid() && info.machines.size() == 1 && info.machines.front().format == n::NativeObjectFormat::coff &&
          info.machines.front().architecture == n::NativeArchitecture::x86_64, "cross fixture did not produce actual x86-64 COFF");
      return result;
    };
    const auto initial = build();
    const auto object = initial.emittedArtifacts.front().path;
    const auto oldContent = sha256_file(object);
    require(oldContent.has_value(), "cross object content unavailable");
    const auto oldTime = fs::last_write_time(object);
    require(build().plan.tasks.empty() && fs::last_write_time(object) == oldTime, "host/cross warm build performed unnecessary work");
    const auto sourceTime = fs::last_write_time(root.path / "helper.cpp");
    write(root.path / "helper.cpp", "int answer(){return 42;}\n");
    fs::last_write_time(root.path / "helper.cpp", sourceTime);
    (void)build();
    require(sha256_file(object) != oldContent, "host dependency change did not reach the cross object");
    write(root.path / "helper.cpp", "int answer(){return 41;}\n");
    fs::last_write_time(root.path / "helper.cpp", sourceTime);
    (void)build();
    require(sha256_file(object) == oldContent, "restored host dependency did not restore the cross object content");
    const auto hostTools = n::native_toolchain_identity(root.path, VIX_ENGINE_TEST_COMPILER);
    request.host.targetTriple = hostTools.compilerTarget;
    require(build().plan.tasks.empty(), "equivalent observed host assertion invalidated the build");
    std::ifstream manifestInput(root.path / "vix.toml", std::ios::binary);
    std::string manifest{std::istreambuf_iterator<char>{manifestInput}, {}};
    manifestInput.close();
    const std::string condition = "when={os=[\"linux\"]}";
    const auto position = manifest.find(condition);
    require(position != std::string::npos, "host condition fixture is missing");
    manifest.replace(position, condition.size(), "when={os=[\"linux\"],triple=[\"" + hostTools.compilerTarget + "\"]}");
    write(root.path / "vix.toml", manifest);
    (void)build();
    require(build().plan.tasks.empty(), "host triple source predicate prevented warm reuse");
    request.host.targetTriple.reset();
    const auto unknown = engine.build(request);
    require(!unknown.success() && unknown.diagnostic.find("compiler target/API facts") != std::string::npos,
        "host compiler-target source condition guessed missing declared facts");
    request.host.targetTriple = "x86_64-w64-windows-gnu";
    const auto incompatible = engine.build(request);
    require(!incompatible.success() && incompatible.diagnostic.find("host targetTriple") != std::string::npos,
        "foreign host assertion was accepted");
    request.host.targetTriple = hostTools.compilerTarget;
    fs::remove(root.path / "helper.cpp");
    const auto missing = engine.build(request);
    require(!missing.success() && missing.diagnostic.find("source file does not exist") != std::string::npos,
        "deferred host dependency availability was never checked");
  }
#endif
#endif
}
int main()
{
  try
  {
    model();
#if defined(VIX_ENGINE_TEST_COMPILER) && defined(__linux__)
    live();
#ifdef VIX_ENGINE_TEST_CROSS_COMPILER
    host_role();
#endif
#endif
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
