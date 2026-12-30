#ifndef VIX_ENGINE_MSVC_NATIVE_COMPILE_COMMAND_HPP
#define VIX_ENGINE_MSVC_NATIVE_COMPILE_COMMAND_HPP
#include "NativeCompileCommand.hpp"
#include "MsvcNativeEnvironment.hpp"
#include <set>

namespace vix::engine::native::detail
{
  inline NativeCompileCommand make_msvc_native_compile_command(const NativeCompileCommandInput &input)
  {
    NativeCompileCommand result;
    if (!input.sysroot.empty())
    { result.issue = "MSVC SDK selection requires its native environment, not a GNU sysroot option"; return result; }
    if (const auto issue = native_compile_destinations_issue(input); !issue.empty())
    { result.issue = issue; return result; }
    if (input.msvcEnvironment && !input.msvcEnvironment->valid())
    { result.issue = input.msvcEnvironment->issue; return result; }
    const auto policy = resolve_msvc_native_compiler_arguments(input.policy.compileOptions, input.projectRoot);
    if (!policy.issue.empty() || !policy.includeDirectories.empty())
    { result.issue = "MSVC compile policy requires its native scalar options; include roots must be declared separately"; return result; }
    const auto &output = input.destinations ? input.destinations->output : input.object;
    const auto &dependencyFile = input.destinations ? input.destinations->dependencyFile : input.depfile;
    result.dependencyFormat = CompilerDependencyFormat::msvc_source_dependencies;
    const bool isC = input.language == NativeLanguage::c;
    if ((isC && input.cStandard == CStandard::c99) || (!isC && input.cxxStandard == CxxStandard::cxx23 && !input.supportsCxx23))
    { result.issue = "selected language standard is unavailable in the observed MSVC toolchain"; return result; }
    if (input.options.pic.value_or(false))
    { result.issue = "explicit PIC is not an MSVC COFF compilation policy"; return result; }
    if (input.emission != NativeArtifactKind::object && input.emission != NativeArtifactKind::assembly &&
        input.emission != NativeArtifactKind::preprocessed)
    { result.issue = "MSVC compile task requires an object, assembly listing or preprocessed output"; return result; }
    auto &arguments = result.arguments;
    arguments = {std::string{input.compiler}, "/nologo", "/utf-8", "/FC", isC ? "/TC" : "/TP"};
    arguments.push_back(isC ? input.cStandard == CStandard::c11 ? "/std:c11" : "/std:c17" :
        input.cxxStandard == CxxStandard::cxx23 ? "/std:c++23" : "/std:c++20");
    arguments.insert(arguments.end(), input.policy.compileOptions.begin(), input.policy.compileOptions.end());
    if (input.interproceduralOptimization) arguments.push_back(*input.interproceduralOptimization ? "/GL" : "/GL-");
    result.includeDirectories.push_back(input.source.parent_path());
    if (input.msvcEnvironment)
      result.includeDirectories.insert(result.includeDirectories.end(), input.msvcEnvironment->prependIncludes.begin(),
          input.msvcEnvironment->prependIncludes.end());
    std::set<std::filesystem::path> seen;
    const auto include = [&](const std::filesystem::path &directory) {
      if (seen.insert(directory).second)
      { arguments.push_back("/I" + native_command_path(directory)); result.includeDirectories.push_back(directory); }
    };
    for (const auto &directory : input.includes) include(input.projectRoot / std::filesystem::path{std::u8string{directory.begin(), directory.end()}});
    if (input.sdkInclude) include(*input.sdkInclude);
    for (const auto &definition : input.definitions) arguments.push_back("/D" + definition);
    const auto sdk = resolve_msvc_native_compiler_arguments(input.sdkOptions, input.projectRoot);
    if (!sdk.issue.empty()) { result.issue = "MSVC SDK compile options: " + sdk.issue; result.arguments.clear(); return result; }
    arguments.insert(arguments.end(), sdk.arguments.begin(), sdk.arguments.end());
    result.includeDirectories.insert(result.includeDirectories.end(), sdk.includeDirectories.begin(), sdk.includeDirectories.end());
    if (!isC)
    {
      if (input.options.exceptions) arguments.push_back(*input.options.exceptions ? "/EHsc" : "/EHs-c-");
      if (input.options.rtti) arguments.push_back(*input.options.rtti ? "/GR" : "/GR-");
    }
    if (input.options.warnings == NativeWarningMode::strict) arguments.push_back("/Wall");
    if (input.options.warningsAsErrors) arguments.push_back(*input.options.warningsAsErrors ? "/WX" : "/WX-");
    if (input.options.assertions) arguments.push_back(*input.options.assertions ? "/UNDEBUG" : "/DNDEBUG");
    if (input.extraArguments)
    {
      const auto extra = resolve_msvc_native_compiler_arguments(*input.extraArguments, input.projectRoot);
      if (!extra.issue.empty()) { result.issue = extra.issue; result.arguments.clear(); return result; }
      arguments.insert(arguments.end(), extra.arguments.begin(), extra.arguments.end());
      result.includeDirectories.insert(result.includeDirectories.end(), extra.includeDirectories.begin(), extra.includeDirectories.end());
    }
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
