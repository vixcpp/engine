#include <vix/engine/Engine.hpp>
#include "../src/NativeCompileRequirements.hpp"
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <vix/engine/Process.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
namespace fs = std::filesystem;
namespace n = vix::engine::native;
using namespace vix::engine;
namespace
{
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
  constexpr auto prefix = "format=2\n[project]\nname=\"compile-contract\"\n[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\n";
  void manifest_contract()
  {
    const auto parsed = n::parse_native_manifest_text(std::string{prefix} +
        "compile={private={exceptions=false,rtti=true,pic=false,warnings=\"strict\",warnings-as-errors=false}}\n");
    require(parsed.valid() && n::validate_native_project(*parsed.value).valid(), "typed compile options were rejected");
    const auto &options = parsed.value->targets.front().compileRequirements.front().options;
    require(options.exceptions == false && options.rtti == true && options.pic == false &&
        options.warnings == n::NativeWarningMode::strict && options.warningsAsErrors == false, "false compile options were lost");
    for (const auto &[suffix, code, path] : {
        std::tuple{"compile=1", n::ParseErrorCode::wrong_type, "targets[0].compile"},
        std::tuple{"compile={private=[]}", n::ParseErrorCode::wrong_type, "targets[0].compile.private"},
        std::tuple{"compile={private={exceptions=1}}", n::ParseErrorCode::wrong_type, "targets[0].compile.private.exceptions"},
        std::tuple{"compile={private={rtti=\"false\"}}", n::ParseErrorCode::wrong_type, "targets[0].compile.private.rtti"},
        std::tuple{"compile={private={warnings=\"all\"}}", n::ParseErrorCode::invalid_value, "targets[0].compile.private.warnings"},
        std::tuple{"compile={private={warnings-as-errors=0}}", n::ParseErrorCode::wrong_type, "targets[0].compile.private.warnings-as-errors"},
        std::tuple{"compile={private={unknown=true}}", n::ParseErrorCode::unknown_field, "targets[0].compile.private.unknown"},
        std::tuple{"compile={unknown={}}", n::ParseErrorCode::unknown_field, "targets[0].compile.unknown"}})
    {
      const auto invalid = n::parse_native_manifest_text(std::string{prefix} + suffix, "compile.toml");
      require(!invalid.valid() && !invalid.issues.empty(), "malformed compile options were accepted");
      const auto &issue = invalid.issues.front();
      require(issue.code == code && issue.fieldPath == path && issue.location && issue.location->source == "compile.toml",
          "compile option diagnostic lost its field/type/location");
    }
    for (const auto runtime : {n::NativeMsvcRuntime::dynamic, n::NativeMsvcRuntime::dynamic_debug,
        n::NativeMsvcRuntime::static_, n::NativeMsvcRuntime::static_debug})
    {
      const auto crt = n::parse_native_manifest_text(std::string{prefix} +
          "compile={private={msvc-runtime='" + std::string{n::to_string(runtime)} + "'}}");
      require(crt.valid() && n::validate_native_project(*crt.value).valid() &&
          crt.value->targets.front().compileRequirements.front().options.msvcRuntime == runtime,
          "manifest rejected an exact typed CRT requirement");
      auto library = *crt.value;
      library.targets.front().kind = n::TargetKind::static_library;
      library.targets.front().compileRequirements.front().visibility = n::UsageVisibility::public_;
      require(n::validate_native_project(library).valid(), "public library CRT requirement was rejected");
      library.targets.front().kind = n::TargetKind::interface_library;
      library.targets.front().sources.clear();
      library.targets.front().compileRequirements.front().visibility = n::UsageVisibility::interface_;
      require(n::validate_native_project(library).valid(), "interface CRT requirement was rejected");
      n::NativeCompileOptions inherited, requested;
      requested.msvcRuntime = runtime;
      require(!n::detail::merge_compile_options(requested, inherited, false) && inherited.msvcRuntime == runtime,
          "C compilation lost its inherited CRT constraint");
      requested.msvcRuntime = runtime == n::NativeMsvcRuntime::dynamic ? n::NativeMsvcRuntime::static_ : n::NativeMsvcRuntime::dynamic;
      require(n::detail::merge_compile_options(requested, inherited, true) == "msvc-runtime",
          "conflicting transitive CRT requirements depended on traversal order");
    }
    for (const auto &[value, code] : {std::pair{"true", n::ParseErrorCode::wrong_type},
        std::pair{"'auto'", n::ParseErrorCode::invalid_value}, std::pair{"''", n::ParseErrorCode::invalid_value}})
    {
      const auto invalid = n::parse_native_manifest_text(std::string{prefix} + "compile={private={msvc-runtime=" + value + "}}");
      require(!invalid.valid() && invalid.issues.front().code == code &&
          invalid.issues.front().fieldPath == "targets[0].compile.private.msvc-runtime", "CRT diagnostic lost its field or type");
    }
    {
      auto invalid = *parsed.value;
      invalid.targets.front().compileRequirements.front().options.msvcRuntime = static_cast<n::NativeMsvcRuntime>(999);
      require(!n::validate_native_project(invalid).valid(), "invalid programmatic CRT requirement was accepted");
    }
    auto legacy = std::string{prefix}; legacy.replace(legacy.find("format=2"), 8, "format=1");
    const auto old = n::parse_native_manifest_text(legacy + "compile={private={exceptions=false}}");
    require(!old.valid() && old.issues.front().code == n::ParseErrorCode::unknown_field, "legacy format accepted new compile fields");
    auto model = *parsed.value;
    model.targets.front().kind = n::TargetKind::interface_library;
    model.targets.front().sources.clear();
    model.targets.front().compileRequirements.front().visibility = n::UsageVisibility::interface_;
    require(n::validate_native_project(model).valid(), "interface build policy was rejected");
    model = *parsed.value;
    auto duplicate = model.targets.front().compileRequirements.front(); duplicate.options.rtti = false;
    model.targets.front().compileRequirements.push_back(duplicate);
    require(!n::validate_native_project(model).valid(), "contradictory compile scope was accepted");
    model = *parsed.value; model.targets.front().compileRequirements.front().options.warnings = static_cast<n::NativeWarningMode>(1000);
    require(!n::validate_native_project(model).valid(), "unknown warning enum was accepted");
  }
#ifdef VIX_ENGINE_TEST_COMPILER
  struct TempRoot
  {
    fs::path path;
    TempRoot()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix-native-compile-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = candidate; return; }
      }
      throw std::runtime_error("cannot create isolated compile options fixture");
    }
    TempRoot(const TempRoot &) = delete;
    TempRoot &operator=(const TempRoot &) = delete;
    ~TempRoot() { std::error_code error; fs::remove_all(path, error); }
  };
  void write(const fs::path &path, std::string_view text)
  { fs::create_directories(path.parent_path()); std::ofstream out(path, std::ios::binary); out << text; require(out.good(), "fixture write failed"); }
  void check(const NativeBuildResult &built)
  {
    if (!built.success())
    { std::cerr << built.diagnostic << '\n'; for (const auto &task : built.execution.taskResults) std::cerr << task.output; }
    require(built.success(), "native compile requirement build failed");
  }
  void run(const NativeBuildResult &built, std::string_view name, std::string_view expected = {})
  {
    const auto found = std::find_if(built.plan.artifacts.begin(), built.plan.artifacts.end(),
        [&](const auto &artifact) { return artifact.target == name; });
    require(found != built.plan.artifacts.end(), "missing native artifact");
    process::Command command; command.argv = {found->path.string()};
    const auto result = process::execute(command);
    require(result.success() && result.output == expected, "program did not use its declared compilation settings");
  }
  void scoped_flags(const fs::path &root)
  {
    write(root / "vix.toml", R"(format=2
[project]
name="scoped-compile"
[[targets]]
name="abi"
kind="interface"
compile={interface={exceptions=false,rtti=false,pic=true}}
[[targets]]
name="strict-policy"
kind="interface"
compile={interface={warnings="strict",warnings-as-errors=true}}
[[targets]]
name="lenient-policy"
kind="interface"
compile={interface={warnings="omit",warnings-as-errors=false}}
[[targets]]
name="hidden"
kind="static"
sources=["hidden.cpp"]
uses={private=["strict-policy"]}
compile={private={exceptions=false,rtti=false}}
[[targets]]
name="carrier"
kind="static"
sources=["carrier.cpp"]
uses={interface=["abi"]}
[[targets]]
name="consumer"
kind="executable"
sources=["consumer.cpp","part.c"]
uses={private=["carrier","lenient-policy"]}
compile={private={warnings="strict",warnings-as-errors=true}}
[[targets]]
name="private-consumer"
kind="executable"
sources=["private.cpp"]
uses={private=["hidden"]}
)");
    const std::string disabled = "#if defined(__EXCEPTIONS) || defined(__GXX_RTTI)\n#error consumer-only C++ modes were lost\n#endif\n";
    const std::string enabled = "#if !defined(__EXCEPTIONS) || !defined(__GXX_RTTI)\n#error private or interface-only modes leaked\n#endif\n";
    write(root / "hidden.cpp", disabled + "int hidden(){return 41;}\n");
    write(root / "carrier.cpp", enabled + "int carrier(){return 42;}\n");
    write(root / "consumer.cpp", disabled + "#ifndef __PIC__\n#error public PIC requirement was lost\n#endif\nint carrier();extern \"C\" int part(void);int main(){return carrier()+part()!=42;}\n");
    write(root / "part.c", "int part(void);int part(void){return 0;}\n");
    write(root / "private.cpp", enabled + "int hidden();int main(){return hidden()!=41;}\n");
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER;
    request.cCompiler = VIX_ENGINE_TEST_C_COMPILER; request.profile = "release"; request.jobs = 2;
    const auto built = Engine{}.build(request); check(built); run(built, "consumer"); run(built, "private-consumer");
    require(built.plan.compileRequirements.at("consumer").exceptions == false &&
        !built.plan.compileRequirements.at("carrier").exceptions, "structured compilation requirements disagree with scopes");
    require(built.plan.compileRequirements.at("hidden").warnings == n::NativeWarningMode::strict &&
        built.plan.compileRequirements.at("hidden").warningsAsErrors == true, "interface build policy was lost");
    require(built.plan.compileRequirements.at("consumer").warnings == n::NativeWarningMode::strict &&
        built.plan.compileRequirements.at("consumer").warningsAsErrors == true, "explicit owner policy lost priority");
    require(!built.plan.compileRequirements.at("private-consumer").warningsAsErrors, "private warning policy leaked to consumers");
    for (const auto &task : built.plan.tasks)
      if (task.kind == BuildTaskKind::Compile && task.command.front() == built.plan.cCompiler)
        for (const auto *option : {"-fexceptions", "-fno-exceptions", "-frtti", "-fno-rtti", "-Wnon-virtual-dtor", "-Woverloaded-virtual"})
          require(std::find(task.command.begin(), task.command.end(), option) == task.command.end(), "C++ compiler option leaked into C compilation");
    const auto warm = Engine{}.build(request); check(warm); require(warm.plan.tasks.empty(), "unchanged compile requirements started work");
    require(warm.plan.compileRequirements.at("consumer").exceptions == false, "cache-only plan lost compile requirements");
    require(warm.plan.compileRequirements == built.plan.compileRequirements, "cache-only plan changed compile policy");
  }
  void cache_and_conflict(const fs::path &root)
  {
    write(root / "main.cpp", "#include <cstdio>\nint main(){\n#ifdef __EXCEPTIONS\nstd::puts(\"on\");\n#else\nstd::puts(\"off\");\n#endif\n}\n");
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release";
    unsigned step = 0;
    for (const bool enabled : {false, true, false, true})
    {
      write(root / "vix.toml", std::string{prefix} + "compile={private={exceptions=" + (enabled ? "true" : "false") + "}}\n");
      const auto built = Engine{}.build(request); check(built); run(built, "app", enabled ? "on\n" : "off\n");
      const auto compiles = std::count_if(built.plan.tasks.begin(), built.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; });
      const auto links = std::count_if(built.plan.tasks.begin(), built.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Link; });
      require(compiles == (step < 2 ? 1 : 0) && links == 1, "compile option transition reused obsolete artifacts or missed the object cache");
      const auto warm = Engine{}.build(request); check(warm); require(warm.plan.tasks.empty(), "warm build started work"); ++step;
    }
    const auto artifact = Engine{}.build(request).plan.artifacts.front().path;
    const auto original = ObjectCache::file_content_identity(artifact); require(original.has_value(), "cannot observe successful artifact");
    for (const auto *uses : {"[\"off\",\"on\"]", "[\"on\",\"off\"]"})
    {
      write(root / "vix.toml", std::string{prefix} + "uses={private=" + uses + "}\n" +
          "[[targets]]\nname=\"off\"\nkind=\"interface\"\ncompile={interface={exceptions=false}}\n" +
          "[[targets]]\nname=\"on\"\nkind=\"interface\"\ncompile={interface={exceptions=true}}\n");
      const auto invalid = Engine{}.build(request);
      require(!invalid.success() && invalid.diagnostic.find("incompatible native compile requirement 'exceptions'") != std::string::npos &&
          invalid.execution.taskResults.empty(), "conflicting compile requirements did not fail before execution");
      require(ObjectCache::file_content_identity(artifact) == original, "failed requirement resolution changed a valid artifact");
    }
    write(root / "vix.toml", prefix); const auto recovered = Engine{}.build(request); check(recovered); run(recovered, "app", "on\n");
  }
  void warning_policy(const fs::path &root)
  {
    write(root / "main.cpp", "int main(){int unused=42;return 0;}\n");
    write(root / "vix.toml", std::string{prefix} + "compile={private={warnings-as-errors=true}}\n");
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER;
    const auto rejected = Engine{}.build(request);
    require(!rejected.success() && std::any_of(rejected.execution.taskResults.begin(), rejected.execution.taskResults.end(), [](const auto &task) {
      return task.output.find("unused") != std::string::npos && task.exitCode != 0;
    }), "warning-as-error did not preserve compiler failure evidence");
    write(root / "vix.toml", std::string{prefix} + "compile={private={warnings-as-errors=false}}\n");
    const auto accepted = Engine{}.build(request); check(accepted); run(accepted, "app");
    require(std::any_of(accepted.execution.diagnostics.begin(), accepted.execution.diagnostics.end(), [](const auto &diagnostic) {
      return diagnostic.severity == vix::diagnostics::Severity::warning;
    }), "nonfatal compiler warning was lost");
    write(root / "vix.toml", std::string{prefix} + "compile={private={warnings=\"omit\",warnings-as-errors=true}}\n");
    const auto omitted = Engine{}.build(request); check(omitted); run(omitted, "app");
    for (const auto &task : omitted.plan.tasks)
      if (task.kind == BuildTaskKind::Compile)
        require(std::find(task.command.begin(), task.command.end(), "-Wall") == task.command.end(), "omit still injects default warnings");
    write(root / "main.cpp", "int function(int unused){return 0;}int main(){return function(41);}\n");
    write(root / "vix.toml", std::string{prefix} + "compile={private={warnings-as-errors=true}}\n");
    const auto practical = Engine{}.build(request); check(practical); run(practical, "app");
    write(root / "vix.toml", std::string{prefix} + "compile={private={warnings=\"strict\",warnings-as-errors=true}}\n");
    const auto strict = Engine{}.build(request);
    require(!strict.success() && std::any_of(strict.execution.taskResults.begin(), strict.execution.taskResults.end(), [](const auto &task) {
      return task.output.find("unused parameter") != std::string::npos && task.exitCode != 0;
    }), "strict warning policy did not enable its additional categories");
    const auto policies = "[[targets]]\nname=\"strict\"\nkind=\"interface\"\ncompile={interface={warnings=\"strict\",warnings-as-errors=true}}\n"
        "[[targets]]\nname=\"lenient\"\nkind=\"interface\"\ncompile={interface={warnings=\"omit\",warnings-as-errors=false}}\n";
    for (const auto *uses : {"[\"strict\",\"lenient\"]", "[\"lenient\",\"strict\"]"})
    {
      write(root / "vix.toml", std::string{prefix} + "uses={private=" + uses + "}\n" + policies);
      const auto inherited = Engine{}.build(request);
      require(!inherited.success() && std::any_of(inherited.execution.taskResults.begin(), inherited.execution.taskResults.end(), [](const auto &task) {
        return task.exitCode != 0 && task.output.find("unused parameter") != std::string::npos;
      }), "inherited policy depends on traversal order");
    }
    write(root / "vix.toml", std::string{prefix} + "uses={private=[\"strict\",\"lenient\"]}\n"
        "compile={private={warnings=\"omit\",warnings-as-errors=false}}\n" + policies);
    const auto overridden = Engine{}.build(request); check(overridden); run(overridden, "app");
    require(overridden.plan.compileRequirements.at("app").warningsAsErrors == false &&
        overridden.plan.compileRequirements.at("app").warnings == n::NativeWarningMode::omit, "consumer could not override inherited warning policy");
  }
  void sdk_constraints(const fs::path &root)
  {
    write(root / "vix.toml", std::string{prefix} + "sdk={private=[\"Foreign\"]}\ncompile={private={exceptions=false,rtti=false}}\n");
    write(root / "main.cpp", "#if defined(__EXCEPTIONS) || defined(__GXX_RTTI)\n#error incompatible SDK C++ mode\n#endif\nint main(){return 0;}\n");
    n::NativeSdkUsage usage; usage.prefix = root; usage.fingerprint = "explicit-local-sdk";
    n::NativeSdkComponent component; component.name = "Foreign"; component.kind = "interface";
    usage.components.emplace(component.name, component);
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER;
    for (const auto *flag : {"-fexceptions", "-frtti"})
    {
      usage.components.at("Foreign").compileOptions = {flag}; request.usage = usage;
      const auto invalid = Engine{}.build(request);
      require(!invalid.success() && invalid.diagnostic.find("incompatible SDK compile requirement") != std::string::npos &&
          invalid.execution.taskResults.empty(), "SDK options silently overrode native C++ constraints");
    }
    usage.components.at("Foreign").compileOptions = {"-fno-exceptions", "-fno-rtti"}; request.usage = usage;
    const auto built = Engine{}.build(request); check(built); run(built, "app");
    const auto warm = Engine{}.build(request); check(warm); require(warm.plan.tasks.empty(), "compatible SDK requirements started warm work");
    for (const auto *flag : {"@response.rsp", "-Iexternal", "-DVALUE=42", "-fplugin=external.so", "-Wp,@response", "-specs=external.specs", "-O0"})
    {
      usage.components.at("Foreign").compileOptions = {flag}; request.usage = usage;
      const auto invalid = Engine{}.build(request);
      require(!invalid.success() && invalid.diagnostic.find("unsupported or untracked SDK compile option") != std::string::npos &&
          invalid.execution.taskResults.empty(), "unobserved SDK compiler inputs bypassed compile receipts");
    }
  }
#endif
}
int main()
{
  manifest_contract();
#ifdef VIX_ENGINE_TEST_COMPILER
  TempRoot root;
  scoped_flags(root.path / "scoped");
  cache_and_conflict(root.path / "cache");
  warning_policy(root.path / "warnings");
  sdk_constraints(root.path / "sdk");
#endif
}
