#ifndef VIX_ENGINE_NATIVE_LINK_INPUT_PUBLICATION_HPP
#define VIX_ENGINE_NATIVE_LINK_INPUT_PUBLICATION_HPP
#include <vix/engine/NativeBuildPlanner.hpp>

namespace vix::engine::native::detail
{
  struct NativeLinkPublicationInputs
  {
    std::map<std::string, std::string> identities;
    std::map<std::filesystem::path, std::string> expectedOutputs;
    std::set<std::filesystem::path> absentOutputs;
    NativeBuildInputSnapshot retained;
    std::string issue;
    [[nodiscard]] bool valid() const noexcept { return issue.empty(); }
  };
  // Validate owned execution evidence before any rename. Retain all lookup
  // witnesses and surviving inputs; remove only files this plan will move.
  [[nodiscard]] NativeLinkPublicationInputs native_link_publication_inputs(
      const NativeBuildPlan &plan, const ExecutionResult &result,
      const process::ObservationOptions *observation);
}
#endif
