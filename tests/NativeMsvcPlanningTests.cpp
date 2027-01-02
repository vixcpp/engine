#include "NativeQualificationTools.hpp"
#ifndef VIX_ENGINE_TEST_CLANG
#define VIX_ENGINE_TEST_CLANG ""
#endif
#ifndef VIX_ENGINE_TEST_LLD_LINK
#define VIX_ENGINE_TEST_LLD_LINK ""
#endif
#ifndef VIX_ENGINE_TEST_LLVM_LIB
#define VIX_ENGINE_TEST_LLVM_LIB ""
#endif
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeLinkInputs.hpp>
#include <vix/engine/NativeBuildLock.hpp>
#include <vix/engine/ExecutableLookup.hpp>
#include "../src/MsvcCompilerProbe.hpp"
#include "../src/CompilerToolQueryDirectory.hpp"
#include "Utf8TestMain.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace d = n::detail;
using namespace vix::engine;
namespace
{
  const std::string configuredClangCompiler = vix::engine::testing::configured_tool("VIX_ENGINE_TEST_CLANG", VIX_ENGINE_TEST_CLANG);
  const std::string configuredLldLink = vix::engine::testing::configured_tool("VIX_ENGINE_TEST_LLD_LINK", VIX_ENGINE_TEST_LLD_LINK);
  const std::string configuredLlvmLib = vix::engine::testing::configured_tool("VIX_ENGINE_TEST_LLVM_LIB", VIX_ENGINE_TEST_LLVM_LIB);
  unsigned checks = 0;
  void require(bool value, const std::string &message) { ++checks; if (!value) throw std::runtime_error(message); }
  std::string text(const fs::path &path) { const auto u = path.u8string(); return {u.begin(), u.end()}; }
  fs::path path(std::string_view value) { return fs::path{std::u8string{value.begin(), value.end()}}; }
  void write(const fs::path &file, std::string_view value)
  { std::ofstream f(file, std::ios::binary); f << value; f.close(); require(f.good(), "cannot write fixture"); }
  std::string read(const fs::path &file) { std::ifstream f(file, std::ios::binary); return {std::istreambuf_iterator<char>{f}, {}}; }
  // Test-only dependency-report adapter. Compilation itself uses the installed
  // Clang CL dialect and LINK uses lld-link. This is a Linux cross-build test,
  // not a claim that MSVC or a Windows SDK has been executed.
  int compile(int argc, char **argv)
  {
    process::Command command;
    command.argv = {configuredClangCompiler, "--driver-mode=cl", "/Zl", "/clang:--target=x86_64-pc-windows-msvc"};
    fs::path report, source;
    for (int i = 1; i < argc; ++i)
    {
      const std::string argument{argv[i]};
      if (argument == "/sourceDependencies" && i + 1 < argc) report = path(argv[++i]);
      else { command.argv.push_back(argument); source = path(argument); }
    }
    const auto result = process::observe(command);
    std::cout << result.stdoutEvidence; std::cerr << result.stderrEvidence;
    if (!result.started || result.exitCode != 0 || !result.errorMessage.empty()) return result.exitCode == 0 ? 1 : result.exitCode;
    nlohmann::json includes = nlohmann::json::array();
    if (read(source).find("\"value.h\"") != std::string::npos) includes.push_back(text(source.parent_path() / "value.h"));
    if (!report.empty()) write(report, nlohmann::json{{"Version", "1.2"}, {"Data", {{"Source", text(source)}, {"Includes", includes}}}}.dump());
    return 0;
  }
}
int engine_test_main(int argc, char **argv)
{
  if (!vix::engine::testing::has_tool_configuration({
      {"VIX_ENGINE_TEST_CLANG", configuredClangCompiler},
      {"VIX_ENGINE_TEST_LLD_LINK", configuredLldLink},
      {"VIX_ENGINE_TEST_LLVM_LIB", configuredLlvmLib}})) return 77;

  try
  {
    if (argc > 1) return compile(argc, argv);
    d::CompilerToolQueryDirectory temporary;
    require(!temporary.path.empty(), "cannot claim isolated planner fixture");
    const auto root = fs::canonical(temporary.path), tools = root / fs::path{u8"tools space é"}, owner = root / fs::path{u8"source space é"};
    fs::create_directory(tools); fs::create_directory(owner);
    const auto compiler = tools / "cl.exe";
    fs::copy_file(fs::absolute(engine_test_argument_path(argv[0])), compiler);
    fs::create_symlink(configuredLldLink, tools / "link.exe");
    fs::create_symlink(configuredLlvmLib, tools / "lib.exe");
    write(owner / "value.h", "#define VALUE 41\n");
    write(owner / "library.cpp", "#include \"value.h\"\nextern \"C\" __declspec(dllexport) int value(){return VALUE;}\nextern \"C\" int _DllMainCRTStartup(void*,unsigned long,void*){return 1;}\n");
    write(owner / "extra.c", "int extra(void){return 3;}\n");
    write(owner / "main.cpp", "extern \"C\" __declspec(dllimport) int value(); extern \"C\" int extra();\nextern \"C\" void mainCRTStartup(){volatile int result=value()+extra();(void)result;}\n");
    n::NativeProject project; project.format = 2; project.name = "msvc-planning"; project.cStandard = n::CStandard::c17; project.cxxStandard = n::CxxStandard::cxx20;
    n::NativeTarget library; library.name = "library"; library.kind = n::TargetKind::shared_library; library.sources = {"library.cpp"};
    n::NativeTarget extra; extra.name = "extra"; extra.kind = n::TargetKind::static_library; extra.sources = {"extra.c"};
    n::NativeTarget app; app.name = "app"; app.kind = n::TargetKind::executable; app.sources = {"main.cpp"};
    app.uses = {{n::UsageVisibility::private_, "library"}, {n::UsageVisibility::private_, "extra"}};
    project.targets = {library, extra, app};
    n::NativeToolchainEnvironment environment;
    if (const auto value = n::native_environment_value(nullptr, "PATH")) environment.variables.emplace_back("PATH", *value);
    // The owned compiler adapter is this executable. Its explicit fixture
    // inputs must survive the closed child environment and enter task identity.
    environment.variables.emplace_back("VIX_ENGINE_TEST_CLANG", configuredClangCompiler);
    environment.variables.emplace_back("VIX_ENGINE_TEST_LLD_LINK", configuredLldLink);
    environment.variables.emplace_back("VIX_ENGINE_TEST_LLVM_LIB", configuredLlvmLib);
    n::NativeToolchainIdentity identity; identity.compilerPath = text(compiler); identity.compilerFamily = "msvc";
    identity.compilerTarget = "x86_64-pc-windows-msvc"; identity.dataLayout = {8, 4, 8, "little", "unknown"};
    identity.executableContentIdentity = *InputFingerprintSession{}.file_content_identity(compiler);
    for (const auto *profile : {"release", "debug"})
    {
      const auto build = root / profile;
      auto cIdentity = identity;
      n::NativeBuildControls controls; controls.linkerArguments = {"/SUBSYSTEM:CONSOLE"};
      controls.retainInputSnapshots = true;
      const auto makePlan = [&] {
        return n::plan_native_project(project, owner, build, text(compiler), "controlled-clang-cl-observation", profile,
            SanitizerMode::None, "app", {}, {}, {}, nullptr, &cIdentity, nullptr, nullptr, &environment,
            n::NativeBuildRole::target, &controls, {}, nullptr, &identity);
      };
      const auto run = [&](n::NativeBuildPlan &plan) {
        for (const auto &issue : plan.issues) std::cerr << issue << '\n';
        require(plan.valid(), "MSVC high-level planning failed");
        Options options; options.tasks = plan.tasks; options.jobs = 1;
        const auto result = Engine{}.execute(options);
        if (!result.success()) for (const auto &task : result.taskResults) std::cerr << task.errorMessage << '\n' << task.stderrEvidence << '\n';
        require(result.success(), "native task graph failed");
        std::string issue;
        require(n::publish_native_plan_outputs(plan, result, issue), "native publication failed: " + issue);
      };
      auto first = makePlan();
      require(first.valid(), first.issues.empty() ? "invalid initial plan" : first.issues.front());
      require(first.tasks.size() == 6, "mixed native graph did not include exactly three compile and three final tasks");
      for (const auto &task : first.tasks)
      {
        if (task.kind == BuildTaskKind::Link) require(static_cast<bool>(task.nativeLinkInputs), "LINK lacks owned late input evidence");
        require(task.msvcArgumentFile, "native MSVC task did not declare its owned long-argument transport");
        require(std::none_of(task.command.begin(), task.command.end(), [](const auto &arg) { return arg == "-pthread" || arg == "-shared" || arg.starts_with("-Wl,"); }), "GNU-only option leaked into MSVC graph");
      }
      if (std::string_view{profile} == "release")
      {
        auto wrongRole = first;
        for (auto &artifact : wrongRole.artifacts) if (artifact.target == "library") artifact.kind = n::TargetKind::executable;
        Options options; options.tasks = wrongRole.tasks; options.jobs = 1;
        const auto executed = Engine{}.execute(options); require(executed.success(), "role admission fixture did not reach publication");
        std::string issue;
        require(!n::publish_native_plan_outputs(wrongRole, executed, issue) && issue.find("PE image kind") != issue.npos && !fs::exists(build / "library.dll"),
            "DLL output was published under a contradictory executable target contract");
        first = makePlan();
      }
      run(first);
      for (const auto &name : {"app.exe", "library.dll", "library.dll.lib", "extra.lib"})
      {
        require(fs::is_regular_file(build / name), "native primary or import artifact was not published");
        const auto info = n::inspect_native_artifact(build / name);
        require(n::native_artifact_target_issue(info, n::native_source_platform_from_compiler_target(identity.compilerTarget), std::string_view{name} == "extra.lib").empty(), "published artifact has the wrong machine");
        if (std::string_view{name} == "app.exe")
          require(info.peImages.size() == 1 && !info.peImages.front().dynamicLibrary &&
              std::find(info.peImages.front().imports.begin(), info.peImages.front().imports.end(), "library.dll") != info.peImages.front().imports.end(),
              "PE consumer import metadata did not preserve the actual DLL dependency");
        if (std::string_view{name} == "library.dll")
          require(info.peImages.size() == 1 && info.peImages.front().dynamicLibrary && info.peImages.front().exportName == "library.dll",
              "PE DLL metadata lost its kind or export identity");
      }
      require(fs::exists(build / "app.exe.pdb") == (std::string_view{profile} == "debug"), "PDB publication does not match the requested profile");
      auto warm = makePlan(); require(warm.valid() && warm.tasks.empty(), warm.issues.empty() ? "unchanged MSVC graph performed new work" : warm.issues.front());
      for (const auto *target : {"app", "library", "extra"})
      {
        const auto runtime = std::string_view{profile} == "debug" ? n::NativeMsvcRuntime::dynamic_debug : n::NativeMsvcRuntime::dynamic;
        require(first.compileRequirements.at(target).msvcRuntime == runtime && warm.compileRequirements.at(target).msvcRuntime == runtime,
            "cold/warm C/C++ plans omitted the backend-selected CRT producer evidence");
      }
      for (const auto &artifact : warm.artifacts)
      {
        const auto cold = std::find_if(first.artifacts.begin(), first.artifacts.end(),
            [&](const auto &other) { return other.target == artifact.target; });
        require(cold != first.artifacts.end() && cold->linkFile == artifact.linkFile &&
            cold->associatedFiles.size() == artifact.associatedFiles.size(),
            "warm MSVC output descriptions differ from the successful cold plan");
        const auto link = artifact.kind == n::TargetKind::shared_library ?
            fs::path{artifact.path}.concat(".lib") : artifact.path;
        require(artifact.linkFile == link, "MSVC output omitted its actual link operand");
        for (std::size_t index = 0; index < artifact.associatedFiles.size(); ++index)
        {
          const auto &file = artifact.associatedFiles[index];
          const auto &original = cold->associatedFiles[index];
          require(file.path == original.path && file.kind == original.kind && file.symbolicTarget == original.symbolicTarget &&
              fs::is_regular_file(file.path), "MSVC associated output was lost or misidentified on a warm plan");
        }
        require(std::any_of(artifact.associatedFiles.begin(), artifact.associatedFiles.end(), [](const auto &file) {
          return file.kind == n::NativeAssociatedArtifactKind::debug_database;
        }) == (std::string_view{profile} == "debug" && artifact.kind != n::TargetKind::static_library),
            "MSVC debug database description has an incorrect target/profile scope");
      }
      const auto headerTime = fs::last_write_time(owner / "value.h");
      write(owner / "value.h", "#define VALUE 42\n"); fs::last_write_time(owner / "value.h", headerTime);
      auto changed = makePlan(); run(changed);
      require(std::count_if(changed.tasks.begin(), changed.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }) == 1,
          "header invalidation recompiled unrelated units");
      write(owner / "value.h", "#define VALUE 41\n"); fs::last_write_time(owner / "value.h", headerTime);
      auto restored = makePlan(); run(restored);
      require(std::none_of(restored.tasks.begin(), restored.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }) &&
          std::any_of(restored.tasks.begin(), restored.tasks.end(), [](const auto &task) { return task.id == "link:library"; }),
          "restored object did not invalidate the published DLL or missed its object cache");
      auto final = makePlan(); require(final.valid() && final.tasks.empty(), "restored state did not become incrementally reusable");
      if (std::string_view{profile} == "release")
      {
        fs::create_directory(owner / "prebuilt");
        fs::copy_file(build / "library.dll", owner / "prebuilt/library.dll");
        fs::copy_file(build / "library.dll.lib", owner / "prebuilt/library.lib");
        fs::copy_file(build / "extra.lib", owner / "prebuilt/extra.lib");
        auto imports = project;
        imports.targets[0].sources.clear(); imports.targets[0].artifact = "prebuilt/library.lib";
        imports.targets[0].runtime = n::NativeImportedRuntime{"library.dll", {}, "prebuilt/library.dll"};
        imports.targets[1].sources.clear(); imports.targets[1].artifact = "prebuilt/extra.lib";
        n::NativeTarget local; local.name = "local"; local.kind = n::TargetKind::shared_library; local.sources = {"local.cpp"};
        imports.targets.push_back(local);
        write(owner / "local.cpp", "extern \"C\" __declspec(dllexport) int local_value(){return 0;}extern \"C\" int _DllMainCRTStartup(void*,unsigned long,void*){return 1;}\n");
        write(owner / "consumer.cpp", "#ifndef SDK_TARGET_HEADERS\n#error missing selected SDK usage\n#endif\nextern \"C\" __declspec(dllimport) int value();extern \"C\" __declspec(dllimport) int local_value();extern \"C\" void mainCRTStartup(){volatile int result=value()+local_value();(void)result;}\n");
        imports.targets[2].sources = {"consumer.cpp"};
        imports.targets[2].uses.push_back({n::UsageVisibility::private_, "local"});
        fs::create_directory(owner / "include");
        n::NativeSdkUsage sdk; sdk.prefix = owner; sdk.fingerprint = sha256_hex("controlled target SDK headers");
        sdk.targetPlatform = {n::NativeOperatingSystem::windows, n::NativeArchitecture::x86_64};
        n::NativeSdkComponent headers; headers.name = "Headers"; headers.kind = "interface"; headers.definitions = {"SDK_TARGET_HEADERS=1"};
        sdk.components.emplace(headers.name, headers);
        imports.targets[2].sdkRequirements.push_back({n::UsageVisibility::private_, "Headers"});
        const auto importBuild = root / "import consumer";
        const auto planImports = [&] {
          return n::plan_native_project(imports, owner, importBuild, text(compiler), "controlled-clang-cl-observation", "release",
              SanitizerMode::None, "app", owner, {}, sdk, nullptr, &cIdentity, nullptr, nullptr, &environment,
              n::NativeBuildRole::target, &controls, {}, nullptr, &identity);
        };
        auto imported = planImports(); run(imported);
        const auto executable = std::find_if(imported.artifacts.begin(), imported.artifacts.end(), [](const auto &artifact) { return artifact.target == "app"; });
        require(executable != imported.artifacts.end() && executable->runtimeLibraryDirectories.size() == 1 &&
            sha256_file(executable->runtimeLibraryDirectories.front() / "library.dll") == sha256_file(owner / "prebuilt/library.dll"),
            "shared import did not preserve its verified DLL and execution search context");
        auto repeated = planImports(); require(repeated.valid() && repeated.tasks.empty(), "unchanged shared imports performed new work");
        sdk.targetPlatform.architecture = n::NativeArchitecture::aarch64;
        const auto wrongSdk = planImports();
        require(!wrongSdk.valid() && wrongSdk.issues.front().find("SDK operating system or architecture") != std::string::npos,
            "contradictory SDK target facts reached native compilation");
        sdk.targetPlatform = {};
        const auto legacySdk = planImports();
        require(!legacySdk.valid() && legacySdk.issues.front().find("target-aware") != std::string::npos,
            "host-only legacy SDK headers were reused in a foreign build");
        sdk.targetPlatform = {n::NativeOperatingSystem::windows, n::NativeArchitecture::x86_64};
        {
          auto sdkProject = imports;
          sdkProject.targets[2].uses = {{n::UsageVisibility::private_, "local"}};
          auto binarySdk = sdk;
          binarySdk.cxxStandardLibrary = "msvc-stl";
          n::NativeSdkComponent foundation; foundation.name = "Foundation"; foundation.kind = "shared";
          foundation.library = owner / "prebuilt/library.lib";
          foundation.runtime = n::NativeSdkRuntime{owner / "prebuilt/library.dll", "library.dll", *sha256_file(owner / "prebuilt/library.dll")};
          binarySdk.components.emplace(foundation.name, foundation);
          binarySdk.components.at("Headers").requiresComponents = {"Foundation"};
          binarySdk.components.at("Headers").managedRequirements = {"Support"};
          binarySdk.managedLibraries.emplace("Support", owner / "prebuilt/extra.lib");
          binarySdk.managedLibraryDigests.emplace("Support", *sha256_file(owner / "prebuilt/extra.lib"));
          auto sdkIdentity = identity; sdkIdentity.cxxStandardLibrary = "msvc-stl";
          const auto sdkBuild = root / "SDK import library and DLL";
          const auto sdkPlan = [&] { return n::plan_native_project(sdkProject, owner, sdkBuild, text(compiler),
              "controlled-clang-cl-observation", "release", SanitizerMode::None, "app", owner, {}, binarySdk,
              nullptr, &cIdentity, nullptr, nullptr, &environment, n::NativeBuildRole::target, &controls, {}, nullptr, &sdkIdentity); };
          auto selectedSdk = sdkPlan(); run(selectedSdk);
          require(selectedSdk.runtimeRequirements.size() == 1 && selectedSdk.runtimeRequirements.front().names == std::vector<std::string>{"library.dll"} &&
              sha256_file(selectedSdk.runtimeRequirements.front().directory / "library.dll") == sha256_file(owner / "prebuilt/library.dll"),
              "SDK runtime publication copied the import library or fabricated a runtime for a static archive");
          auto reusedSdk = sdkPlan(); require(reusedSdk.valid() && reusedSdk.tasks.empty(), "unchanged SDK DLL graph performed new work");
          const auto successful = sha256_file(sdkBuild / "app.exe");
          binarySdk.components.at("Foundation").runtime->sha256 = std::string(64, '0');
          const auto corruptSdk = sdkPlan();
          require(!corruptSdk.valid() && corruptSdk.issues.front().find("expected content") != std::string::npos && sha256_file(sdkBuild / "app.exe") == successful,
              "SDK DLL digest mismatch was accepted or damaged the last executable");
          binarySdk.components.at("Foundation").runtime->sha256 = *sha256_file(owner / "prebuilt/library.dll");
          binarySdk.targetPlatform.architecture = n::NativeArchitecture::aarch64;
          require(!sdkPlan().valid(), "foreign SDK runtime was silently treated as a host dependency");
        }
        imports.targets[0].runtime->name = "incorrect.dll";
        const auto mismatch = planImports(); require(!mismatch.valid() && !mismatch.issues.empty() && mismatch.issues.front().find("DLL") != std::string::npos,
            "import-library DLL identity contradiction was not rejected");
        imports.targets[0].runtime->name = "library.dll"; imports.targets[0].runtime->file.reset();
        const auto missingRuntime = planImports(); require(!missingRuntime.valid() && !missingRuntime.issues.empty() && missingRuntime.issues.front().find("runtime.file") != std::string::npos,
            "Windows shared import silently acquired a DLL without a source locator");
      }
    }
    if (const auto inspector = resolve_executable_on_path("llvm-objdump", root))
    {
      const auto alias = tools / "llvm-objdump"; fs::create_symlink(*inspector, alias);
      write(owner / "inspection.cpp", "extern \"C\" int inspected(){return 41;}\n");
      n::NativeBuildLock lock(owner); require(lock.valid(), "cannot own inspection transaction");
      n::NativeProject inspection; inspection.format = 2; inspection.name = "msvc-inspection";
      n::NativeTarget target; target.name = "inspect"; target.kind = n::TargetKind::static_library; target.sources = {"inspection.cpp"};
      inspection.targets.push_back(target);
      n::NativeBuildControls controls; controls.emit = n::parse_native_artifact_selection("object,disassembly").kinds;
      const auto plan = n::plan_native_project(inspection, owner, root / "inspection", text(compiler),
          "controlled-clang-cl-observation", "release", SanitizerMode::None, "inspect", {}, {}, {},
          nullptr, nullptr, nullptr, nullptr, &environment, n::NativeBuildRole::target, &controls, {}, nullptr, &identity);
      require(plan.valid() && plan.inspections.size() == 1 && plan.inspections.front().task.command.front() == text(alias),
          plan.issues.empty() ? "native inspection did not preserve the UTF-8 tool identity" : plan.issues.front());
      Options options; options.jobs = 1; const auto result = Engine{}.execute_native_plan(plan, options);
      require(result.success() && result.emittedArtifacts.size() == 2, "native PE/COFF inspection through a Unicode tool path failed: " + result.diagnostic);
      const auto report = std::find_if(result.emittedArtifacts.begin(), result.emittedArtifacts.end(), [](const auto &artifact) {
        return artifact.category == n::NativeArtifactKind::disassembly;
      });
      require(report != result.emittedArtifacts.end() && read(report->path).find("Disassembly of section") != std::string::npos,
          "native object inspection omitted actual disassembly");
    }
    else std::cout << "NOT RUN native Unicode COFF inspection: llvm-objdump is unavailable\n";
    {
      write(owner / "negative.cpp", "#error intentional toolchain check\n");
      n::NativeBuildLock lock(owner); require(lock.valid(), "cannot own compiler-check transaction");
      n::NativeProject negative; negative.format = 2; negative.name = "negative-msvc";
      n::NativeTarget target; target.name = "negative"; target.sources = {"negative.cpp"}; target.defaultBuild = false;
      n::CompileDefinitions definitions; definitions.visibility = n::UsageVisibility::private_;
      for (unsigned index = 0; index < 400; ++index)
        definitions.values.push_back("CHECK_" + std::to_string(index) + '=' + std::string(100, '1'));
      target.definitions.push_back(std::move(definitions)); negative.targets.push_back(std::move(target));
      n::TestRegistration check; check.name = "expected-error"; check.target = "negative";
      check.kind = n::NativeTestKind::compile_fail; check.expectedDiagnostic = "intentional toolchain check";
      negative.tests.push_back(check);
      const auto plan = n::plan_native_project(negative, owner, root / "negative check", text(compiler),
          "controlled-clang-cl-observation", "release", SanitizerMode::None, "negative", {}, {}, {},
          nullptr, nullptr, &check, nullptr, &environment, n::NativeBuildRole::target, nullptr, {}, nullptr, &identity);
      require(plan.valid() && plan.tasks.size() == 1 && plan.tasks.front().msvcArgumentFile,
          plan.issues.empty() ? "MSVC compiler check bypassed owned long-argument transport" : plan.issues.front());
      Options options; options.jobs = 1;
      const auto result = Engine{}.execute_native_plan(plan, options);
      if (!result.success())
      {
        for (const auto &task : result.execution.taskResults) std::cerr << task.errorMessage << '\n' << task.stdoutEvidence << task.stderrEvidence;
        for (const auto &finding : result.execution.diagnostics) std::cerr << "diagnostic: " << finding.title << '\n';
      }
      require(result.success() && result.execution.tasksRun == 1 && result.execution.taskResults.front().exitCode != 0,
          "MSVC compile-fail did not corroborate its expected source error through the owned long-command path: " + result.diagnostic);
    }
    std::cout << checks << " MSVC planner integration checks passed (Clang/lld cross build, no Windows execution)\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
