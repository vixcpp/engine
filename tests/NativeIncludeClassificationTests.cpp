#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/Process.hpp>
#include "../src/NativeCompileCommand.hpp"
#include "../src/NativeCompileRequirements.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <stdexcept>

namespace fs = std::filesystem;
namespace n = vix::engine::native;
using namespace vix::engine;
namespace
{
  void require(bool value, const char *message)
  { if (!value) throw std::runtime_error(message); }

  const std::string prefix = "format=2\n[project]\nname='classification'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\n";
  void model()
  {
    const auto parsed = n::parse_native_manifest_text(prefix +
        "system-includes={private=['vendor']}\ncompile={private={warning-options={gnu=['-Wunused-parameter'],msvc=['/we4242']}}}\n");
    require(parsed.valid() && n::validate_native_project(*parsed.value).valid(), "classified include/warning model rejected");
    const auto &target = parsed.value->targets.front();
    require(target.includes.size() == 1 && target.includes.front().system, "system include classification lost");
    const auto &options = target.compileRequirements.front().options;
    require(options.gnuWarningOptions == std::vector<std::string>{"-Wunused-parameter"} &&
        options.msvcWarningOptions == std::vector<std::string>{"/we4242"}, "warning dialect identity lost");
    for (const auto *value : {"true", "['vendor']", "{unknown=['vendor']}", "{private=[42]}"})
    {
      const auto bad = n::parse_native_manifest_text(prefix + "system-includes=" + value);
      require(!bad.valid() && bad.issues.front().fieldPath.find("system-includes") != std::string::npos,
          "invalid system include lost field diagnostic");
    }
    for (const auto *value : {"true", "{}", "{unknown=[]}", "{gnu=[42]}", "{gnu=['-Wno-unused']}",
        "{gnu=['-Wl,@response']}", "{gnu=['-include']}", "{gnu=['-Werror']}", "{gnu=['-Wextra','-Wextra']}",
        "{msvc=['/wd4242']}", "{msvc=['/Foescape.obj']}"})
    {
      const auto bad = n::parse_native_manifest_text(prefix + "compile={private={warning-options=" + value + "}}");
      require(!bad.valid() && bad.issues.front().fieldPath.find("warning-options") != std::string::npos,
          "invalid warning options lost field diagnostic");
    }
    auto programmatic = *parsed.value;
    programmatic.targets.front().compileRequirements.front().options.gnuWarningOptions.assign(65, "-Wextra");
    require(!n::validate_native_project(programmatic).valid(), "excessive programmatic warning options accepted");
    auto inherited = options;
    n::detail::inherit_compile_policy(options, inherited);
    require(inherited.gnuWarningOptions == options.gnuWarningOptions, "inherited warnings duplicated");
    programmatic = *parsed.value;
    programmatic.targets.front().includes.front().paths = {"."};
    require(n::validate_native_project(programmatic).valid(), "owned root include directory rejected");
    programmatic = *parsed.value;
    programmatic.targets.front().includes.front().paths = {"../outside"};
    require(!n::validate_native_project(programmatic).valid(), "system classification bypassed include containment");
    programmatic = *parsed.value;
    programmatic.format = 1;
    require(!n::validate_native_project(programmatic).valid(), "legacy model accepted system includes or new policies");
  }

  void commands()
  {
    const fs::path root{"project with spaces"}, source = root / "main.cpp", object = root / "main.o", depfile = root / "main.d";
    const std::vector<std::string> includes{"owned", "third party", "third party"}, empty;
    const std::set<std::string> system{"third party"};
    n::NativeCompileOptions options;
    options.gnuWarningOptions = {"-Wunused-parameter"}; options.msvcWarningOptions = {"/we4242"};
    auto policy = resolve_gnu_compilation_policy("release", SanitizerMode::None);
    n::detail::NativeCompileCommandInput input{
      .compiler = "configured compiler", .language = n::NativeLanguage::cxx, .forceLanguage = false,
      .cxxStandard = n::CxxStandard::cxx20, .cStandard = n::CStandard::c17,
      .policy = policy, .options = options, .threads = false, .includes = includes, .definitions = empty,
      .sdkOptions = empty, .projectRoot = root, .source = source, .object = object, .depfile = depfile,
      .sdkInclude = std::nullopt, .systemIncludePaths = &system};
    const auto gnu = n::detail::make_native_compile_command(input, "gcc");
    require(gnu.valid(), "GNU classified command rejected");
    const auto flag = std::find(gnu.arguments.begin(), gnu.arguments.end(), "-isystem");
    require(flag != gnu.arguments.end() && std::next(flag) != gnu.arguments.end() &&
        *std::next(flag) == n::detail::native_command_path(root / "third party"), "GNU system path/argument boundary lost");
    require(std::count(gnu.arguments.begin(), gnu.arguments.end(), "-isystem") == 1 && gnu.includeDirectories.size() == 3,
        "system include deduplication or dependency observation lost");
    require(std::find(gnu.arguments.begin(), gnu.arguments.end(), "-MD") != gnu.arguments.end(), "system dependencies excluded from compiler evidence");
    require(std::find(gnu.arguments.begin(), gnu.arguments.end(), "/we4242") == gnu.arguments.end(), "MSVC warning leaked to GNU");
    const auto msvcPolicy = resolve_msvc_compilation_policy("release", SanitizerMode::None);
    require(msvcPolicy.has_value(), "MSVC command policy unavailable");
    auto microsoft = input;
    // Borrow a separately owned policy; NativeCompileCommandInput itself only
    // stores references and is intentionally not rebound by assignment.
    n::detail::NativeCompileCommandInput msvc{
      .compiler = "cl.exe", .language = n::NativeLanguage::cxx, .forceLanguage = false,
      .cxxStandard = n::CxxStandard::cxx20, .cStandard = n::CStandard::c17,
      .policy = *msvcPolicy, .options = options, .threads = false, .includes = includes, .definitions = empty,
      .sdkOptions = empty, .projectRoot = root, .source = source, .object = object, .depfile = depfile,
      .sdkInclude = std::nullopt, .systemIncludePaths = &system};
    const auto command = n::detail::make_native_compile_command(msvc, "msvc");
    require(command.valid(), "MSVC external include command rejected");
    require(std::find(command.arguments.begin(), command.arguments.end(), "/external:I" + n::detail::native_command_path(root / "third party")) != command.arguments.end() &&
        std::find(command.arguments.begin(), command.arguments.end(), "/external:W0") != command.arguments.end(), "MSVC external include classification lost");
    require(std::find(command.arguments.begin(), command.arguments.end(), "/we4242") != command.arguments.end() &&
        std::find(command.arguments.begin(), command.arguments.end(), "-Wunused-parameter") == command.arguments.end(), "MSVC warning dialect lost");
    options.gnuWarningOptions = {"-Wl,@response"};
    require(!n::detail::make_native_compile_command(microsoft, "gcc").valid(), "untracked warning option reached command");
  }

#if defined(VIX_ENGINE_TEST_COMPILER) && defined(__linux__)
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix include classification " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim include classification fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &file, std::string_view text)
  { fs::create_directories(file.parent_path()); std::ofstream out(file, std::ios::binary); out << text; require(out.good(), "fixture write failed"); }
  void live()
  {
    Root root;
    const std::string manifest = R"(format=2
[project]
name="include-classification"
[[targets]]
name="vendor"
kind="interface"
system-includes={interface=["third party"]}
compile={interface={warnings-as-errors=true,warning-options={gnu=["-Wunused-parameter"]}}}
[[targets]]
name="core"
kind="static"
sources=["core.cpp"]
uses={public=["vendor"]}
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["core"]}
)";
    write(root.path / "vix.toml", manifest);
    write(root.path / "core.cpp", "#include <value.hpp>\nint value(){return answer(0);}\n");
    const std::string main = "int value();int main(){return value();}\n";
    write(root.path / "main.cpp", main);
    const auto header = root.path / "third party/value.hpp";
    write(header, "inline int answer(int unused){return 41;}\n");
    NativeBuildRequest request; request.projectRoot = root.path; request.compiler = VIX_ENGINE_TEST_COMPILER;
    request.profile = "release"; request.jobs = 1; request.target = "app";
    Engine engine;
    const auto check = [&](const NativeBuildResult &result, int expected) {
      if (!result.success()) std::cerr << result.diagnostic << '\n';
      require(result.success(), "native classified build failed");
      const auto artifact = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(), [](const auto &entry) { return entry.target == "app"; });
      require(artifact != result.plan.artifacts.end(), "classified executable missing");
      process::Command command; command.argv = {artifact->path.string()};
      const auto executed = process::execute(command);
      require(executed.started && executed.exitCode == expected, "system header content not reflected by artifact");
    };
    check(engine.build(request), 41);
    const auto warm = engine.build(request); check(warm, 41);
    require(warm.plan.tasks.empty(), "classified warm build performed work");
    const auto time = fs::last_write_time(header);
    for (const auto value : {42, 41})
    {
      write(header, "inline int answer(int unused){return " + std::to_string(value) + ";}\n");
      fs::last_write_time(header, time);
      check(engine.build(request), value);
    }
    write(root.path / "main.cpp", "int value();int ignored(int unused){return 0;}int main(){return value();}\n");
    const auto failed = engine.build(request);
    require(!failed.success() && std::any_of(failed.execution.taskResults.begin(), failed.execution.taskResults.end(), [](const auto &task) {
      return task.output.find("unused parameter") != std::string::npos;
    }), "system classification suppressed warnings in owned source");
    write(root.path / "main.cpp", main);
    check(engine.build(request), 41);
    const auto recovered = engine.build(request); check(recovered, 41);
    require(recovered.plan.tasks.empty(), "recovered classified build performed work");
    fs::remove(header);
    const auto missing = engine.build(request);
    require(!missing.success() && (missing.diagnostic.find("value.hpp") != std::string::npos ||
        std::any_of(missing.execution.taskResults.begin(), missing.execution.taskResults.end(), [](const auto &task) {
          return task.output.find("value.hpp") != std::string::npos;
        })), "missing system header reused a stale object or failed for an unrelated reason");
  }
#endif
}
int main()
{
  try
  {
    model(); commands();
#if defined(VIX_ENGINE_TEST_COMPILER) && defined(__linux__)
    live();
#endif
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
