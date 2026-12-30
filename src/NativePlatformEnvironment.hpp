#ifndef VIX_ENGINE_NATIVE_PLATFORM_ENVIRONMENT_HPP
#define VIX_ENGINE_NATIVE_PLATFORM_ENVIRONMENT_HPP
#include <vix/engine/NativeToolchain.hpp>
#include <array>
#include <span>
#include <string_view>
namespace vix::engine::native::detail
{
  // Tool-consumed configuration only, not SDK ownership/version labels or a
  // claim that arbitrary compiler wrappers have a hermetic environment.
  inline constexpr std::array<std::string_view, 8> shared_tool_environment{
      "PATH", "CPATH", "CPLUS_INCLUDE_PATH", "C_INCLUDE_PATH", "LIBRARY_PATH",
      "GCC_EXEC_PREFIX", "COMPILER_PATH", "AR"};
  inline constexpr std::array<std::string_view, 4> apple_tool_environment{
      "SDKROOT", "DEVELOPER_DIR", "TOOLCHAINS", "MACOSX_DEPLOYMENT_TARGET"};
  inline constexpr std::array<std::string_view, 7> windows_tool_environment{
      "INCLUDE", "LIB", "LIBPATH", "CL", "_CL_", "LINK", "_LINK_"};

  inline std::span<const std::string_view> native_platform_tool_environment(const NativeSourcePlatform &platform)
  {
    if (platform.operatingSystem == NativeOperatingSystem::macos) return apple_tool_environment;
    if (platform.operatingSystem == NativeOperatingSystem::windows) return windows_tool_environment;
    return {};
  }
  inline std::span<const std::string_view> native_platform_tool_environment(std::string_view compilerTarget)
  { return native_platform_tool_environment(native_source_platform_from_compiler_target(compilerTarget)); }
}
#endif
