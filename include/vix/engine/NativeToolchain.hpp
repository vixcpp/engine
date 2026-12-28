#ifndef VIX_ENGINE_NATIVE_TOOLCHAIN_HPP
#define VIX_ENGINE_NATIVE_TOOLCHAIN_HPP
#include <vix/engine/NativeBuildState.hpp>
#include <vix/engine/NativeToolchainEnvironment.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/NativeProject.hpp>
namespace vix::engine::native
{
  [[nodiscard]] std::string native_platform_identity();
  // Capability gate of the current Linux native backend, not a claim that a
  // selected target runtime is installed. Android/WASI are distinct targets.
  [[nodiscard]] bool native_linux_host_toolchain_compatible(const NativeToolchainIdentity &identity);
  // An empty selection uses CXX/CC for the selected language, then the platform
  // default driver. Language-specific observations have separate cache records.
  [[nodiscard]] NativeToolchainIdentity native_toolchain_identity(
      const std::filesystem::path &projectRoot, std::string_view compiler = {},
      const process::ObservationOptions *observation = nullptr,
      NativeLanguage language = NativeLanguage::cxx,
      const NativeToolchainEnvironment *environment = nullptr,
      const std::filesystem::path &stateDirectory = {});
}
#endif
