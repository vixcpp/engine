#ifndef VIX_ENGINE_NATIVE_OBSERVATION_MERGE_HPP
#define VIX_ENGINE_NATIVE_OBSERVATION_MERGE_HPP
#include <vix/engine/ObjectCache.hpp>
#include <vix/engine/detail/NativeObservationIdentity.hpp>
#include <map>

namespace vix::engine::native::detail
{
  // A followed observation includes the locator binding. Distinct observation
  // modes may therefore agree even though their serialized identities differ.
  // Validate both witnesses before retaining the stronger one; two conflicting
  // observations in the same mode always indicate a changed input.
  inline bool merge_native_path_observation(std::map<std::filesystem::path, std::string> &observations,
      const std::filesystem::path &path, const std::string &expected, InputFingerprintSession &inputs)
  {
    const auto found = observations.find(path);
    if (found != observations.end() && found->second == expected) return true;
    const bool follow = !vix::engine::detail::is_native_file_binding_identity(expected);
    if (inputs.file_observation_identity(path, follow) != expected) return false;
    if (found == observations.end())
    {
      observations.emplace(path, expected);
      return true;
    }
    const bool previousFollow = !vix::engine::detail::is_native_file_binding_identity(found->second);
    if (follow == previousFollow || inputs.file_observation_identity(path, previousFollow) != found->second)
      return false;
    if (follow) found->second = expected;
    return true;
  }
}
#endif
