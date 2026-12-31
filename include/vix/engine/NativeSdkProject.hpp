#ifndef VIX_ENGINE_NATIVE_SDK_PROJECT_HPP
#define VIX_ENGINE_NATIVE_SDK_PROJECT_HPP

#include <vix/engine/NativeProject.hpp>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace vix::engine::process { struct ObservationOptions; }
namespace vix::engine::native
{
  class NativeSdkProject;
  struct NativeSdkProjectLoadResult
  {
    std::shared_ptr<const NativeSdkProject> value;
    std::vector<std::string> issues;
    bool cancelled{false};
    [[nodiscard]] bool valid() const noexcept { return value && issues.empty() && !cancelled; }
  };

  // Read an SDK's declarative vix.toml using the common native parser/model.
  // Only interface and imported library targets are admitted. SDK acquisition,
  // authentication and binary digest policies remain provider responsibilities.
  // This does not execute processes, generate files or access the network.
  [[nodiscard]] NativeSdkProjectLoadResult load_native_sdk_project(
      const std::filesystem::path &prefix, std::map<std::string, std::string> exports,
      const process::ObservationOptions *observation = nullptr);

  // Provider-declared content identities, obtained from its authenticated
  // metadata. Keys are portable SDK-relative file names. Engine binds selected
  // imports/runtime images to these SHA-256 values through the ordinary input
  // validation/publication pipeline. This overload does not authenticate them.
  [[nodiscard]] NativeSdkProjectLoadResult load_native_sdk_project(
      const std::filesystem::path &prefix, std::map<std::string, std::string> exports,
      const std::map<std::string, std::string> &expectedArtifacts,
      const process::ObservationOptions *observation);

  // Owned, immutable declarations from one bounded document observation.
  // Holding this handle does not freeze SDK files. Engine binds the document
  // and source locator and validates actual imported artifacts during a build.
  class NativeSdkProject
  {
  public:
    NativeSdkProject(const NativeSdkProject &) = delete;
    NativeSdkProject &operator=(const NativeSdkProject &) = delete;
    [[nodiscard]] const NativeProject &project() const noexcept { return project_; }
    [[nodiscard]] const std::map<std::string, std::string> &exports() const noexcept { return exports_; }
    [[nodiscard]] const std::map<std::string, std::string> &artifact_digests() const noexcept { return artifactDigests_; }
    [[nodiscard]] const std::filesystem::path &declared_root() const noexcept { return declaredRoot_; }
    [[nodiscard]] const std::filesystem::path &source_root() const noexcept { return sourceRoot_; }
    [[nodiscard]] const std::string &manifest_identity() const noexcept { return manifestIdentity_; }
    [[nodiscard]] const std::string &identity() const noexcept { return identity_; }
    [[nodiscard]] bool has_binary_libraries() const noexcept;
  private:
    friend NativeSdkProjectLoadResult load_native_sdk_project(
        const std::filesystem::path &, std::map<std::string, std::string>,
        const std::map<std::string, std::string> &,
        const process::ObservationOptions *);
    NativeSdkProject() = default;
    NativeProject project_;
    std::map<std::string, std::string> exports_;
    std::map<std::string, std::string> artifactDigests_;
    std::filesystem::path declaredRoot_, sourceRoot_;
    std::string manifestIdentity_, identity_;
  };
}
#endif
