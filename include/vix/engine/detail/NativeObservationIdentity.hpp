#ifndef VIX_ENGINE_DETAIL_NATIVE_OBSERVATION_IDENTITY_HPP
#define VIX_ENGINE_DETAIL_NATIVE_OBSERVATION_IDENTITY_HPP

#include <string_view>

namespace vix::engine::detail
{
  // Recognize known leaf-only profiles when revalidating native witnesses.
  // Legacy v1 is understood, but a fresh v2 witness cannot certify its old
  // target-dependent observation. Unknown profiles never gain leaf semantics.
  [[nodiscard]] inline bool is_native_file_binding_identity(std::string_view value) noexcept
  {
    return value.starts_with("native-file-binding-v1:") || value.starts_with("native-file-binding-v2:");
  }
}

#endif
