#ifndef VIX_ENGINE_NATIVE_SYSTEM_REQUIREMENTS_HPP
#define VIX_ENGINE_NATIVE_SYSTEM_REQUIREMENTS_HPP
#include <vix/engine/NativeProject.hpp>
#include <string>
#include <vector>
namespace vix::engine::native::detail
{
  // Toolchain-owned capabilities, never searches for package providers.
  inline std::string native_system_requirement_issue(SystemRequirementKind kind,
      NativeOperatingSystem platform, bool msvc)
  {
    switch (kind)
    {
    case SystemRequirementKind::threads:
    case SystemRequirementKind::math: return {};
    case SystemRequirementKind::dynamic_loader:
      if (platform == NativeOperatingSystem::linux_ || platform == NativeOperatingSystem::macos ||
          platform == NativeOperatingSystem::android) return {};
      return "dynamic-loader requires Linux, macOS or Android";
    case SystemRequirementKind::apple_framework:
      return platform == NativeOperatingSystem::macos ? "" : "framework system requirement requires a macOS target";
    case SystemRequirementKind::windows_sockets:
    case SystemRequirementKind::windows_crypto:
    case SystemRequirementKind::windows_advapi:
    case SystemRequirementKind::windows_user:
    case SystemRequirementKind::windows_gdi:
      if (platform == NativeOperatingSystem::windows && msvc) return {};
      break;
    }
    return "system requirement is unsupported by this selected native backend";
  }
  // Call only after admission. Argument order is preserved by the caller's
  // visibility-aware graph traversal. macOS exports dlopen through libSystem.
  inline void append_native_system_link_options(const SystemRequirement &requirement,
      std::vector<std::string> &options, NativeOperatingSystem platform, bool msvc)
  {
    switch (requirement.kind)
    {
    case SystemRequirementKind::threads: if (!msvc) options.push_back("-pthread"); break;
    case SystemRequirementKind::math: if (!msvc) options.push_back("-lm"); break;
    case SystemRequirementKind::dynamic_loader:
      if (platform == NativeOperatingSystem::linux_ || platform == NativeOperatingSystem::android) options.push_back("-ldl");
      break;
    case SystemRequirementKind::apple_framework: options.insert(options.end(), {"-framework", requirement.name}); break;
    case SystemRequirementKind::windows_sockets:
    case SystemRequirementKind::windows_crypto:
    case SystemRequirementKind::windows_advapi:
    case SystemRequirementKind::windows_user:
    case SystemRequirementKind::windows_gdi:
      if (msvc) options.push_back(std::string{to_string(requirement.kind)} + ".lib");
      break;
    }
  }
}
#endif
