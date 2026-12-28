#ifndef VIX_ENGINE_ARTIFACTPUBLICATION_HPP
#define VIX_ENGINE_ARTIFACTPUBLICATION_HPP

#include <filesystem>
#include <map>
#include <string>

namespace vix::engine
{
  struct StandalonePublication
  {
    bool succeeded = false;
    bool unchanged = false;
    std::filesystem::path output;
    std::string diagnostic;
  };

  struct SdkRuntimeBundle
  {
    std::string sdkFingerprint;
    std::map<std::string, std::filesystem::path> libraries;
    std::map<std::string, std::string> expectedDigests;
  };
  enum class StandaloneArtifactMode { executable, data };

  // A receipt next to the output binds its source path and permitted content
  // digests. Only a matching, previously published executable may be replaced.
  StandalonePublication publish_standalone_artifact(
      const std::filesystem::path &cachedBinary,
      const std::filesystem::path &source,
      const std::filesystem::path &destination,
      const SdkRuntimeBundle *runtime = nullptr);

  // Additive data-output overload; the executable interface and its symbol
  // retain their existing contract.
  StandalonePublication publish_standalone_artifact(
      const std::filesystem::path &cachedArtifact,
      const std::filesystem::path &source,
      const std::filesystem::path &destination,
      const SdkRuntimeBundle *runtime, StandaloneArtifactMode mode);

  // Reuse the same receipt and directory lock for private native build roots.
  bool publish_sdk_runtime_bundle(const std::filesystem::path &artifactDirectory,
                                  const SdkRuntimeBundle &runtime,
                                  std::string &diagnostic);
}

#endif
