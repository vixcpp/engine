#ifndef VIX_ENGINE_NATIVE_LTO_TOOLS_HPP
#define VIX_ENGINE_NATIVE_LTO_TOOLS_HPP
#include <vix/engine/NativeBuildPlanner.hpp>
#include <map>
#include <optional>
#include <cstdint>
namespace vix::engine { class InputFingerprintSession; }
namespace vix::engine::native::detail
{
  [[nodiscard]] std::optional<NativeConfigurationInput> observe_native_tool_file(
      const std::filesystem::path &path, InputFingerprintSession &fingerprints,
      std::optional<std::uintmax_t> maximumBytes = {});
  [[nodiscard]] std::string native_tool_input_identity(const NativeConfigurationInput &input);

  struct NativeLtoTools
  {
    std::vector<NativeConfigurationInput> inputs;
    std::string identity;
    std::string issue;
    std::map<std::filesystem::path, std::string> observations;
    [[nodiscard]] bool valid() const noexcept { return issue.empty() && !identity.empty(); }
  };
  // Shared driver-command observation. Ordinary compiler probes bind executable
  // identities through ToolIdentity and the caller's fingerprint session; LTO
  // additionally retains configuration-file SHA identities for publication.
  // Printed commands remain evidence and are never executed.
  [[nodiscard]] NativeLtoTools observe_native_driver_tools(std::string_view compiler,
      NativeLanguage language, const std::filesystem::path &projectRoot,
      const std::vector<std::string> &linkOptions, bool linking, bool interprocedural,
      std::string_view compilerFamily, std::string_view compilerTarget,
      const process::ObservationOptions *observation, InputFingerprintSession *fingerprints = nullptr,
      const NativeToolchainEnvironment *environment = nullptr,
      const std::filesystem::path &sysroot = {},
      NativeArtifactKind emission = NativeArtifactKind::object);
  // Observe compiler-owned commands without compiling a user source. Printed
  // commands are data, never executed. Input bytes bind the actual selected
  // frontend and, for linking, its LTO plugin/backend to the native plan.
  [[nodiscard]] NativeLtoTools observe_native_lto_tools(std::string_view compiler,
      NativeLanguage language, const std::filesystem::path &projectRoot,
      const std::vector<std::string> &linkOptions, bool linking,
      const process::ObservationOptions *observation, InputFingerprintSession *fingerprints = nullptr,
      const NativeToolchainEnvironment *environment = nullptr,
      const std::filesystem::path &stateDirectory = {}, const std::filesystem::path &sysroot = {},
      NativeArtifactKind emission = NativeArtifactKind::object);
}
#endif
