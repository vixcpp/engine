/** @file NativeProject.hpp
 * Parser-independent native target requirements, shared by build frontends.
 */
#ifndef VIX_ENGINE_NATIVE_PROJECT_HPP
#define VIX_ENGINE_NATIVE_PROJECT_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vix::engine::native
{
  enum class CxxStandard { cxx20, cxx23 };
  enum class UsageVisibility { private_, public_, interface_ };
  enum class TargetKind { executable, static_library, shared_library, interface_library };
  struct IncludeRequirement
  {
    UsageVisibility visibility{UsageVisibility::private_};
    std::vector<std::string> paths;
  };

  struct CompileDefinitions
  {
    UsageVisibility visibility{UsageVisibility::private_};
    std::vector<std::string> values;
  };

  struct InternalTargetUse
  {
    UsageVisibility visibility{UsageVisibility::private_};
    std::string target;
  };

  struct PackageTargetUse
  {
    UsageVisibility visibility{UsageVisibility::private_};
    std::string requirementAlias;
    std::string exportName;
  };

  struct SdkRequirement
  {
    UsageVisibility visibility{UsageVisibility::private_};
    std::string component;
  };

  struct NativeTarget
  {
    std::string name;
    TargetKind kind{TargetKind::executable};
    // Interface targets canonically have no sources.
    std::vector<std::string> sources;
    std::optional<CxxStandard> cxxStandard;
    std::vector<IncludeRequirement> includes;
    std::vector<CompileDefinitions> definitions;
    std::vector<InternalTargetUse> uses;
    std::vector<PackageTargetUse> packageUses;
    std::vector<SdkRequirement> sdkRequirements;
  };

  struct TestRegistration
  {
    std::string name;
    std::string target;
  };

  struct NativeProject
  {
    std::int64_t format{1};
    std::string name;
    std::optional<CxxStandard> cxxStandard;
    std::vector<NativeTarget> targets;
    std::vector<TestRegistration> tests;
  };
}
#endif
