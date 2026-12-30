#ifndef VIX_ENGINE_NATIVE_LINKER_HPP
#define VIX_ENGINE_NATIVE_LINKER_HPP
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeToolchainEnvironment.hpp>

namespace vix::engine::native::detail
{
  // MSVC native tasks invoke a resolved LINK-compatible program directly.
  // GNU-compatible drivers retain authority over their own linker selection.
  // This resolves installed tools only; it performs no probe or provisioning.
  inline std::optional<std::filesystem::path> resolve_native_msvc_linker(
      const std::filesystem::path &compiler, std::string_view compilerTarget,
      const std::filesystem::path &projectRoot, const NativeToolchainEnvironment *environment,
      std::string_view compilerFamily)
  {
    const auto platform = native_source_platform_from_compiler_target(compilerTarget);
    if (compilerFamily != "msvc" || platform.operatingSystem != NativeOperatingSystem::windows ||
        (platform.architecture != NativeArchitecture::x86_32 && platform.architecture != NativeArchitecture::x86_64 &&
            platform.architecture != NativeArchitecture::aarch64) || !compiler.is_absolute() || compiler.native().size() > 32766 ||
        !projectRoot.is_absolute() || projectRoot.native().size() > 32766 ||
        projectRoot.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos ||
        (environment && !environment->issue().empty()) || compiler.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos ||
        !resolve_native_executable(compiler, projectRoot, environment)) return std::nullopt;
    // Prefer the selected toolset's logical directory. Do not canonicalize a
    // driver alias or erase an invocation name needed by a multicall tool.
    for (const auto *name : {"link.exe", "lld-link.exe", "lld-link"})
      if (auto sibling = resolve_native_executable(compiler.parent_path() / name, projectRoot, environment)) return sibling;
    for (const auto *name : {"link.exe", "lld-link.exe", "lld-link"})
      if (auto selected = resolve_native_executable(name, projectRoot, environment)) return selected;
    return std::nullopt;
  }
}
#endif
