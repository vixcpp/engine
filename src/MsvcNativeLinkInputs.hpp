#ifndef VIX_ENGINE_MSVC_NATIVE_LINK_INPUTS_HPP
#define VIX_ENGINE_MSVC_NATIVE_LINK_INPUTS_HPP
#include "NativeDriverLinkInputs.hpp"

namespace vix::engine::native::detail
{
  struct MsvcNativeLinkInputs : NativeDriverLinkInputs
  {
    std::map<std::filesystem::path, std::string> operandContents;
    // An absent reference in an unselected archive member need not make the
    // actual link fail. Retain absence evidence without inventing that claim.
    std::vector<std::string> potentiallyMissingLibraries;
    bool hasPotentialExports{false};
  };
  // Observe a conservative finite .drectve closure without selecting archive
  // members, executing a linker or traversing SDK trees. All operands must
  // already exist. Caller retains these observations through link publication.
  [[nodiscard]] MsvcNativeLinkInputs observe_msvc_native_link_inputs(
      const std::vector<std::filesystem::path> &operands, const std::filesystem::path &projectRoot,
      const NativeSourcePlatform &platform, const std::vector<std::string> &options,
      InputFingerprintSession &fingerprints, const NativeToolchainEnvironment *environment,
      const process::ObservationOptions *observation = nullptr,
      const std::filesystem::path &selectedLinkerDirectory = {});
}
#endif
