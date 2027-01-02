#ifndef VIX_ENGINE_MSVC_NATIVE_COMPILE_COMMAND_HPP
#define VIX_ENGINE_MSVC_NATIVE_COMPILE_COMMAND_HPP
#include "NativeCompileCommand.hpp"
#include "MsvcNativeEnvironment.hpp"
#include "NativeCompileRequirements.hpp"
#include "NativeMsvcWarnings.hpp"
#include <vix/engine/NativeCompileUsage.hpp>
#include <algorithm>
#include <set>

namespace vix::engine::native::detail
{
  inline NativeCompileCommand make_msvc_native_compile_command(const NativeCompileCommandInput &input)
  {
    NativeCompileCommand result;
    const auto usage = native_compile_usage_arguments(input.options, input.language, "msvc");
    if (!usage.valid()) { result.issue = usage.issue; return result; }
    if (!input.sysroot.empty())
    { result.issue = "MSVC SDK selection requires its native environment, not a GNU sysroot option"; return result; }
    if (const auto issue = native_compile_destinations_issue(input); !issue.empty())
    { result.issue = issue; return result; }
    if (input.msvcEnvironment && !input.msvcEnvironment->valid())
    { result.issue = input.msvcEnvironment->issue; return result; }
    const auto policy = resolve_msvc_native_compiler_arguments(input.policy.compileOptions, input.projectRoot);
    if (!policy.issue.empty() || !policy.includeDirectories.empty())
    { result.issue = "MSVC compile policy requires its native scalar options; include roots must be declared separately"; return result; }
    const auto sdk = resolve_msvc_native_compiler_arguments(input.sdkOptions, input.projectRoot);
    if (!sdk.issue.empty()) { result.issue = "MSVC SDK compile options: " + sdk.issue; return result; }
    const auto extra = input.extraArguments ? resolve_msvc_native_compiler_arguments(*input.extraArguments, input.projectRoot) : NativeCompilerArguments{};
    if (!extra.issue.empty()) { result.issue = extra.issue; return result; }
    // Explicit requirements are constraints. Profile defaults are deliberately
    // excluded: a declared CRT can override a profile's default without conflict.
    auto requirements = input.options;
    const auto merge = [&](const NativeCompileOptions &other, std::string_view origin) {
      if (const auto conflict = merge_compile_options(other, requirements, input.language != NativeLanguage::c, false))
      {
        result.issue = std::string{origin} + " contradicts explicit compile requirement: " + std::string{*conflict};
        return false;
      }
      return true;
    };
    if (!merge(sdk.requirements, "SDK compile options") || !merge(extra.requirements, "compiler arguments") ||
        (input.msvcEnvironment && !merge(input.msvcEnvironment->appendRequirements, "_CL_"))) return result;
    // CL precedes the command's mandatory profile policy; _CL_ follows it.
    // Reuse the resolved constraints rather than inferring the CRT from a
    // profile name or from the eventual artifact's filename.
    if (input.retainAbiEvidence)
      result.msvcRuntime = requirements.msvcRuntime ? requirements.msvcRuntime : policy.requirements.msvcRuntime;
    const auto &output = input.destinations ? input.destinations->output : input.object;
    const auto &dependencyFile = input.destinations ? input.destinations->dependencyFile : input.depfile;
    result.dependencyFormat = CompilerDependencyFormat::msvc_source_dependencies;
    const bool isC = input.language == NativeLanguage::c;
    if ((isC && input.cStandard == CStandard::c99) || (!isC && input.cxxStandard == CxxStandard::cxx23 && !input.supportsCxx23))
    { result.issue = "selected language standard is unavailable in the observed MSVC toolchain"; return result; }
    if (input.emission != NativeArtifactKind::object && input.emission != NativeArtifactKind::assembly &&
        input.emission != NativeArtifactKind::preprocessed)
    { result.issue = "MSVC compile task requires an object, assembly listing or preprocessed output"; return result; }
    auto &arguments = result.arguments;
    arguments = {std::string{input.compiler}, "/nologo", std::string{native_msvc_source_encoding_option}, "/FC", isC ? "/TC" : "/TP"};
    arguments.push_back(isC ? input.cStandard == CStandard::c11 ? "/std:c11" : "/std:c17" :
        input.cxxStandard == CxxStandard::cxx23 ? "/std:c++23" : "/std:c++20");
    if (!isC) arguments.emplace_back("/permissive-");
    for (const auto &option : input.policy.compileOptions)
    {
      const bool runtime = option == "/MD" || option == "/MDd" || option == "/MT" || option == "/MTd" ||
          option == "-MD" || option == "-MDd" || option == "-MT" || option == "-MTd";
      // Do not provoke MSVC's conflicting-option diagnostic just to override
      // the default. The explicit option keeps its original position below.
      const auto enablesWarning = [&](std::string_view enabled) {
        return enabled.size() == 7 && enabled.substr(3) == std::string_view{option}.substr(3);
      };
      const bool explicitlyEnabledWarning = option.size() == 7 && option.starts_with("/wd") &&
          (std::find(requirements.msvcWarningOptions.begin(), requirements.msvcWarningOptions.end(), "/Wall") !=
               requirements.msvcWarningOptions.end() ||
           std::any_of(requirements.msvcWarningOptions.begin(), requirements.msvcWarningOptions.end(), enablesWarning) ||
           (requirements.warnings == NativeWarningMode::strict &&
            std::any_of(msvc_strict_warning_options.begin(), msvc_strict_warning_options.end(), enablesWarning)));
      // An explicit enabling policy must not retain a contradictory default
      // suppression. No warning is disabled to accommodate another toolchain.
      const bool explicitWarningLevel = option == "/W4" &&
          (requirements.warnings == NativeWarningMode::strict ||
           std::find(requirements.msvcWarningOptions.begin(), requirements.msvcWarningOptions.end(), "/Wall") !=
               requirements.msvcWarningOptions.end());
      if ((!runtime || !requirements.msvcRuntime) && !explicitlyEnabledWarning && !explicitWarningLevel) arguments.push_back(option);
    }
    if (input.interproceduralOptimization) arguments.push_back(*input.interproceduralOptimization ? "/GL" : "/GL-");
    result.includeDirectories.push_back(input.source.parent_path());
    if (input.msvcEnvironment)
      result.includeDirectories.insert(result.includeDirectories.end(), input.msvcEnvironment->prependIncludes.begin(),
          input.msvcEnvironment->prependIncludes.end());
    std::set<std::filesystem::path> seen;
    const auto include = [&](const std::filesystem::path &directory, bool system = false) {
      if (seen.insert(directory).second)
      { arguments.push_back((system ? "/external:I" : "/I") + native_command_path(directory)); result.includeDirectories.push_back(directory); }
    };
    bool external = false;
    for (const auto &directory : input.includes)
    {
      const bool system = input.systemIncludePaths && input.systemIncludePaths->contains(directory);
      include(input.projectRoot / std::filesystem::path{std::u8string{directory.begin(), directory.end()}}, system);
      external = external || system;
    }
    if (external) arguments.push_back("/external:W0");
    if (input.sdkInclude) include(*input.sdkInclude);
    for (const auto &definition : input.definitions) arguments.push_back("/D" + definition);
    arguments.insert(arguments.end(), sdk.arguments.begin(), sdk.arguments.end());
    result.includeDirectories.insert(result.includeDirectories.end(), sdk.includeDirectories.begin(), sdk.includeDirectories.end());
    arguments.insert(arguments.end(), usage.arguments.begin(), usage.arguments.end());
    arguments.insert(arguments.end(), extra.arguments.begin(), extra.arguments.end());
    result.includeDirectories.insert(result.includeDirectories.end(), extra.includeDirectories.begin(), extra.includeDirectories.end());
    if (input.extraIncludeDirectories)
      result.includeDirectories.insert(result.includeDirectories.end(), input.extraIncludeDirectories->begin(), input.extraIncludeDirectories->end());
    if (input.msvcEnvironment)
      for (const auto *group : {&input.msvcEnvironment->appendIncludes, &input.msvcEnvironment->systemIncludes})
        result.includeDirectories.insert(result.includeDirectories.end(), group->begin(), group->end());
    if (input.syntaxOnly) arguments.push_back("/Zs");
    else
    {
      arguments.insert(arguments.end(), {"/sourceDependencies", native_command_path(dependencyFile)});
      if (input.emission == NativeArtifactKind::preprocessed)
        arguments.insert(arguments.end(), {"/P", "/Fi" + native_command_path(output)});
      else if (input.emission == NativeArtifactKind::assembly)
      {
        auto auxiliary = output; auxiliary += ".obj";
        arguments.insert(arguments.end(), {"/c", "/FA", "/Fa" + native_command_path(output), "/Fo" + native_command_path(auxiliary)});
        result.auxiliaryOutputs.push_back(auxiliary);
      }
      else arguments.insert(arguments.end(), {"/c", "/Fo" + native_command_path(output)});
    }
    arguments.push_back(native_command_path(input.source));
    return result;
  }
}
#endif
