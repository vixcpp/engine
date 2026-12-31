#include "../src/GnuNativeCompileCommand.hpp"
#include <vix/engine/NativeCompileUsage.hpp>
#include <algorithm>
#include <cstdlib>
#include <iostream>
namespace n = vix::engine::native;
namespace fs = std::filesystem;
using namespace vix::engine;
namespace
{
  std::string text(const fs::path &path)
  { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
}
int main()
{
  require(!n::native_compile_usage_arguments({}, n::NativeLanguage::cxx, "unavailable").valid(),
      "scalar usage query accepted an unknown compiler dialect");
  require(!n::native_compile_usage_arguments({}, static_cast<n::NativeLanguage>(999), "gcc").valid(),
      "scalar usage query accepted an unknown source language");
  for (const auto *family : {"gcc", "clang", "apple-clang", "msvc"})
  {
    const auto empty = n::native_compile_usage_arguments({}, n::NativeLanguage::cxx, family);
    require(empty.valid() && empty.arguments.empty() && empty.earlyArguments.empty(),
        "scalar usage query invented a profile, compiler option or file input");
  }
  n::NativeCompileOptions invalidUsage;
  invalidUsage.warnings = static_cast<n::NativeWarningMode>(999);
  require(!n::native_compile_usage_arguments(invalidUsage, n::NativeLanguage::cxx, "gcc").valid(),
      "scalar usage query silently accepted an invalid warning policy");
  const fs::path root{u8"virtual project \u00e9 \u03a9"};
  const auto source = root / "src/code.input";
  const auto object = root / "objects/code.o";
  const auto depfile = root / "objects/code.o.d";
  const fs::path unicodeInclude{u8"include \u00e9 \u03a9"};
  const std::vector<std::string> includes{"include", "./include", "sdk with spaces", text(unicodeInclude)};
  const std::vector<std::string> definitions{"VALUE=41", "TEXT=\"literal;$<CONFIG>\""};
  const std::vector<std::string> sdkOptions{"-fno-exceptions", "-fno-rtti", "-fno-strict-aliasing"};
  n::NativeCompileOptions options;
  options.pic = true; options.exceptions = false; options.rtti = false;
  options.warnings = n::NativeWarningMode::strict; options.warningsAsErrors = false;
  const auto policy = resolve_gnu_compilation_policy("release", SanitizerMode::None);
  auto command = n::detail::make_gnu_native_compile_command({
      .compiler = "configured compiler", .language = n::NativeLanguage::cxx, .forceLanguage = true,
      .cxxStandard = n::CxxStandard::cxx23, .cStandard = n::CStandard::c11,
      .policy = policy, .options = options, .threads = true,
      .includes = includes, .definitions = definitions, .sdkOptions = sdkOptions,
      .projectRoot = root, .source = source, .object = object, .depfile = depfile,
      .sdkInclude = root / "include"});
  std::vector<std::string> expected{"configured compiler", "-std=c++23", "-x", "c++",
      "-O3", "-DNDEBUG", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Woverloaded-virtual",
      "-Wformat-security", "-Wimplicit-fallthrough", "-fPIC",
      "-I", text(root / "include"), "-I", text(root / "sdk with spaces"), "-I", text(root / unicodeInclude),
      "-DVALUE=41", "-DTEXT=\"literal;$<CONFIG>\"", "-pthread",
      "-fno-exceptions", "-fno-rtti", "-fno-strict-aliasing", "-fno-exceptions", "-fno-rtti",
      "-Wconversion", "-Wsign-conversion", "-Wfloat-conversion", "-Wshadow", "-Wunused-parameter",
      "-Wnon-virtual-dtor", "-Wpedantic", "-Wformat=2", "-Wno-error", "-MD", "-MP", "-MF", text(depfile),
      "-MQ", text(object), "-c", text(source), "-o", text(object)};
  require(command.arguments == expected, "GNU object command changed its ordered argument contract");
  require(command.includeDirectories == std::vector<fs::path>{source.parent_path(), root / "include", root / "sdk with spaces", root / unicodeInclude},
      "compiler search observations lost implicit search or deduplication");
  const auto cPolicy = resolve_gnu_compilation_policy("debug", SanitizerMode::AddressUndefined,
      DefaultWarningMode::Enabled, CompilationLanguage::C);
  command = n::detail::make_gnu_native_compile_command({
      .compiler = "configured C compiler", .language = n::NativeLanguage::c, .forceLanguage = false,
      .cxxStandard = n::CxxStandard::cxx23, .cStandard = n::CStandard::c11,
      .policy = cPolicy, .options = options, .threads = true,
      .includes = includes, .definitions = definitions, .sdkOptions = sdkOptions,
      .projectRoot = root, .source = source, .object = object, .depfile = depfile,
      .sdkInclude = root / "nonexistent provided SDK include"});
  require(command.arguments[1] == "-std=c11", "C language standard was lost");
  for (const auto *flag : {"-x", "-fno-exceptions", "-fno-rtti", "-Wnon-virtual-dtor", "-Woverloaded-virtual"})
    require(std::find(command.arguments.begin(), command.arguments.end(), flag) == command.arguments.end(), "C received a C++-only command argument");
  require(std::find(command.arguments.begin(), command.arguments.end(), "-fsanitize=address,undefined") != command.arguments.end(),
      "combined sanitizer policy was lost");
  require(command.includeDirectories.back() == root / "nonexistent provided SDK include", "pure command construction consulted the filesystem");
  command = n::detail::make_gnu_native_compile_command({
      .compiler = "configured compiler", .language = n::NativeLanguage::cxx, .forceLanguage = false,
      .cxxStandard = n::CxxStandard::cxx23, .cStandard = n::CStandard::c17, .policy = policy, .options = options, .threads = false,
      .includes = includes, .definitions = definitions, .sdkOptions = sdkOptions,
      .projectRoot = root, .source = source, .object = object, .depfile = depfile,
      .sdkInclude = std::nullopt, .syntaxOnly = true});
  require(std::find(command.arguments.begin(), command.arguments.end(), "-fsyntax-only") != command.arguments.end(),
      "negative compiler command did not request syntax analysis");
  for (const auto *flag : {"-o", "-c", "-MD", "-MP", "-MF", "-MQ"})
    require(std::find(command.arguments.begin(), command.arguments.end(), flag) == command.arguments.end(),
        "negative compiler command produced persistent build outputs");

  {
    const auto physical = root / "owned temporary output.o", evidence = root / "owned temporary evidence.d";
    n::detail::NativeCompileCommandInput staged{
        .compiler = "configured compiler", .language = n::NativeLanguage::cxx, .forceLanguage = false,
        .cxxStandard = n::CxxStandard::cxx20, .cStandard = n::CStandard::c17, .policy = policy, .options = options, .threads = false,
        .includes = includes, .definitions = definitions, .sdkOptions = sdkOptions,
        .projectRoot = root, .source = source, .object = object, .depfile = depfile,
        .sdkInclude = std::nullopt, .destinations = n::detail::NativeCompileDestinations{physical, evidence}};
    const auto materialized = n::detail::make_gnu_native_compile_command(staged);
    const auto argument = [&](const char *flag) {
      const auto found = std::find(materialized.arguments.begin(), materialized.arguments.end(), flag);
      require(found != materialized.arguments.end() && found + 1 != materialized.arguments.end(), "materialized GNU output option is missing");
      return *(found + 1);
    };
    require(materialized.valid() && argument("-o") == text(physical) && argument("-MF") == text(evidence) &&
        argument("-MQ") == text(object), "GNU materialization changed its stable dependency target or physical destinations");
    staged.sysroot = root / "SDK root";
    const auto rooted = n::detail::make_gnu_native_compile_command(staged);
    require(rooted.valid() && rooted.arguments[1] == "--sysroot=" + text(staged.sysroot),
        "structured sysroot did not reach the physical compile command as one argument");
    std::vector<std::string> abiArguments{"-D_GLIBCXX_USE_CXX11_ABI=0"};
    staged.extraArguments = &abiArguments;
    require(!n::detail::make_gnu_native_compile_command(staged).libstdcxxAbiOverride,
        "ordinary command construction retained unrequested ABI evidence");
    staged.retainAbiEvidence = true;
    for (const auto &[argument, value] : {
        std::pair{"-D_GLIBCXX_USE_CXX11_ABI=0", "0"},
        std::pair{"-D_GLIBCXX_USE_CXX11_ABI=1", "1"},
        std::pair{"-D_GLIBCXX_USE_CXX11_ABI", "1"},
        std::pair{"-D_GLIBCXX_USE_CXX11_ABI=(1)", ""},
        std::pair{"-D_GLIBCXX_USE_CXX11_ABI(x)=0", ""},
        std::pair{"-U_GLIBCXX_USE_CXX11_ABI", ""}})
    {
      abiArguments = {argument};
      const auto observed = n::detail::make_gnu_native_compile_command(staged);
      require(observed.valid() && observed.libstdcxxAbiOverride == value,
          "retained GNU ABI evidence invented or lost a scalar command-line setting");
    }
    abiArguments = {"-D", "_GLIBCXX_USE_CXX11_ABI=0", "-D_GLIBCXX_USE_CXX11_ABI=1"};
    require(n::detail::make_gnu_native_compile_command(staged).libstdcxxAbiOverride == "1",
        "retained GNU ABI evidence lost significant definition order");
    abiArguments = {"-D_GLIBCXX_USE_CXX11_ABI_OTHER=0"};
    require(!n::detail::make_gnu_native_compile_command(staged).libstdcxxAbiOverride,
        "an unrelated macro changed retained ABI evidence");
    staged.language = n::NativeLanguage::c;
    abiArguments = {"-D_GLIBCXX_USE_CXX11_ABI=0"};
    require(!n::detail::make_gnu_native_compile_command(staged).libstdcxxAbiOverride,
        "C compilation invented a libstdc++ ABI setting");
    staged.language = n::NativeLanguage::cxx;
    staged.destinations->output.clear();
    require(n::detail::make_gnu_native_compile_command(staged).issue.find("both physical") != std::string::npos,
        "incomplete GNU materialization destinations were accepted");
    staged.destinations = n::detail::NativeCompileDestinations{physical, evidence}; staged.syntaxOnly = true;
    require(n::detail::make_gnu_native_compile_command(staged).issue.find("syntax-only") != std::string::npos,
        "syntax-only checking silently ignored explicit output destinations");
  }

  for (const bool enabled : {true, false})
  {
    const auto ipo = n::detail::make_gnu_native_compile_command({
        .compiler = "configured compiler", .language = n::NativeLanguage::cxx, .forceLanguage = false,
        .cxxStandard = n::CxxStandard::cxx23, .cStandard = n::CStandard::c17, .policy = policy, .options = options, .threads = false,
        .includes = includes, .definitions = definitions, .sdkOptions = sdkOptions,
        .projectRoot = root, .source = source, .object = object, .depfile = depfile,
        .sdkInclude = std::nullopt, .interproceduralOptimization = enabled});
    require(std::find(ipo.arguments.begin(), ipo.arguments.end(), enabled ? "-flto" : "-fno-lto") != ipo.arguments.end(),
        "explicit IPO policy was lost during command construction");
  }

}
