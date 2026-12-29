#ifndef VIX_ENGINE_INTERNAL_INCLUDE_NAMESPACE_HPP
#define VIX_ENGINE_INTERNAL_INCLUDE_NAMESPACE_HPP
#include <vix/engine/NativeBuildPlanner.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>
namespace vix::engine::native::detail
{
  // Internal gate used only where the common execution pipeline performs a
  // mandatory fresh namespace validation before admitting its outputs.
  bool native_configuration_matches_without_namespaces(const NativeBuildPlan &plan, std::string &diagnostic);

  struct IncludeNamespaceLimits
  {
    std::size_t entries{1024 * 1024};
    std::size_t directories{65536};
    std::size_t bytes{64 * 1024 * 1024};
    std::size_t visits{4 * 1024 * 1024};
  };

  // One coherent observation phase. Cached names are never persistent trust.
  // A later execution/publication phase must create a fresh session and compare
  // the recorded identities. Node catalogs avoid rescanning shared subtrees.
  class IncludeNamespaceSession
  {
    struct Node
    {
      std::string identity;
      std::vector<std::filesystem::path> directories;
      std::vector<std::filesystem::path> files;
    };
    InputFingerprintSession &inputs_;
    IncludeNamespaceLimits limits_;
    std::set<std::filesystem::path> excluded_, sources_, generated_;
    std::map<std::filesystem::path, Node> nodes_;
    std::map<std::filesystem::path, std::string> roots_;
    std::map<std::filesystem::path, std::string> directoryObservations_, fileObservations_;
    std::set<std::filesystem::path> observedFileDirectories_;
    std::size_t bytes_{0}, entries_{0}, visits_{0};
    std::string issue_, accessIdentity_;
    bool charge(std::size_t bytes);
    bool load(const std::filesystem::path &directory);
    bool observe_binding(const std::filesystem::path &path);
    bool record_directory(const std::filesystem::path &path, bool followTarget = true);
    std::optional<std::filesystem::path> canonical(const std::filesystem::path &path);
    bool allowed(const std::filesystem::path &path) const;
  public:
    IncludeNamespaceSession(const NativeIncludeNamespacePolicy &policy,
        InputFingerprintSession &inputs, IncludeNamespaceLimits limits = {});
    [[nodiscard]] std::optional<std::string> identity(const std::filesystem::path &root);
    // Metadata snapshots are needed only for scopes that will actually compile.
    // No header byte hashing is added to unchanged builds.
    bool observe_files(const std::vector<std::filesystem::path> &roots);
    [[nodiscard]] const auto &observed_roots() const noexcept { return roots_; }
    [[nodiscard]] const std::string &issue() const noexcept { return issue_; }
    [[nodiscard]] bool permitted(const std::filesystem::path &path);
    [[nodiscard]] const auto &directory_observations() const noexcept { return directoryObservations_; }
    [[nodiscard]] std::shared_ptr<const std::map<std::filesystem::path, std::string>> release_directory_observations();
    [[nodiscard]] std::shared_ptr<const std::map<std::filesystem::path, std::string>> release_file_observations();
  };
}
#endif
