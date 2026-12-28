#include "../src/GnuNativeCompileCommand.hpp"
#include <algorithm>
#include <cstdlib>
#include <iostream>
namespace n = vix::engine::native;
namespace fs = std::filesystem;
using namespace vix::engine;
namespace
{
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
}
int main()
{
  const fs::path root = "virtual project";
  const auto source = root / "src/code.input";
  const auto object = root / "objects/code.o";
  const auto depfile = root / "objects/code.o.d";
  const std::vector<std::string> includes{"include", "./include", "sdk with spaces"};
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
      "-I", (root / "include").string(), "-I", (root / "sdk with spaces").string(),
      "-DVALUE=41", "-DTEXT=\"literal;$<CONFIG>\"", "-pthread",
      "-fno-exceptions", "-fno-rtti", "-fno-strict-aliasing", "-fno-exceptions", "-fno-rtti",
      "-Wconversion", "-Wsign-conversion", "-Wfloat-conversion", "-Wshadow", "-Wunused-parameter",
      "-Wnon-virtual-dtor", "-Wpedantic", "-Wno-error", "-MD", "-MP", "-MF", depfile.string(),
      "-MQ", object.string(), "-c", source.string(), "-o", object.string()};
  require(command.arguments == expected, "GNU object command changed its ordered argument contract");
  require(command.includeDirectories == std::vector<fs::path>{source.parent_path(), root / "include", root / "sdk with spaces"},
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
      .compiler = "configured compiler", .language = n::NativeLanguage::cxx,
      .cxxStandard = n::CxxStandard::cxx23, .policy = policy, .options = options,
      .includes = includes, .definitions = definitions, .sdkOptions = sdkOptions,
      .projectRoot = root, .source = source, .object = object, .depfile = depfile,
      .syntaxOnly = true});
  require(std::find(command.arguments.begin(), command.arguments.end(), "-fsyntax-only") != command.arguments.end(),
      "negative compiler command did not request syntax analysis");
  for (const auto *flag : {"-o", "-c", "-MD", "-MP", "-MF", "-MQ"})
    require(std::find(command.arguments.begin(), command.arguments.end(), flag) == command.arguments.end(),
        "negative compiler command produced persistent build outputs");

  for (const bool enabled : {true, false})
  {
    const auto ipo = n::detail::make_gnu_native_compile_command({
        .compiler = "configured compiler", .language = n::NativeLanguage::cxx,
        .cxxStandard = n::CxxStandard::cxx23, .policy = policy, .options = options,
        .includes = includes, .definitions = definitions, .sdkOptions = sdkOptions,
        .projectRoot = root, .source = source, .object = object, .depfile = depfile,
        .interproceduralOptimization = enabled});
    require(std::find(ipo.arguments.begin(), ipo.arguments.end(), enabled ? "-flto" : "-fno-lto") != ipo.arguments.end(),
        "explicit IPO policy was lost during command construction");
  }

}
