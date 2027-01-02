#include "../src/NativeCompileCommand.hpp"
#include "../src/MsvcNativeArguments.hpp"
#include "../src/MsvcNativeEnvironment.hpp"
#include <algorithm>
#include <cstdlib>
#include <future>
#include <iostream>

namespace n = vix::engine::native;
namespace d = n::detail;
namespace fs = std::filesystem;
using namespace vix::engine;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message)
  { ++checks; if (!value) { std::cerr << message << '\n'; std::exit(1); } }
  bool contains(const std::vector<std::string> &arguments, std::string_view value)
  { return std::find(arguments.begin(), arguments.end(), value) != arguments.end(); }
}
int main()
{
  const fs::path root{u8"virtual project é"}; const auto source = root / "source file.cpp";
  const auto object = root / "build output.obj"; const auto depfile = root / "dependency evidence.json";
  {
    const auto msvc = d::resolve_native_compiler_arguments({"/I", "headers", "/DVALUE=41", "/EHs-c-"}, root, "msvc");
    require(msvc.issue.empty() && msvc.includeDirectories == std::vector<fs::path>{root / "headers"} &&
        msvc.definitions == std::vector<std::string>{"VALUE=41"} && msvc.requirements.exceptions == false,
        "common compiler argument resolution lost MSVC source ownership, definitions or semantic requirements");
    for (const auto family : {"gcc", "clang", "apple-clang"})
    {
      const auto gnu = d::resolve_native_compiler_arguments({"-I", "headers", "-DVALUE=41", "-fno-exceptions"}, root, family);
      require(gnu.issue.empty() && gnu.includeDirectories == msvc.includeDirectories && gnu.definitions == msvc.definitions &&
          gnu.requirements.exceptions == msvc.requirements.exceptions, "common compiler argument dispatch changed GNU requirement semantics");
    }
    require(!d::resolve_native_compiler_arguments({"-fno-exceptions"}, root, "msvc").issue.empty() &&
        !d::resolve_native_compiler_arguments({"/EHs-c-"}, root, "gcc").issue.empty(), "native compiler argument dispatch translated another toolchain's grammar");
    const auto unknown = d::resolve_native_compiler_arguments({"-DVALUE=41"}, root, "unknown");
    require(!unknown.issue.empty() && unknown.arguments.empty() && unknown.includeDirectories.empty() && unknown.definitions.empty(),
        "unknown compiler argument dialect received partial GNU assumptions");
  }
  std::vector<std::string> includes{"include", "include"}, definitions{"VALUE=41", "TEXT=\"literal;$<CONFIG>\""}, sdkOptions;
  n::NativeCompileOptions options;
  const auto release = resolve_msvc_compilation_policy("release", SanitizerMode::None);
  require(release && contains(release->compileOptions, "/O2") && contains(release->compileOptions, "/MD") &&
      contains(release->compileOptions, "/W4") && !contains(release->compileOptions, "/WX"), "MSVC release policy lost optimization, runtime or nonfatal warnings");
  const auto debug = resolve_msvc_compilation_policy("debug", SanitizerMode::None);
  require(debug && contains(debug->compileOptions, "/Od") && contains(debug->compileOptions, "/Z7") &&
      contains(debug->compileOptions, "/MDd") && contains(debug->linkOptions, "/DEBUG:FULL"), "MSVC debug compile and link policies disagree");
  const auto staticC = resolve_msvc_compilation_policy("release", SanitizerMode::None,
      DefaultWarningMode::Enabled, CompilationLanguage::C, true);
  require(staticC && contains(staticC->compileOptions, "/MT") && !contains(staticC->compileOptions, "/EHsc") &&
      !contains(staticC->compileOptions, "/GR"), "C compilation inherited C++ runtime language controls");
  const auto address = resolve_msvc_compilation_policy("release", SanitizerMode::Address);
  require(address && contains(address->compileOptions, "/fsanitize=address") && contains(address->compileOptions, "/Z7") &&
      contains(address->linkOptions, "/INFERASANLIBS") && contains(address->linkOptions, "/INCREMENTAL:NO"), "MSVC ASan policy lost runtime linkage controls");
  for (const auto mode : {SanitizerMode::Undefined, SanitizerMode::Thread, SanitizerMode::AddressUndefined, static_cast<SanitizerMode>(999)})
    require(!resolve_msvc_compilation_policy("debug", mode), "unsupported MSVC sanitizer policy silently became an ordinary build");
  require(!resolve_msvc_compilation_policy("unknown", SanitizerMode::None), "unknown MSVC profile silently became Debug");
  require(!resolve_msvc_compilation_policy("debug", SanitizerMode::None, static_cast<DefaultWarningMode>(999)) &&
      !resolve_msvc_compilation_policy("debug", SanitizerMode::None, DefaultWarningMode::Enabled, static_cast<CompilationLanguage>(999)),
      "invalid typed MSVC policy settings silently changed language or warning behavior");
  const auto omitted = resolve_msvc_compilation_policy("debug", SanitizerMode::None, DefaultWarningMode::Omitted);
  require(omitted && !contains(omitted->compileOptions, "/W4") && !contains(omitted->compileOptions, "/W0"), "explicit warning omission forced a different warning policy");
  for (const auto *family : {"gcc", "clang", "apple-clang", "msvc"})
    for (const auto *profile : {"debug", "development", "release"})
      for (const auto language : {CompilationLanguage::C, CompilationLanguage::Cxx})
        for (const auto warnings : {DefaultWarningMode::Enabled, DefaultWarningMode::Omitted})
          for (const auto mode : {SanitizerMode::None, SanitizerMode::Address, SanitizerMode::Undefined,
              SanitizerMode::Thread, SanitizerMode::AddressUndefined})
          {
            const auto selected = resolve_native_compilation_policy(family, profile, mode, warnings, language);
            if (std::string_view{family} == "msvc")
            {
              const auto expectedPolicy = resolve_msvc_compilation_policy(profile, mode, warnings, language);
              require(selected.has_value() == expectedPolicy.has_value() && (!selected ||
                  (selected->compileOptions == expectedPolicy->compileOptions && selected->linkOptions == expectedPolicy->linkOptions)),
                  "common policy dispatch changed MSVC profile/language/warning/sanitizer semantics");
            }
            else
            {
              const auto expectedPolicy = resolve_gnu_compilation_policy(profile, mode, warnings, language);
              require(selected && selected->compileOptions == expectedPolicy.compileOptions && selected->linkOptions == expectedPolicy.linkOptions,
                  "common policy dispatch changed GNU profile/language/warning/sanitizer semantics");
            }
          }
  for (const auto *family : {"gcc", "clang", "apple-clang", "msvc", "unknown"})
  {
    require(!resolve_native_compilation_policy(family, "unknown", SanitizerMode::None), "unknown profile became a native Debug policy");
    require(!resolve_native_compilation_policy(family, "release", static_cast<SanitizerMode>(999)), "invalid native sanitizer became an uninstrumented policy");
    require(!resolve_native_compilation_policy(family, "release", SanitizerMode::None, static_cast<DefaultWarningMode>(999)),
        "invalid native warning policy was silently accepted");
    require(!resolve_native_compilation_policy(family, "release", SanitizerMode::None, DefaultWarningMode::Enabled, static_cast<CompilationLanguage>(999)),
        "invalid native language received a compiler policy");
  }
  require(!resolve_native_compilation_policy("unknown", "release", SanitizerMode::None), "unknown compiler received a GNU policy");
  auto policy = *release;
  d::NativeCompileCommandInput input{.compiler="selected cl.exe", .language=n::NativeLanguage::cxx, .forceLanguage=false,
      .cxxStandard=n::CxxStandard::cxx20, .cStandard=n::CStandard::c17, .policy=policy, .options=options,
      .threads=true, .includes=includes, .definitions=definitions, .sdkOptions=sdkOptions,
      .projectRoot=root, .source=source, .object=object, .depfile=depfile, .sdkInclude=std::nullopt};
  auto command = d::make_native_compile_command(input, "msvc");
  require(!command.msvcRuntime, "ordinary command construction retained unrequested CRT producer evidence");
  require(command.valid() && command.dependencyFormat == CompilerDependencyFormat::msvc_source_dependencies &&
      command.arguments.front() == "selected cl.exe" && command.arguments.back() == d::native_command_path(source), "MSVC command lost its tool, source or evidence format");
  require(contains(command.arguments, "/permissive-"), "native MSVC C++ must preserve the existing conforming build policy");
  {
    const auto previous = options.msvcWarningOptions;
    options.msvcWarningOptions.push_back("/we4100");
    const auto enabled = d::make_native_compile_command(input, "msvc");
    require(enabled.valid() && contains(enabled.arguments, "/we4100") && !contains(enabled.arguments, "/wd4100"),
        "an explicit enabling warning must replace its default suppression without contradictory flags");
    options.warnings = n::NativeWarningMode::strict;
    const auto strict = d::make_native_compile_command(input, "msvc");
    require(strict.valid() && std::count(strict.arguments.begin(), strict.arguments.end(), "/W4") == 1 &&
        !contains(strict.arguments, "/Wall") && !contains(strict.arguments, "/wd4100") &&
        contains(strict.arguments, "/w44100") && contains(strict.arguments, "/w14242") &&
        contains(strict.arguments, "/w14365") && contains(strict.arguments, "/w14265"),
        "strict MSVC policy lost its declared warning categories or retained an unused-parameter suppression");
    options.msvcWarningOptions.push_back("/Wall");
    const auto all = d::make_native_compile_command(input, "msvc");
    require(all.valid() && std::count(all.arguments.begin(), all.arguments.end(), "/Wall") == 1 &&
        !contains(all.arguments, "/W4") && !contains(all.arguments, "/wd4100"),
        "explicit /Wall was dropped or received contradictory Vix warning defaults");
    options.warnings.reset();
    options.msvcWarningOptions = previous;
  }
  require(contains(command.arguments, "/TP") && contains(command.arguments, "/std:c++20") &&
      contains(command.arguments, "/Fo" + d::native_command_path(object)) && contains(command.arguments, "/sourceDependencies") &&
      contains(command.arguments, d::native_command_path(depfile)), "MSVC compilation did not bind its owned outputs");
  require(contains(command.arguments, "/DTEXT=\"literal;$<CONFIG>\"") &&
      std::count(command.arguments.begin(), command.arguments.end(), "/I" + d::native_command_path(root / "include")) == 1,
      "MSVC arguments gained shell semantics or duplicate includes");
  require(!contains(command.arguments, "-pthread") && !contains(command.arguments, "-fPIC") && !contains(command.arguments, "-Wall"),
      "GNU policies leaked into the MSVC command");
  {
    const auto previous = policy;
    policy = resolve_gnu_compilation_policy("release", SanitizerMode::None);
    require(d::make_native_compile_command(input, "msvc").issue.find("MSVC compile policy") != std::string::npos,
        "GNU compilation policy was silently inserted into an MSVC command");
    policy = previous; policy.compileOptions.insert(policy.compileOptions.end(), {"/I", "untracked policy include"});
    require(d::make_native_compile_command(input, "msvc").issue.find("include roots") != std::string::npos,
        "a scalar compilation policy injected unobserved include inputs");
    policy = previous;
  }
  {
    d::MsvcCompilerEnvironment environment;
    environment.prependIncludes = {root / "CL include"};
    environment.appendIncludes = {root / "_CL_ include"};
    environment.systemIncludes = {root / "SDK include"};
    input.msvcEnvironment = &environment;
    const auto configured = d::make_native_compile_command(input, "msvc");
    require(configured.valid() && configured.arguments == command.arguments && configured.includeDirectories ==
        std::vector<fs::path>{source.parent_path(), root / "CL include", root / "include", root / "_CL_ include", root / "SDK include"},
        "MSVC environment roots changed native argument priority or disappeared from namespace observation");
    environment.issue = "invalid configured SDK search";
    require(d::make_native_compile_command(input, "msvc").issue == environment.issue,
        "unresolved MSVC environment was accepted for compiler execution");
    input.msvcEnvironment = nullptr;
  }
  input.language = n::NativeLanguage::c; input.cStandard = n::CStandard::c11;
  policy = *staticC;
  command = d::make_native_compile_command(input, "msvc");
  require(contains(command.arguments, "/TC") && contains(command.arguments, "/std:c11") && !contains(command.arguments, "/EHsc") &&
      !contains(command.arguments, "/GR") && !contains(command.arguments, "/permissive-"), "mixed-language planning cannot select an explicit C policy");
  input.cStandard = n::CStandard::c99;
  require(!d::make_native_compile_command(input, "msvc").valid(), "unsupported MSVC C99 mode was silently upgraded");
  input.language = n::NativeLanguage::cxx; input.cxxStandard = n::CxxStandard::cxx23;
  policy = *release;
  require(!d::make_native_compile_command(input, "msvc").valid(), "unobserved MSVC C++23 support was assumed");
  input.supportsCxx23 = true;
  require(contains(d::make_native_compile_command(input, "msvc").arguments, "/std:c++23"), "explicit MSVC C++23 capability did not select its standard mode");
  input.cxxStandard = n::CxxStandard::cxx20;
  input.emission = n::NativeArtifactKind::preprocessed;
  command = d::make_native_compile_command(input, "msvc");
  require(command.valid() && contains(command.arguments, "/P") && contains(command.arguments, "/Fi" + d::native_command_path(object)) &&
      !contains(command.arguments, "/c"), "MSVC preprocessed emission requested a compile or lost its output");
  input.emission = n::NativeArtifactKind::assembly;
  command = d::make_native_compile_command(input, "msvc");
  require(command.valid() && contains(command.arguments, "/FA") && contains(command.arguments, "/Fa" + d::native_command_path(object)) &&
      command.auxiliaryOutputs.size() == 1 && command.auxiliaryOutputs.front() != object, "MSVC assembly listing collided with its necessary auxiliary object");
  {
    const auto physical = root / "owned stage output", evidence = root / "owned stage evidence.json";
    input.destinations = d::NativeCompileDestinations{physical, evidence};
    for (const auto stage : {n::NativeArtifactKind::object, n::NativeArtifactKind::preprocessed, n::NativeArtifactKind::assembly})
    {
      input.emission = stage;
      const auto staged = d::make_native_compile_command(input, "msvc");
      const auto flag = stage == n::NativeArtifactKind::object ? "/Fo" : stage == n::NativeArtifactKind::preprocessed ? "/Fi" : "/Fa";
      require(staged.valid() && contains(staged.arguments, flag + d::native_command_path(physical)) &&
          contains(staged.arguments, d::native_command_path(evidence)), "MSVC physical output/dependency destinations were not materialized");
      require(std::none_of(staged.arguments.begin(), staged.arguments.end(), [&](const auto &value) {
          return value.find(d::native_command_path(object)) != std::string::npos || value == d::native_command_path(depfile);
        }), "MSVC command still writes a stable published output directly");
      auto auxiliary = physical; auxiliary += ".obj";
      require(stage == n::NativeArtifactKind::assembly ? staged.auxiliaryOutputs == std::vector<fs::path>{auxiliary} : staged.auxiliaryOutputs.empty(),
          "MSVC compiler scratch object escaped its physical staging destination");
    }
    input.syntaxOnly = true;
    require(d::make_native_compile_command(input, "msvc").issue.find("syntax-only") != std::string::npos,
        "MSVC syntax-only analysis accepted output materialization");
    input.syntaxOnly = false; input.destinations->dependencyFile.clear();
    require(d::make_native_compile_command(input, "msvc").issue.find("both physical") != std::string::npos,
        "MSVC accepted an incomplete staged output set");
    input.destinations.reset(); input.emission = n::NativeArtifactKind::assembly;
  }
  input.syntaxOnly = true;
  command = d::make_native_compile_command(input, "msvc");
  require(command.valid() && contains(command.arguments, "/Zs") && !contains(command.arguments, "/c") &&
      !contains(command.arguments, "/sourceDependencies"), "MSVC syntax checking acquired a publishable output contract");
  input.syntaxOnly = false; input.emission = n::NativeArtifactKind::object;
  std::vector<std::string> extra{"/Od", "/DCLI_SCOPE=1", "/I", "extra headers"}; input.extraArguments = &extra;
  command = d::make_native_compile_command(input, "msvc");
  require(command.valid() && std::find(command.arguments.begin(), command.arguments.end(), "/Od") >
      std::find(command.arguments.begin(), command.arguments.end(), "/O2") && contains(command.arguments, "/DCLI_SCOPE=1"), "explicit MSVC options lost their order or priority");
  for (const auto *opaque : {"@opaque.rsp", "/Foescaped.obj", "/Fiescaped.i", "/P", "/E", "/EP", "/c", "/LD", "/FIheader.hpp",
      "/FUmodule.dll", "/Yupch.hpp", "/Fpunknown.pch", "/Zi", "/sourceDependencies", "/link", "/std:c++latest"})
    require(!d::resolve_msvc_native_compiler_arguments({opaque}, root).issue.empty(), "opaque inputs or raw driver controls bypassed MSVC admission");
  extra = {"/Foescaped.obj"};
  require(!d::make_native_compile_command(input, "msvc").valid(), "MSVC command publication accepted a user-owned output override");
  input.extraArguments = nullptr; options.pic = true;
  require(!d::make_native_compile_command(input, "msvc").valid(), "COFF compilation pretended to implement ELF PIC flags");
  options.pic = false;
  require(!d::make_native_compile_command(input, "unknown").valid(), "unknown compiler family silently became GNU");
  const auto expected = d::make_native_compile_command(input, "msvc").arguments;
  const auto repeat = [&] {
    for (unsigned iteration = 0; iteration < 100; ++iteration)
      if (d::make_native_compile_command(input, "msvc").arguments != expected) return false;
    return true;
  };
  auto left = std::async(std::launch::async, repeat); auto right = std::async(std::launch::async, repeat);
  require(left.get() && right.get(), "independent MSVC command construction shared mutable state");
  {
    const auto saved = options;
    input.retainAbiEvidence = true;
    require(d::make_native_compile_command(input, "msvc").msvcRuntime == n::NativeMsvcRuntime::dynamic,
        "release profile CRT was not retained as producer evidence");
    const auto savedPolicy = policy;
    policy = *resolve_msvc_compilation_policy("debug", SanitizerMode::None);
    require(d::make_native_compile_command(input, "msvc").msvcRuntime == n::NativeMsvcRuntime::dynamic_debug,
        "debug profile CRT was not retained as producer evidence");
    policy = savedPolicy;
    input.cStandard = n::CStandard::c17;
    std::vector<std::string> runtimeArguments;
    input.extraArguments = &runtimeArguments;
    runtimeArguments = {"/MT"};
    require(d::make_native_compile_command(input, "msvc").msvcRuntime == n::NativeMsvcRuntime::static_,
        "raw scalar CRT override was replaced by its profile default in producer evidence");
    runtimeArguments.clear();
    for (const auto &[runtime, flag] : {std::pair{n::NativeMsvcRuntime::dynamic, "/MD"},
        std::pair{n::NativeMsvcRuntime::dynamic_debug, "/MDd"},
        std::pair{n::NativeMsvcRuntime::static_, "/MT"},
        std::pair{n::NativeMsvcRuntime::static_debug, "/MTd"}})
    {
      for (const auto language : {n::NativeLanguage::c, n::NativeLanguage::cxx})
      {
        input.language = language; options.msvcRuntime = runtime;
        const auto selected = d::make_native_compile_command(input, "msvc");
        require(selected.valid() && contains(selected.arguments, flag) && selected.msvcRuntime == runtime,
            "typed C/C++ CRT requirement disappeared from its command or retained producer evidence");
        require(std::count_if(selected.arguments.begin(), selected.arguments.end(), [](const auto &arg) {
            return arg == "/MD" || arg == "/MDd" || arg == "/MT" || arg == "/MTd";
          }) == 1, "explicit CRT left a contradictory profile default in the command");
        const auto parsed = d::resolve_msvc_native_compiler_arguments({"/MD", flag}, root);
        require(parsed.issue.empty() && parsed.requirements.msvcRuntime == runtime,
            "last explicit CRT option was not represented semantically");
        runtimeArguments = {flag};
        require(d::make_native_compile_command(input, "msvc").valid(), "matching explicit CRT argument was rejected");
        runtimeArguments = {runtime == n::NativeMsvcRuntime::dynamic ? "/MT" : "/MD"};
        require(d::make_native_compile_command(input, "msvc").issue.find("msvc-runtime") != std::string::npos,
            "raw compiler argument silently replaced a declared CRT constraint");
        runtimeArguments.clear();
        require(d::make_native_compile_command(input, "gcc").issue.find("msvc-runtime") != std::string::npos,
            "GNU command silently ignored an MSVC CRT requirement");
      }
    }
    input.language = n::NativeLanguage::cxx;
    options.msvcRuntime = n::NativeMsvcRuntime::static_;
    sdkOptions = {"/MD"};
    require(d::make_native_compile_command(input, "msvc").issue.find("SDK compile options") != std::string::npos,
        "SDK CRT requirements were silently overwritten");
    sdkOptions.clear();
    d::MsvcCompilerEnvironment environment;
    environment.appendRequirements = d::resolve_msvc_environment_arguments("/MD", root).requirements;
    input.msvcEnvironment = &environment;
    require(d::make_native_compile_command(input, "msvc").issue.find("_CL_") != std::string::npos,
        "appended environment silently overrode the declared CRT");
    options.msvcRuntime = n::NativeMsvcRuntime::dynamic;
    require(d::make_native_compile_command(input, "msvc").valid() &&
        d::make_native_compile_command(input, "msvc").msvcRuntime == n::NativeMsvcRuntime::dynamic,
        "matching appended CRT requirement was rejected or omitted from producer evidence");
    options.msvcRuntime.reset();
    environment.appendRequirements = d::resolve_msvc_environment_arguments("/MTd", root).requirements;
    require(d::make_native_compile_command(input, "msvc").msvcRuntime == n::NativeMsvcRuntime::static_debug,
        "appended environment CRT override was replaced by its profile default in producer evidence");
    options.msvcRuntime.reset(); options.rtti = true;
    environment.appendRequirements = d::resolve_msvc_environment_arguments("/GR-", root).requirements;
    require(d::make_native_compile_command(input, "msvc").issue.find("rtti") != std::string::npos,
        "appended environment silently overrode an explicit RTTI requirement");
    input.msvcEnvironment = nullptr;
    options.msvcRuntime = static_cast<n::NativeMsvcRuntime>(999);
    require(d::make_native_compile_command(input, "msvc").issue.find("invalid msvc-runtime") != std::string::npos,
        "invalid typed CRT became a profile default");
    input.extraArguments = nullptr; options = saved;
  }
  input.sysroot = root / "GNU SDK";
  require(d::make_native_compile_command(input, "msvc").issue.find("native environment") != std::string::npos,
      "GNU sysroot was silently translated to an MSVC SDK");
  std::cout << checks << " MSVC command contract checks passed; no MSVC execution was performed\n";
}
