#ifndef VIX_ENGINE_INTERNAL_ARTIFACT_PUBLICATION_PATHS_HPP
#define VIX_ENGINE_INTERNAL_ARTIFACT_PUBLICATION_PATHS_HPP
#include "ArtifactDirectoryLock.hpp"
#include <filesystem>
namespace vix::engine::detail
{
  inline std::filesystem::path standalone_receipt_path(const std::filesystem::path &output)
  {
    return output.parent_path() / (".vix-output-" + artifact_directory_lock_key(artifact_publication_path_text(output)) + ".json");
  }
  inline std::filesystem::path runtime_bundle_root(const std::filesystem::path &parent)
  { return parent / ".vix-runtime"; }
}
#endif
