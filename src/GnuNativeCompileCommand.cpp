#include "GnuNativeCompileCommand.hpp"
#include "NativeCompileRequirements.hpp"
#include "NativeMacroDefinition.hpp"
#include <set>

namespace vix::engine::native::detail
{
  GnuNativeCompileCommand make_gnu_native_compile_command(const GnuNativeCompileInput &input)
  {
    GnuNativeCompileCommand result;
    if (!valid_native_warning_options(input.options.gnuWarningOptions, false) ||
        !valid_native_warning_options(input.options.msvcWarningOptions, true))
    { result.issue = "invalid or excessive native warning-options"; return result; }
    if (input.options.msvcRuntime)
    { result.issue = "msvc-runtime requires the MSVC compiler dialect"; return result; }
    if (const auto issue = native_compile_destinations_issue(input); !issue.empty())
    { result.issue = issue; return result; }
    const auto &output = input.destinations ? input.destinations->output : input.object;
    const auto &dependencyFile = input.destinations ? input.destinations->dependencyFile : input.depfile;
    auto &argv = result.arguments;
    auto &directories = result.includeDirectories;
    const bool isC = input.language == NativeLanguage::c;
    argv.emplace_back(input.compiler);
    if (!input.sysroot.empty()) argv.push_back("--sysroot=" + native_command_path(input.sysroot));
    directories.push_back(input.source.parent_path());
    if (isC)
      argv.push_back(input.cStandard == CStandard::c99 ? "-std=c99" : input.cStandard == CStandard::c11 ? "-std=c11" : "-std=c17");
    else argv.push_back(input.cxxStandard == CxxStandard::cxx23 ? "-std=c++23" : "-std=c++20");
    if (input.forceLanguage) argv.insert(argv.end(), {"-x", isC ? "c" : "c++"});
    argv.insert(argv.end(), input.policy.compileOptions.begin(), input.policy.compileOptions.end());
    if (input.options.pic.value_or(false)) argv.push_back("-fPIC");
    if (input.interproceduralOptimization)
      argv.push_back(*input.interproceduralOptimization ? "-flto" : "-fno-lto");
    std::set<std::string> seen;
    for (const auto &include : input.includes)
    {
      const auto directory = (input.projectRoot / std::filesystem::path{std::u8string{include.begin(), include.end()}}).lexically_normal();
      if (!seen.insert(native_command_path(directory)).second) continue;
      const bool system = input.systemIncludePaths && input.systemIncludePaths->contains(include);
      argv.insert(argv.end(), {system ? "-isystem" : "-I", native_command_path(directory)}); directories.push_back(directory);
    }
    if (input.sdkInclude && seen.insert(native_command_path(*input.sdkInclude)).second)
    { argv.insert(argv.end(), {"-I", native_command_path(*input.sdkInclude)}); directories.push_back(*input.sdkInclude); }
    for (const auto &definition : input.definitions) argv.push_back("-D" + definition);
    if (input.threads) argv.push_back("-pthread");
    for (const auto &option : input.sdkOptions)
      if (!isC || (option != "-fexceptions" && option != "-fno-exceptions" && option != "-frtti" && option != "-fno-rtti"))
        argv.push_back(option);
    if (!isC)
    {
      if (input.options.exceptions) argv.push_back(*input.options.exceptions ? "-fexceptions" : "-fno-exceptions");
      if (input.options.rtti) argv.push_back(*input.options.rtti ? "-frtti" : "-fno-rtti");
    }
    if (input.options.warnings == NativeWarningMode::strict)
      for (const auto option : gnu_strict_warning_options)
        if (!isC || option != "-Wnon-virtual-dtor") argv.emplace_back(option);
    if (input.options.warningsAsErrors) argv.push_back(*input.options.warningsAsErrors ? "-Werror" : "-Wno-error");
    argv.insert(argv.end(), input.options.gnuWarningOptions.begin(), input.options.gnuWarningOptions.end());
    if (input.options.assertions) argv.push_back(*input.options.assertions ? "-UNDEBUG" : "-DNDEBUG");
    if (input.extraArguments) argv.insert(argv.end(), input.extraArguments->begin(), input.extraArguments->end());
    if (input.extraIncludeDirectories) directories.insert(directories.end(), input.extraIncludeDirectories->begin(), input.extraIncludeDirectories->end());
    if (input.syntaxOnly) argv.insert(argv.end(), {"-fsyntax-only", native_command_path(input.source)});
    else argv.insert(argv.end(), {"-MD", "-MP", "-MF", native_command_path(dependencyFile), "-MQ", native_command_path(input.object),
        input.emission == NativeArtifactKind::preprocessed ? "-E" : input.emission == NativeArtifactKind::assembly ? "-S" : "-c",
        native_command_path(input.source), "-o", native_command_path(output)});
    if (input.retainAbiEvidence && !isC)
    {
      constexpr std::string_view abiMacro = "_GLIBCXX_USE_CXX11_ABI";
      const auto definition = [&](std::string_view text) {
        if (const auto value = native_macro_value(text, abiMacro))
          result.libstdcxxAbiOverride = *value == "0" || *value == "1" ? std::string{*value} : std::string{};
      };
      const auto arguments = [&](const std::vector<std::string> &group) {
        for (std::size_t index = 0; index < group.size(); ++index)
        {
          std::string_view argument = group[index];
          if (argument == "-D" || argument == "-U")
          {
            const bool undefine = argument == "-U";
            if (++index >= group.size()) break;
            argument = group[index];
            if (undefine)
            { if (native_macro_identifier(argument) == abiMacro) result.libstdcxxAbiOverride = ""; }
            else definition(argument);
          }
          else if (argument.starts_with("-D")) definition(argument.substr(2));
          else if (argument.starts_with("-U") && native_macro_identifier(argument.substr(2)) == abiMacro)
            result.libstdcxxAbiOverride = "";
        }
      };
      arguments(input.policy.compileOptions);
      for (const auto &value : input.definitions) definition(value);
      arguments(input.sdkOptions);
      if (input.extraArguments) arguments(*input.extraArguments);
    }
    return result;
  }
}
