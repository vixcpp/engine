#ifndef VIX_ENGINE_NATIVE_USAGE_HPP
#define VIX_ENGINE_NATIVE_USAGE_HPP
#include <filesystem>
#include <map>
#include <string>
#include <vector>
namespace vix::engine::native
{
  // Resolved local usage requirements. Providers authenticate their own data;
  // Engine neither discovers distributions nor acquires packages.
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
  };

}
#endif
