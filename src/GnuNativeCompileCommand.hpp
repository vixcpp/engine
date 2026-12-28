#ifndef VIX_ENGINE_GNU_NATIVE_COMPILE_COMMAND_HPP
#define VIX_ENGINE_GNU_NATIVE_COMPILE_COMMAND_HPP

#include <vix/engine/CompilationPolicy.hpp>
#include <vix/engine/NativeProject.hpp>
#include <vix/engine/NativeBuildControls.hpp>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vix::engine::native::detail
{
  // Borrowed validated context, consumed synchronously. This layer constructs
  // argv and search observations; it neither reads files nor runs a process.
  struct GnuNativeCompileInput
  {
    std::string_view compiler;
    NativeLanguage language;
    bool forceLanguage;
    CxxStandard cxxStandard;
    CStandard cStandard;
    const CompilationPolicy &policy;
    const NativeCompileOptions &options;
    bool threads;
    const std::vector<std::string> &includes;
    const std::vector<std::string> &definitions;
    const std::vector<std::string> &sdkOptions;
    const std::filesystem::path &projectRoot;
    const std::filesystem::path &source;
    const std::filesystem::path &object;
    const std::filesystem::path &depfile;
    std::optional<std::filesystem::path> sdkInclude;
    bool syntaxOnly{false};
    std::optional<bool> interproceduralOptimization{};
    NativeArtifactKind emission{NativeArtifactKind::object};
    const std::vector<std::string> *extraArguments{nullptr};
    const std::vector<std::filesystem::path> *extraIncludeDirectories{nullptr};
  };

  struct GnuNativeCompileCommand
  {
    std::vector<std::string> arguments;
    std::vector<std::filesystem::path> includeDirectories;
  };

  [[nodiscard]] GnuNativeCompileCommand make_gnu_native_compile_command(const GnuNativeCompileInput &input);
}
#endif
