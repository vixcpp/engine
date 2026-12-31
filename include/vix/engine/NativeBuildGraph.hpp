#ifndef VIX_ENGINE_NATIVE_BUILD_GRAPH_HPP
#define VIX_ENGINE_NATIVE_BUILD_GRAPH_HPP
#include <vix/engine/NativeProject.hpp>
#include <filesystem>
#include <memory>
#include <map>
namespace vix::engine::native
{
  class NativePreparedLibrary;
  struct NativeGenerationCatalog
  {
    std::vector<NativeGenerator> generators;
    // Generator local name -> verified graph identity of its host executable.
    // A provider resolves these independently of normal target linkage edges.
    std::map<std::string, std::string> hostTargets;
  };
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
      // One immutable catalog per owning source project, shared by its targets.
      std::shared_ptr<const NativeGenerationCatalog> generation{};
      // Provider-bound identities: artifact-valued definitions in declaration
      // order, followed by artifact-uses in declaration order.
      // These provide artifact availability, not linkage or usage propagation.
      std::vector<std::string> resolvedArtifactTargets{};
      // Optional successful Engine publication for this exact source owner.
      // It replaces local production, never the target's semantic requirements.
      std::shared_ptr<const NativePreparedLibrary> preparedLibrary{};
    };
}
#endif
