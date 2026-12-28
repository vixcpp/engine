#ifndef VIX_ENGINE_NATIVE_BUILD_GRAPH_HPP
#define VIX_ENGINE_NATIVE_BUILD_GRAPH_HPP
#include <vix/engine/NativeProject.hpp>
#include <filesystem>
namespace vix::engine::native
{
  // Supplied by a dependency provider after its mandatory trust and resolution
  // checks. Engine validates local target constraints; it does not authenticate
  // the provider or grant trust to arbitrary paths.
    struct ResolvedNativeTarget
    {
      std::string packageNodeId; // Empty only for the root project.
      std::string localName;
      std::string buildName;
      std::filesystem::path sourceRoot;
      std::optional<CxxStandard> projectStandard;
      // Local workspace edges must already be normalized into resolvedUses.
      // Retaining localUses is an unresolved graph, never permission to ignore them.
      NativeTarget target;
      // Every edge names a buildName, including locked package exports.
      std::vector<InternalTargetUse> resolvedUses;
      std::int64_t projectFormat{1};
      std::optional<CStandard> projectCStandard{};
    };
}
#endif
