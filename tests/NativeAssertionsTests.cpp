#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/Process.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace n = vix::engine::native;
namespace
{
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        auto candidate = fs::temp_directory_path() / ("vix assertions " + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = candidate; return; }
      }
      throw std::runtime_error("cannot claim isolated assertion fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &file, std::string_view bytes)
  { std::ofstream output(file, std::ios::binary); output << bytes; require(output.good(), "cannot write assertion fixture"); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success()) { std::cerr << result.diagnostic << '\n'; for (const auto &task : result.execution.taskResults) std::cerr << task.output; }
    require(result.success(), "native assertions build failed");
  }
  const n::NativePlannedArtifact &artifact(const NativeBuildResult &result, std::string_view name)
  {
    const auto found = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(), [&](const auto &value) { return value.target == name; });
    require(found != result.plan.artifacts.end(), "assertion artifact missing"); return *found;
  }
  void run(const NativeBuildResult &result, int expected, std::string_view name = "app")
  {
    process::Command command; command.argv = {artifact(result, name).path.string()};
    const auto executed = process::execute(command);
    require(executed.started && executed.exitCode == expected, "actual C/C++ assertions do not match the selected contract");
  }
  bool compiled(const NativeBuildResult &result)
  { return std::any_of(result.plan.tasks.begin(), result.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }); }
  constexpr auto manifest = "format=2\n[project]\nname='assertions'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp','unit.c']\n";
}
int main()
{
  for (const auto *flag : {"true", "false"})
  {
    const auto parsed = n::parse_native_manifest_text(std::string{manifest} + "compile={private={assertions=" + flag + "}}");
    require(parsed.valid() && n::validate_native_project(*parsed.value).valid() &&
        parsed.value->targets.front().compileRequirements.front().options.assertions == (std::string_view{flag} == "true"), "typed assertion state was lost");
  }
  const auto invalid = n::parse_native_manifest_text(std::string{manifest} + "compile={private={assertions=1}}", "assertions.toml");
  require(!invalid.valid() && invalid.issues.front().fieldPath == "targets[0].compile.private.assertions" && invalid.issues.front().location,
      "invalid assertion type lost its field or source location");
  Root root;
  write(root.path / "main.cpp", "#include <cassert>\nextern \"C\" int c_assertions();int main(){int count=0;assert(++count==1);return count+c_assertions()==2?41:42;}\n");
  write(root.path / "unit.c", "#include <assert.h>\nint c_assertions(void){int count=0;assert(++count==1);return count;}\n");
  write(root.path / "neighbor.cpp", "#include <cassert>\nint main(){int count=0;assert(++count==1);return count==1?41:42;}\n");
  const auto neighboring = std::string{"[[targets]]\nname='neighbor'\nkind='executable'\nsources=['neighbor.cpp']\n"};
  const auto configure = [&](std::string_view requirements) { write(root.path / "vix.toml", std::string{manifest} + std::string{requirements} + neighboring); };
  NativeBuildRequest request; request.projectRoot = root.path; request.compiler = VIX_ENGINE_TEST_COMPILER;
  request.cCompiler = VIX_ENGINE_TEST_C_COMPILER; request.target = "app"; request.profile = "release"; request.jobs = 2;
  Engine engine;
  configure("compile={private={assertions=true}}\n");
  const auto enabled = engine.build(request); check(enabled); run(enabled, 41);
  require(enabled.plan.compileRequirements.at("app").assertions == true, "assertion requirement metadata missing");
  for (const auto &task : enabled.plan.tasks)
    if (task.kind == BuildTaskKind::Compile)
    {
      const auto enabledFlag = std::find(task.command.begin(), task.command.end(), "-UNDEBUG");
      const auto profileFlag = std::find(task.command.begin(), task.command.end(), "-DNDEBUG");
      require(enabledFlag != task.command.end() && profileFlag < enabledFlag, "profile flags overrode explicit C/C++ assertions");
    }
  const auto warm = engine.build(request); check(warm); require(warm.execution.tasksRun == 0, "unchanged assertion selection repeated build work");
  configure("compile={private={assertions=false}}\n"); const auto disabled = engine.build(request); check(disabled); run(disabled, 42);
  configure("compile={private={assertions=true}}\n"); const auto restored = engine.build(request); check(restored); run(restored, 41);
  require(!compiled(restored), "restoring a cached assertion configuration recompiled valid objects");
  request.target = "neighbor"; const auto unrelated = engine.build(request); check(unrelated); run(unrelated, 42, "neighbor");
  require(!unrelated.plan.compileRequirements.at("neighbor").assertions, "private assertion selection leaked to another target");
  request.target = "app"; request.profile = "debug";
  configure("compile={private={assertions=false}}\n"); const auto debugDisabled = engine.build(request); check(debugDisabled); run(debugDisabled, 42);
  configure("compile={private={assertions=true}}\n"); const auto debugEnabled = engine.build(request); check(debugEnabled); run(debugEnabled, 41);
  configure(""); const auto debugDefault = engine.build(request); check(debugDefault); run(debugDefault, 41);
  request.profile = "release"; const auto releaseDefault = engine.build(request); check(releaseDefault); run(releaseDefault, 42);
  const auto identity = sha256_file(root.path / "vix.toml");
  request.controls.compilerArguments = {"-UNDEBUG"}; const auto temporary = engine.build(request); check(temporary); run(temporary, 41);
  require(sha256_file(root.path / "vix.toml") == identity, "temporary assertion control modified the manifest");
  request.controls.compilerArguments.clear();
  for (const auto *uses : {"['enabled','disabled']", "['disabled','enabled']"})
  {
    configure(std::string{"uses={private="} + uses + "}\n" +
        "[[targets]]\nname='enabled'\nkind='interface'\ncompile={interface={assertions=true}}\n" +
        "[[targets]]\nname='disabled'\nkind='interface'\ncompile={interface={assertions=false}}\n");
    const auto conflict = engine.build(request);
    require(!conflict.success() && conflict.execution.tasksRun == 0 && conflict.diagnostic.find("assertions") != conflict.diagnostic.npos,
        "transitive assertion requirements depended on traversal order");
  }
  configure("uses={private=['enabled']}\n[[targets]]\nname='enabled'\nkind='interface'\ncompile={interface={assertions=true}}\n");
  const auto inherited = engine.build(request); check(inherited); run(inherited, 41);
  configure("compile={private={assertions=true}}\ndefinitions={private=['NDEBUG=0']}\n");
  const auto macroConflict = engine.build(request);
  require(!macroConflict.success() && macroConflict.execution.tasksRun == 0 && macroConflict.diagnostic.find("NDEBUG") != macroConflict.diagnostic.npos,
      "NDEBUG=0 was mistaken for enabling standard assertions");
  configure("compile={private={assertions=true}}\n");
  for (const auto &args : {std::vector<std::string>{"-DNDEBUG"}, {"-D", " NDEBUG =0 "}, {"-DNDEBUG()=0"}})
  {
    request.controls.compilerArguments = args; const auto conflict = engine.build(request);
    require(!conflict.success() && conflict.execution.tasksRun == 0 && conflict.diagnostic.find("assertions") != conflict.diagnostic.npos,
        "a raw NDEBUG spelling bypassed the declared assertion contract");
  }
  for (const auto &macro : {std::string{"-DNDEBUG$=0"}, std::string{"-DNDEBUG\xc3\xa9=0"}})
  {
    request.controls.compilerArguments = {macro}; const auto distinct = engine.build(request); check(distinct); run(distinct, 41);
  }
  request.controls.compilerArguments = {std::string{"-DNDEB"} + '\\' + '\n' + "UG=1"};
  const auto spliced = engine.build(request);
  require(!spliced.success() && spliced.execution.tasksRun == 0 && spliced.diagnostic.find("unsupported or untracked native compiler argument") != spliced.diagnostic.npos,
      "compiler-dependent line splicing bypassed the assertion argument contract");
  request.controls.compilerArguments = {"-DNDEBUG", "-UNDEBUG"}; const auto ordered = engine.build(request); check(ordered); run(ordered, 41);
  request.controls.compilerArguments.clear();

  Root sdk;
  write(sdk.path / "vix.toml", "format=2\n[project]\nname='local-sdk-provider'\n[[targets]]\nname='stub'\nkind='static'\nsources=['stub.cpp']\n");
  write(sdk.path / "stub.cpp", "int unused_sdk_function(){return 0;}\n");
  NativeBuildRequest provider; provider.jobs = 2; provider.projectRoot = sdk.path; provider.compiler = VIX_ENGINE_TEST_COMPILER;
  const auto produced = engine.build(provider); check(produced);
  const auto tools = n::native_toolchain_identity(root.path, VIX_ENGINE_TEST_COMPILER);
  require(tools.libstdcxxAbi == "0" || tools.libstdcxxAbi == "1", "fixture cannot establish its compiler ABI");
  configure("sdk={private=['Local']}\n");
  n::NativeSdkUsage usage; usage.prefix = sdk.path; usage.fingerprint = "explicit-local-sdk"; usage.libstdcxxAbi = tools.libstdcxxAbi;
  n::NativeSdkComponent component; component.name = "Local"; component.kind = "static"; component.library = artifact(produced, "stub").path;
  usage.components.emplace(component.name, component); request.usage = usage;
  const auto ordinarySdk = engine.build(request); check(ordinarySdk); run(ordinarySdk, 42);
  const auto otherAbi = tools.libstdcxxAbi == "1" ? "0" : "1";
  for (const auto &definition : {std::string{" _GLIBCXX_USE_CXX11_ABI = "} + otherAbi,
      std::string{"_GLIBCXX_USE_CXX11_ABI()="} + otherAbi})
  {
    request.controls.compilerArguments = {"-D", definition}; const auto conflict = engine.build(request);
    require(!conflict.success() && conflict.execution.tasksRun == 0 && conflict.diagnostic.find("libstdc++ ABI") != conflict.diagnostic.npos,
        "reserved SDK ABI identity was bypassed by a macro spelling");
  }
  request.controls.compilerArguments = {"-D_GLIBCXX_USE_CXX11_ABI$=0"}; const auto distinctAbi = engine.build(request); check(distinctAbi); run(distinctAbi, 42);
  request.controls.compilerArguments = {std::string{"-D_GLIBCXX_USE_CXX11_AB"} + '\\' + '\n' + "I=" + otherAbi};
  const auto splicedAbi = engine.build(request);
  require(!splicedAbi.success() && splicedAbi.execution.tasksRun == 0 && splicedAbi.diagnostic.find("unsupported or untracked native compiler argument") != splicedAbi.diagnostic.npos,
      "compiler-dependent macro-name splicing bypassed the ABI restriction");
  request.controls.compilerArguments = {"-U", " _GLIBCXX_USE_CXX11_ABI "}; const auto undefinedAbi = engine.build(request);
  require(!undefinedAbi.success() && undefinedAbi.execution.tasksRun == 0 && undefinedAbi.diagnostic.find("unsupported or untracked native compiler argument") != undefinedAbi.diagnostic.npos,
      "a whitespace-bearing undefinition bypassed the ABI control restriction");
}
