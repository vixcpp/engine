#include <vix/engine/NativePlatform.hpp>
#if defined(__linux__)
#include <features.h>
#endif
namespace vix::engine::native
{
  namespace
  {
    constexpr auto &systems = native_operating_systems;
    constexpr auto &architectures = native_architectures;
  }
    std::string native_platform_identity()
    {
#if defined(__x86_64__) || defined(_M_X64)
      constexpr std::string_view arch{"x86_64"};
#elif defined(__aarch64__) || defined(_M_ARM64)
      constexpr std::string_view arch{"aarch64"};
#elif defined(__i386__) || defined(_M_IX86)
      constexpr std::string_view arch{"i686"};
#elif defined(__arm__) || defined(_M_ARM)
      constexpr std::string_view arch{"arm"};
#elif defined(__riscv) && __riscv_xlen == 64
      constexpr std::string_view arch{"riscv64"};
#elif defined(__wasm32__)
      constexpr std::string_view arch{"wasm32"};
#elif defined(__wasm64__)
      constexpr std::string_view arch{"wasm64"};
#else
      constexpr std::string_view arch{"unknown"};
#endif
#if defined(_WIN32)
#if defined(_MSC_VER)
      return std::string{arch} + "-windows-msvc";
#elif defined(__MINGW32__)
      return std::string{arch} + "-windows-gnu";
#else
      return std::string{arch} + "-windows-unknown";
#endif
#elif defined(__APPLE__)
      return std::string{arch} + "-macos";
#elif defined(__ANDROID__)
      return std::string{arch} + "-android";
#elif defined(__wasi__)
      return std::string{arch} + "-wasi";
#elif defined(__linux__)
#if defined(__GLIBC__)
      return std::string{arch} + "-linux-gnu";
#else
      return std::string{arch} + "-linux-unknown";
#endif
#else
      return std::string{arch} + "-unknown";
#endif
    }

  std::optional<NativeOperatingSystem> parse_native_operating_system(std::string_view value) noexcept
  {
    for (const auto system : systems) if (to_string(system) == value) return system;
    return std::nullopt;
  }
  std::optional<NativeArchitecture> parse_native_architecture(std::string_view value) noexcept
  {
    if (value == "arm64") return NativeArchitecture::aarch64;
    for (const auto architecture : architectures) if (to_string(architecture) == value) return architecture;
    return std::nullopt;
  }
  NativeSourcePlatform native_source_platform_from_identity(std::string_view identity)
  {
    NativeSourcePlatform result;
    const auto separator = identity.find('-');
    if (separator == std::string_view::npos) return result;
    result.architecture = parse_native_architecture(identity.substr(0, separator));
    identity.remove_prefix(separator + 1);
    result.operatingSystem = parse_native_operating_system(identity.substr(0, identity.find('-')));
    return result;
  }
    NativeSourcePlatform native_host_source_platform()
    { return native_source_platform_from_identity(native_platform_identity()); }
}
