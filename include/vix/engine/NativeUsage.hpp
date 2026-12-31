#ifndef VIX_ENGINE_NATIVE_USAGE_HPP
#define VIX_ENGINE_NATIVE_USAGE_HPP
#include <vix/engine/NativeSourceSelection.hpp>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
namespace vix::engine::native
{
  struct NativeToolchainIdentity;
  class NativeSdkProject;
  // Native capability spellings, plus the existing Threads::Threads SDK alias.
  // These adapters use the same admission and command policies as local targets.
  [[nodiscard]] std::optional<SystemRequirement> native_sdk_system_requirement(std::string_view name);
  [[nodiscard]] std::string native_sdk_system_requirement_issue(std::string_view name,
      NativeOperatingSystem platform, bool msvc);
  // Resolved local usage requirements. Providers authenticate their own data;
  // Engine neither discovers distributions nor acquires packages.
  // Provider-authenticated runtime image, distinct from a Windows import library.
  struct NativeSdkRuntime
  {
    std::filesystem::path file;
    std::string name;
    std::string sha256;
    bool operator==(const NativeSdkRuntime &) const = default;
  };
  struct NativeSdkComponent
  {
    std::string name;
    std::string kind;
    std::vector<std::filesystem::path> includes;
    std::filesystem::path library;
    std::vector<std::string> definitions;
    std::vector<std::string> compileOptions;
    std::vector<std::string> requiresComponents;
    std::vector<std::string> systemRequirements;
    std::vector<std::string> managedRequirements;
    std::vector<std::string> linkOptions;
    std::optional<NativeSdkRuntime> runtime{};
    bool operator==(const NativeSdkComponent &) const = default;
  };

  struct NativeSdkUsage
  {
    std::filesystem::path prefix;
    std::string distribution;
    std::string fingerprint;
    std::string libstdcxxAbi;
    std::map<std::string, NativeSdkComponent> components;
    std::map<std::string, std::filesystem::path> managedLibraries;
    std::map<std::string, std::string> managedRuntimeNames;
    std::map<std::string, std::string> managedLibraryDigests;
    // Provider-declared SDK target facts, checked against observed tools. Legacy
    // providers without target facts retain their host-only contract.
    NativeSourcePlatform targetPlatform{};
    std::string compilerTarget{};
    std::string cxxStandardLibrary{};
    std::map<std::string, NativeSdkRuntime> managedRuntimes{};
    // Modern SDKs supply an immutable native imported/interface project.
    // Legacy flattened descriptors above remain supported, but the two forms
    // cannot be mixed. The ordinary native planner owns usage propagation.
    std::shared_ptr<const NativeSdkProject> nativeProject{};
  };

  // Pure admission of supplied facts, not SDK acquisition or an ABI proof.
  [[nodiscard]] std::string native_sdk_target_issue(const NativeSdkUsage &usage,
      const NativeSourcePlatform &target, const NativeToolchainIdentity *toolchain = nullptr);
  [[nodiscard]] std::string native_sdk_target_identity(const NativeSdkUsage &usage);
}
#endif
