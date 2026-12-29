#ifndef VIX_ENGINE_NATIVE_DRIVER_LINK_INPUTS_HPP
#define VIX_ENGINE_NATIVE_DRIVER_LINK_INPUTS_HPP
#include <vix/engine/NativeBuildPlanner.hpp>
#include <vix/engine/ObjectCache.hpp>
namespace vix::engine::native::detail
{
  struct NativeDriverLinkInputs
  {
    std::vector<NativeConfigurationInput> files;
    std::map<std::filesystem::path, std::string> observations;
    std::string identity;
    std::string issue;
    [[nodiscard]] bool valid() const noexcept { return issue.empty() && !identity.empty(); }
  };
  // Bounded ELF/WebAssembly/Mach-O driver-selected CRT/library closure. Caller-owned object and
  // library operands are already tracked separately. No link or user source
  // compilation is performed by this metadata query. Supported linker scripts
  // are limited to INPUT/GROUP/AS_NEEDED file lists and OUTPUT_FORMAT; other
  // directives fail explicitly. Script-relative paths and sysroot prefixes are
  // observed in their defined lookup order. Apple TBD v4 metadata retains
  // selected-target embedded/external reexports; unknown text-stub formats and
  // competing image/stub providers fail explicitly. This is not a full runtime
  // deployment validator or a claim of an authentic/complete Apple SDK.
  [[nodiscard]] NativeDriverLinkInputs observe_native_driver_link_inputs(
      const std::vector<std::string> &command, const std::vector<std::filesystem::path> &trackedOperands,
      const std::filesystem::path &projectRoot, const NativeSourcePlatform &platform,
      InputFingerprintSession &fingerprints, const process::ObservationOptions *observation,
      const NativeToolchainEnvironment *environment);
}
#endif
