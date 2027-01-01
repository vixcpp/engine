#ifndef VIX_ENGINE_NATIVE_ARCHIVER_HPP
#define VIX_ENGINE_NATIVE_ARCHIVER_HPP
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeToolchainEnvironment.hpp>

namespace vix::engine::native
{
  // Read-only executable selection; presence does not establish format, ABI
  // or archive capability. Compilation planning and environment preparation
  // share this resolver.
  // Selection and identity use the same resolver. An explicit AR remains
  // authoritative. A foreign Clang archive must not silently select host GNU
  // ar, which cannot index every supported Mach-O/WebAssembly member format.
  inline std::optional<std::filesystem::path> resolve_native_archiver(
      std::string_view compiler, std::string_view compilerTarget,
      const std::filesystem::path &projectRoot, const NativeToolchainEnvironment *environment,
      std::string_view compilerFamily = {})
  {
    const auto configured = native_environment_value(environment, "AR");
    if (configured && !configured->empty()) return resolve_native_environment_tool("AR", "ar", projectRoot, environment);
    const auto platform = native_source_platform_from_compiler_target(compilerTarget);
    if (compilerFamily == "msvc")
    {
      if (platform.operatingSystem != NativeOperatingSystem::windows) return std::nullopt;
      const auto driver = std::filesystem::path{std::u8string{compiler.begin(), compiler.end()}};
      // A configured MSVC developer environment supplies LIB.exe and its DLLs.
      // clang-cl installations may instead provide llvm-lib beside the driver.
      // Preserve the selected executable's invocation name and explicit AR.
      for (const auto *name : {"lib.exe", "llvm-lib.exe", "llvm-lib"})
        if (auto sibling = resolve_native_executable(driver.parent_path() / name, projectRoot, environment)) return sibling;
      for (const auto *name : {"lib.exe", "llvm-lib.exe", "llvm-lib"})
        if (auto selected = resolve_native_executable(name, projectRoot, environment)) return selected;
      return std::nullopt;
    }
    if (platform.operatingSystem && platform.operatingSystem != NativeOperatingSystem::linux_)
    {
#ifdef _WIN32
      constexpr auto name = "llvm-ar.exe";
#else
      constexpr auto name = "llvm-ar";
#endif
      const auto driver = std::filesystem::path{std::u8string{compiler.begin(), compiler.end()}};
      if (auto sibling = resolve_native_executable(driver.parent_path() / name, projectRoot, environment)) return sibling;
      if (auto selected = resolve_native_environment_tool("AR", name, projectRoot, environment)) return selected;
      // Apple's configured ar/xcrun shim indexes native Mach-O inputs. It is a
      // valid fallback on a macOS host, while a foreign build must still reject
      // a host GNU ar merely found on PATH.
      if (platform.operatingSystem == NativeOperatingSystem::macos &&
          native_host_source_platform().operatingSystem == NativeOperatingSystem::macos)
        return resolve_native_environment_tool("AR", "ar", projectRoot, environment);
      return std::nullopt;
    }
    return resolve_native_environment_tool("AR", "ar", projectRoot, environment);
  }
}
#endif
