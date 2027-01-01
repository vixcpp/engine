#ifndef VIX_ENGINE_NATIVE_RUNTIME_HPP
#define VIX_ENGINE_NATIVE_RUNTIME_HPP
#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/ArtifactPublication.hpp>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
namespace vix::engine::process { struct Command; }
namespace vix::engine::native
{
  struct NativeBuildPlan;
  struct NativeToolchainEnvironment;
  // Carry the selected Windows developer runtime PATH into a program without
  // closing its environment or copying compiler-only variables. Explicit child
  // PATH overrides and inheritance remain authoritative. Other OSes are a no-op.
  [[nodiscard]] bool prepare_native_tool_runtime_environment(process::Command &command,
      std::optional<NativeOperatingSystem> platform, const NativeToolchainEnvironment &tools,
      std::string &issue);
  // Describe one planned artifact's relocatable runtime closure. No filesystem
  // access or publication occurs here; the normal publisher revalidates bytes.
  // Successful absence of runtime requirements returns an empty bundle.
  [[nodiscard]] std::optional<SdkRuntimeBundle> project_native_runtime_bundle(
      const NativeBuildPlan &plan, const std::filesystem::path &artifact, std::string &issue);
  // Observed image metadata, normalized from the existing ELF/Mach-O/PE readers.
  // This is neither a loader, an ABI guarantee nor permission to open references.
  struct NativeRuntimeInfo
  {
    bool sharedLibrary{false};
    std::optional<std::string> name{};
    std::vector<std::string> dependencies{}, weakDependencies{};
    // Native records: ELF can combine paths in one colon-separated record.
    std::vector<std::string> searchPaths{};
  };
  [[nodiscard]] std::optional<NativeRuntimeInfo> inspect_native_runtime(
      const std::filesystem::path &file, const NativeSourcePlatform &platform, std::string &issue);

  [[nodiscard]] bool native_runtime_has_search_path(const NativeRuntimeInfo &image,
      const NativeSourcePlatform &platform, std::string_view path);

  // Recognized platform runtime family, not availability or SDK authentication.
  // Android API-specific providers require the selected NDK stub observations.
  [[nodiscard]] bool native_platform_runtime_name(std::string_view name, const NativeSourcePlatform &platform);

  enum class NativeRuntimeSearchOrder { prepend, append };
  // Pure child-environment composition. Directory paths must already be absolute
  // in the execution environment. No filesystem, environment mutation or process.
  // Empty/absent existing lists do not introduce a current-directory component.
  [[nodiscard]] std::optional<std::pair<std::string, std::string>> native_runtime_search_path(
      NativeOperatingSystem platform, std::span<const std::filesystem::path> directories,
      std::optional<std::string_view> existing, std::string &issue,
      NativeRuntimeSearchOrder order = NativeRuntimeSearchOrder::prepend);
  // Compose a child-only loader environment, preserving explicit overrides and
  // the command's inheritance policy. Failure leaves the command unchanged.
  [[nodiscard]] bool prepare_native_runtime_environment(process::Command &command,
      std::optional<NativeOperatingSystem> platform, std::span<const std::filesystem::path> directories,
      std::string &issue, NativeRuntimeSearchOrder order = NativeRuntimeSearchOrder::prepend);
}
#endif
