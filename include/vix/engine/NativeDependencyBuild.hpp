#ifndef VIX_ENGINE_NATIVE_DEPENDENCY_BUILD_HPP
#define VIX_ENGINE_NATIVE_DEPENDENCY_BUILD_HPP
#include <vix/engine/NativeBuild.hpp>
#include <map>
#include <set>
namespace vix::engine
{
  class Engine;
  struct NativeDependencyLibraryBuild
  {
    std::string owner;
    std::string target;
    NativeLibraryBuildResult result;
  };
  struct NativeDependencyPreparation
  {
    std::vector<native::ResolvedNativeTarget> targets;
    std::vector<NativeDependencyLibraryBuild> libraries;
    ExecutionStatus status{ExecutionStatus::Succeeded};
    std::string diagnostic;
    [[nodiscard]] bool success() const noexcept { return status == ExecutionStatus::Succeeded; }
  };
  // Providers supply verified, stable source roots in the resolved graph and
  // separate state owners for the dependencies they wish to share. No source
  // acquisition, Registry policy, or directory-presence cache admission occurs
  // here. Every selected library goes through the ordinary Engine and its
  // publication/input validation, including an unchanged build.
  // Child build callbacks follow NativeBuildRequest's serial, borrowed-data
  // contract and run after that child's internal locks have been released.
  [[nodiscard]] NativeDependencyPreparation prepare_native_dependency_libraries(
      const Engine &engine, const NativeBuildRequest &request,
      const std::map<std::string, std::filesystem::path> &stateOwners,
      const std::set<std::string> &defaultTargets = {});
}
#endif
