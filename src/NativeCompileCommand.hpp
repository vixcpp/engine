#ifndef VIX_ENGINE_NATIVE_COMPILE_COMMAND_HPP
#define VIX_ENGINE_NATIVE_COMPILE_COMMAND_HPP

#include <vix/engine/CompilationPolicy.hpp>
#include <vix/engine/NativeProject.hpp>
#include <vix/engine/NativeBuildControls.hpp>
#include <vix/engine/DependencyFile.hpp>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace vix::engine::native::detail
{
  struct MsvcCompilerEnvironment;
  struct NativeCompileDestinations
  {
    std::filesystem::path output;
    std::filesystem::path dependencyFile;
  };
  // Borrowed semantic inputs, consumed synchronously. These routines construct
  // individual arguments; they perform no I/O, process launch or publication.
  struct NativeCompileCommandInput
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
    bool supportsCxx23{false};
    // Physical operation-owned destinations. The logical object identity above
    // remains the dependency target and stable command/cache identity.
    std::optional<NativeCompileDestinations> destinations{};
    std::filesystem::path sysroot{};
    // Already resolved environment lookup roots; never injected as /I options.
    const MsvcCompilerEnvironment *msvcEnvironment{nullptr};
    // Names are the same owned source locators as includes; this classification
    // changes compiler diagnostics, never dependency or namespace observation.
    const std::set<std::string> *systemIncludePaths{nullptr};
    // Optional producer evidence; ordinary builds need no additional scan.
    bool retainAbiEvidence{false};
  };

  inline std::string_view native_compile_destinations_issue(const NativeCompileCommandInput &input)
  {
    if (!input.destinations) return {};
    if (input.syntaxOnly) return "syntax-only compilation cannot materialize output files";
    if (input.destinations->output.empty() || input.destinations->dependencyFile.empty())
      return "native compilation requires both physical output and dependency destinations";
    return {};
  }

  struct NativeCompileCommand
  {
    std::vector<std::string> arguments;
    std::vector<std::filesystem::path> includeDirectories;
    CompilerDependencyFormat dependencyFormat{CompilerDependencyFormat::make};
    std::vector<std::filesystem::path> auxiliaryOutputs;
    std::string issue;
    std::optional<NativeMsvcRuntime> msvcRuntime{};
    // Absent: use the observed compiler default. Empty: an override exists but
    // its scalar ABI cannot be established from the controlled command line.
    std::optional<std::string> libstdcxxAbiOverride{};
    [[nodiscard]] bool valid() const noexcept { return issue.empty() && !arguments.empty(); }
  };

  inline std::string native_command_path(const std::filesystem::path &path)
  { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }

  [[nodiscard]] NativeCompileCommand make_native_compile_command(const NativeCompileCommandInput &input,
      std::string_view family);
}
#endif
