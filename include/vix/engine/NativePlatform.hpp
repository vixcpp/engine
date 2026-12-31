#ifndef VIX_ENGINE_NATIVE_PLATFORM_HPP
#define VIX_ENGINE_NATIVE_PLATFORM_HPP
#include <vix/engine/NativeProject.hpp>
#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace vix::engine::native
{
  inline constexpr std::array native_operating_systems{NativeOperatingSystem::linux_, NativeOperatingSystem::windows,
      NativeOperatingSystem::macos, NativeOperatingSystem::android, NativeOperatingSystem::wasi};
  inline constexpr std::array native_architectures{NativeArchitecture::x86_64, NativeArchitecture::aarch64,
      NativeArchitecture::x86_32, NativeArchitecture::arm32, NativeArchitecture::riscv64,
      NativeArchitecture::wasm32, NativeArchitecture::wasm64};

  struct NativeSourcePlatform
  {
    std::optional<NativeOperatingSystem> operatingSystem;
    std::optional<NativeArchitecture> architecture;
    // Exact caller-supplied or compiler-observed spelling; empty is unknown.
    // OS/architecture alone cannot establish a WASI environment or target ABI.
    std::string compilerTarget{};
    std::optional<unsigned> androidApi{};
    bool operator==(const NativeSourcePlatform &) const = default;
  };
  [[nodiscard]] std::string native_platform_identity();
  [[nodiscard]] NativeSourcePlatform native_host_source_platform();
  [[nodiscard]] NativeSourcePlatform native_source_platform_from_identity(std::string_view identity);
  [[nodiscard]] std::optional<NativeOperatingSystem> parse_native_operating_system(std::string_view value) noexcept;
  [[nodiscard]] std::optional<NativeArchitecture> parse_native_architecture(std::string_view value) noexcept;
}
#endif
