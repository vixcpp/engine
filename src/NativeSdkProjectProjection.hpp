#ifndef VIX_ENGINE_NATIVE_SDK_PROJECT_PROJECTION_HPP
#define VIX_ENGINE_NATIVE_SDK_PROJECT_PROJECTION_HPP
#include <vix/engine/NativeSdkProject.hpp>
#include <vix/engine/NativeUsage.hpp>
#include <optional>
#include <set>

namespace vix::engine::native::detail
{
  struct NativeSdkProjectProjection
  {
    std::optional<NativeProject> project;
    std::set<std::string> binaryTargets;
    std::vector<std::string> issues;
    [[nodiscard]] bool valid() const noexcept { return project && issues.empty(); }
  };
  // An operation-local view of already admitted SDK declarations. Compile and
  // link semantics remain ordinary NativeTarget edges, not an SDK build path.
  [[nodiscard]] NativeSdkProjectProjection project_native_sdk_project(
      const NativeProject &project, const NativeSdkUsage &usage,
      const std::optional<std::string> &requested, const std::set<std::string> &roots,
      bool produceFinal, const NativeSourcePlatform &platform);
}
#endif
