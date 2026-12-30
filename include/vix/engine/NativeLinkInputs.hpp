#ifndef VIX_ENGINE_NATIVE_LINK_INPUTS_HPP
#define VIX_ENGINE_NATIVE_LINK_INPUTS_HPP
#include <vix/engine/NativeSourceSelection.hpp>
#include <memory>
#include <map>
#include <optional>
#include <set>

namespace vix::engine::native
{
  struct NativeBuildInputSnapshot;
  enum class NativeLinkInputDialect { msvc_coff };
  // Input discovery runs after the task's producer dependencies, immediately
  // before Engine-owned linkage. No parser, process or network callback.
  struct NativeLinkInputRequest
  {
    NativeLinkInputDialect dialect{NativeLinkInputDialect::msvc_coff};
    NativeSourcePlatform platform;
    std::vector<std::filesystem::path> operands;
    // LINK can omit /IMPLIB when a DLL has no exports. Only this associated
    // output may be absent; absence is retained as owned completion evidence.
    std::optional<std::filesystem::path> optionalImportLibrary{};
  };
  struct NativeLinkInputEvidence
  {
    std::shared_ptr<const NativeBuildInputSnapshot> inputs;
    std::string identity;
    // Operation-scoped binding to the requested task, not an external attestation.
    std::string taskIdentity;
    // SHA-256 of present outputs and explicit absence of optional outputs at
    // owned process completion. Together these cover the declared output set.
    std::map<std::filesystem::path, std::string> outputContents;
    std::set<std::filesystem::path> absentOutputs;
    std::vector<std::string> potentiallyMissingLibraries;
    bool hasPotentialExports{false};
  };
}
#endif
