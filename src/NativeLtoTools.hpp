#ifndef VIX_ENGINE_NATIVE_LTO_TOOLS_HPP
#define VIX_ENGINE_NATIVE_LTO_TOOLS_HPP
#include <vix/engine/NativeBuildPlanner.hpp>
namespace vix::engine { class InputFingerprintSession; }
namespace vix::engine::native::detail
{
  [[nodiscard]] std::optional<NativeConfigurationInput> observe_native_tool_file(
      const std::filesystem::path &path, InputFingerprintSession &fingerprints);
  [[nodiscard]] std::string native_tool_input_identity(const NativeConfigurationInput &input);

  struct NativeLtoTools
  {
    std::vector<NativeConfigurationInput> inputs;
    std::string identity;
    std::string issue;
    [[nodiscard]] bool valid() const noexcept { return issue.empty() && !identity.empty(); }
  };
  // Observe compiler-owned commands without compiling a user source. Printed
  // commands are data, never executed. Input bytes bind the actual selected
  // frontend and, for linking, its LTO plugin/backend to the native plan.
  [[nodiscard]] NativeLtoTools observe_native_lto_tools(std::string_view compiler,
      NativeLanguage language, const std::filesystem::path &projectRoot,
      const std::vector<std::string> &linkOptions, bool linking,
      const process::ObservationOptions *observation, InputFingerprintSession *fingerprints = nullptr,
      const NativeToolchainEnvironment *environment = nullptr,
      const std::filesystem::path &stateDirectory = {}, const std::filesystem::path &sysroot = {});
}
#endif
