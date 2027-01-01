#ifndef VIX_ENGINE_WINDOWS_DEVELOPER_ENVIRONMENT_HPP
#define VIX_ENGINE_WINDOWS_DEVELOPER_ENVIRONMENT_HPP
#include <vix/engine/NativeHostEnvironment.hpp>
#include <array>
#include <vix/engine/NativePlatform.hpp>

namespace vix::engine::native::detail
{
  // A finite tool/OS contract, never a dump of the user's complete environment.
  inline constexpr std::array windows_developer_environment_keys{
      "PATH", "PATHEXT", "SystemRoot", "windir", "SystemDrive", "ComSpec", "TEMP", "TMP",
      "ProgramFiles", "ProgramFiles(x86)", "ProgramW6432", "ProgramData", "USERPROFILE", "HOMEDRIVE", "HOMEPATH",
      "CC", "CXX", "AR", "HOST_AR", "CFLAGS", "CXXFLAGS", "CPPFLAGS", "LDFLAGS", "CL", "_CL_", "LINK", "_LINK_",
      "INCLUDE", "LIB", "LIBPATH", "VCToolsInstallDir", "VCToolsVersion", "VCINSTALLDIR", "VSINSTALLDIR",
      "VisualStudioVersion", "VSCMD_VER", "VSCMD_ARG_TGT_ARCH", "VSCMD_ARG_HOST_ARCH", "WindowsSdkDir",
      "WindowsSDKVersion", "WindowsSDKLibVersion", "UniversalCRTSdkDir", "UCRTVersion", "WindowsLibPath", "VSLANG"};

  struct WindowsDeveloperCommand
  {
    process::Command command;
    std::string input;
    std::string issue;
  };
  [[nodiscard]] WindowsDeveloperCommand windows_developer_command(
      const std::filesystem::path &powershell, const std::filesystem::path &module,
      std::string_view instance, std::string_view architecture, const std::filesystem::path &workingDirectory);
  [[nodiscard]] NativeHostEnvironmentResolution resolve_windows_developer_environment(
      const std::filesystem::path &workingDirectory, std::string_view compiler,
      std::string_view cCompiler, const NativeSourcePlatform &host,
      const process::ObservationOptions *observation = nullptr);
  // Bounded, strict parsing of the finite process protocol. No source reads or
  // execution. The result does not prove that the environment can compile.
  [[nodiscard]] NativeHostEnvironmentResolution parse_windows_developer_environment(std::string_view bytes);
}
#endif
